package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net"
	"net/netip"
	"testing"

	"tailscale.com/net/packet"
)

// An injected packet must be one Tailscale parses as the same UDP datagram,
// with valid IPv4 and UDP checksums: a bad checksum is dropped by the client's
// stack, which would look like radio-side loss.
func TestBuildUDP4RoundTrips(t *testing.T) {
	src := netip.MustParseAddrPort("100.66.239.114:4993")
	dst := netip.MustParseAddrPort("100.83.193.10:61139")
	for _, n := range []int{0, 1, 7, 1136, injectMaxPacket - 28} {
		pl := make([]byte, n)
		for i := range pl {
			pl[i] = byte(i*7 + 3)
		}
		pkt := buildUDP4(src, dst, pl)
		var q packet.Parsed
		q.Decode(pkt)
		if q.IPProto != 17 || q.Src != src || q.Dst != dst || string(q.Payload()) != string(pl) {
			t.Fatalf("n=%d: decoded proto %v %v->%v, %d-byte payload", n, q.IPProto, q.Src, q.Dst, len(q.Payload()))
		}
		if foldSum(sum16(pkt[:20], 0)) != 0xffff {
			t.Fatalf("n=%d: bad IPv4 header checksum", n)
		}
		s4, d4 := src.Addr().As4(), dst.Addr().As4()
		acc := sum16(s4[:], 0)
		acc = sum16(d4[:], acc)
		acc += 17 + uint32(8+n)
		if foldSum(sum16(pkt[20:], acc)) != 0xffff {
			t.Fatalf("n=%d: bad UDP checksum", n)
		}
	}
}

func TestBuildUDP4NeverReusesTheBuffer(t *testing.T) {
	src := netip.MustParseAddrPort("100.64.0.1:4993")
	dst := netip.MustParseAddrPort("100.64.0.2:5000")
	a := buildUDP4(src, dst, []byte("one"))
	b := buildUDP4(src, dst, []byte("two"))
	if &a[0] == &b[0] {
		t.Fatal("buildUDP4 reused its buffer; InjectOutbound owns each packet")
	}
}

func TestBuildUDP4EncodesComputedZeroChecksum(t *testing.T) {
	src := netip.MustParseAddrPort("192.0.2.10:4993")
	dst := netip.MustParseAddrPort("198.51.100.24:5000")
	// This vector sums to 0xffff with the checksum field clear. RFC 768
	// encodes its computed zero checksum as 0xffff.
	payload := []byte{0xec, 0x7a}
	pkt := buildUDP4(src, dst, payload)
	if got := binary.BigEndian.Uint16(pkt[26:28]); got != 0xffff {
		t.Fatalf("computed zero encoded as %#04x, want 0xffff", got)
	}
	var parsed packet.Parsed
	parsed.Decode(pkt)
	if parsed.Src != src || parsed.Dst != dst || !bytes.Equal(parsed.Payload(), payload) {
		t.Fatal("the zero-checksum vector did not decode to the original datagram")
	}
}

type recordingPacketConn struct {
	net.PacketConn // Only WriteTo is used by toClient.
	writes         int
	data           []byte
	peer           net.Addr
}

func (c *recordingPacketConn) WriteTo(data []byte, peer net.Addr) (int, error) {
	// ClientOut is a gonet.UDPConn in production, whose WriteTo asserts
	// *net.UDPAddr unchecked.
	if _, ok := peer.(*net.UDPAddr); !ok {
		return 0, errors.New("WriteTo needs a *net.UDPAddr")
	}
	c.writes++
	c.data, c.peer = bytes.Clone(data), peer
	return len(data), nil
}

// toClient injects what fits the tailnet MTU and sends the rest, and anything
// Inject refuses, through ClientOut, so no datagram is dropped by the choice.
func TestToClientInjectsWhatFitsAndFallsBack(t *testing.T) {
	out := &recordingPacketConn{}
	dst := netip.MustParseAddrPort("192.0.2.10:61000")
	var injected [][]byte
	refuse := false
	r := &Relay{
		ClientOut: out,
		InjectSrc: netip.MustParseAddrPort("127.0.0.1:4993"),
		Inject: func(p []byte) error {
			if refuse {
				return errors.New("refused")
			}
			injected = append(injected, p)
			return nil
		},
	}
	checkFallback := func(payload []byte, writes int) {
		t.Helper()
		if err := r.toClient(payload, dst); err != nil {
			t.Fatalf("fallback failed: %v", err)
		}
		if out.writes != writes || out.peer == nil || out.peer.String() != dst.String() ||
			!bytes.Equal(out.data, payload) || len(injected) != 2 {
			t.Fatalf("fallback: %d writes to %v, payload %d bytes, %d injected", out.writes, out.peer, len(out.data), len(injected))
		}
	}

	if err := r.toClient(make([]byte, 1136), dst); err != nil || len(injected) != 1 || out.writes != 0 {
		t.Fatalf("a 1136-byte datagram should be injected: err %v, injected %d", err, len(injected))
	}
	if err := r.toClient(make([]byte, injectMaxPacket-28), dst); err != nil || len(injected) != 2 ||
		len(injected[1]) != injectMaxPacket || out.writes != 0 {
		t.Fatalf("a packet at the MTU should be injected: err %v, injected %d, fallback writes %d", err, len(injected), out.writes)
	}
	checkFallback(bytes.Repeat([]byte{1}, injectMaxPacket-28+1), 1)
	refuse = true
	checkFallback([]byte("refused by injection"), 2)
	r.Inject = nil
	checkFallback([]byte("injection unavailable"), 3)
}

// An IPv6 destination is never injected as an IPv4 packet; toClient sends
// it through ClientOut6, and fails cleanly when the node has no IPv6 socket.
func TestToClientSendsIPv6ThroughClientOut6(t *testing.T) {
	out, out6 := &recordingPacketConn{}, &recordingPacketConn{}
	dst := netip.AddrPortFrom(netip.IPv6Loopback(), 61000)
	r := &Relay{
		ClientOut: out,
		InjectSrc: netip.AddrPortFrom(netip.IPv4Unspecified(), 4993),
		Inject: func([]byte) error {
			t.Fatal("an IPv6 datagram was injected")
			return nil
		},
	}
	payload := []byte("IPv6 client")
	if err := r.toClient(payload, dst); !errors.Is(err, errNoIPv6) || out.writes != 0 {
		t.Fatalf("no IPv6 socket: err %v, %d IPv4 writes", err, out.writes)
	}
	r.ClientOut6 = out6
	if err := r.toClient(payload, dst); err != nil || out.writes != 0 || out6.writes != 1 ||
		out6.peer.String() != dst.String() || !bytes.Equal(out6.data, payload) {
		t.Fatalf("IPv6: err %v, %d IPv4 writes, %d IPv6 writes to %v", err, out.writes, out6.writes, out6.peer)
	}
}
