package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net"
	"net/netip"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"gvisor.dev/gvisor/pkg/buffer"
	"gvisor.dev/gvisor/pkg/tcpip"
	"gvisor.dev/gvisor/pkg/tcpip/adapters/gonet"
	"gvisor.dev/gvisor/pkg/tcpip/header"
	"gvisor.dev/gvisor/pkg/tcpip/network/ipv4"
	"gvisor.dev/gvisor/pkg/tcpip/network/ipv6"
	"gvisor.dev/gvisor/pkg/tcpip/stack"
	"gvisor.dev/gvisor/pkg/tcpip/transport/udp"
	"gvisor.dev/gvisor/pkg/waiter"
	"tailscale.com/net/packet"
)

// These tests run the relay's tailnet-side UDP through gonet sockets on an
// in-memory gVisor stack, the same socket type tsnet's ListenPacket returns,
// with the node's IPv4 and IPv6 tailnet addresses on a link that records
// what it sends. No host socket is opened.

var (
	testNode4 = netip.MustParseAddr("100.64.0.1")
	testNode6 = netip.MustParseAddr("fd7a:115c:a1e0::1")
	testRadio = netip.MustParseAddrPort("172.30.1.1:4993")
)

// memLink is a gVisor link endpoint that records outbound packets and lets a
// test deliver inbound ones.
type memLink struct {
	mu   sync.Mutex
	d    stack.NetworkDispatcher
	sent chan []byte
}

func (l *memLink) MTU() uint32                                  { return 1280 }
func (l *memLink) SetMTU(uint32)                                {}
func (l *memLink) MaxHeaderLength() uint16                      { return 0 }
func (l *memLink) LinkAddress() tcpip.LinkAddress               { return "" }
func (l *memLink) SetLinkAddress(tcpip.LinkAddress)             {}
func (l *memLink) Capabilities() stack.LinkEndpointCapabilities { return 0 }
func (l *memLink) Wait()                                        {}
func (l *memLink) ARPHardwareType() header.ARPHardwareType      { return header.ARPHardwareNone }
func (l *memLink) AddHeader(*stack.PacketBuffer)                {}
func (l *memLink) ParseHeader(*stack.PacketBuffer) bool         { return true }
func (l *memLink) Close()                                       {}
func (l *memLink) SetOnCloseAction(func())                      {}

func (l *memLink) Attach(d stack.NetworkDispatcher) {
	l.mu.Lock()
	l.d = d
	l.mu.Unlock()
}

func (l *memLink) IsAttached() bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	return l.d != nil
}

func (l *memLink) WritePackets(pkts stack.PacketBufferList) (int, tcpip.Error) {
	for _, pkt := range pkts.AsSlice() {
		b := pkt.ToBuffer()
		select {
		case l.sent <- b.Flatten():
		default: // a test that stopped reading; NDP and MLD go here too
		}
		b.Release()
	}
	return pkts.Len(), nil
}

// memNet is the in-memory stack holding the node's two tailnet addresses.
type memNet struct {
	s       *stack.Stack
	link    *memLink
	pending [][]byte // UDP sent to a destination no one has asked for yet
}

func newMemNet(t *testing.T) *memNet {
	t.Helper()
	s := stack.New(stack.Options{
		NetworkProtocols:   []stack.NetworkProtocolFactory{ipv4.NewProtocol, ipv6.NewProtocol},
		TransportProtocols: []stack.TransportProtocolFactory{udp.NewProtocol},
	})
	t.Cleanup(s.Close)
	link := &memLink{sent: make(chan []byte, 64)}
	if err := s.CreateNIC(1, link); err != nil {
		t.Fatal(err)
	}
	for _, a := range []netip.Addr{testNode4, testNode6} {
		proto := ipv4.ProtocolNumber
		if a.Is6() {
			proto = ipv6.ProtocolNumber
		}
		pa := tcpip.ProtocolAddress{Protocol: proto, AddressWithPrefix: tcpip.AddrFromSlice(a.AsSlice()).WithPrefix()}
		if err := s.AddProtocolAddress(1, pa, stack.AddressProperties{}); err != nil {
			t.Fatal(err)
		}
	}
	s.SetRouteTable([]tcpip.Route{
		{Destination: header.IPv4EmptySubnet, NIC: 1},
		{Destination: header.IPv6EmptySubnet, NIC: 1},
	})
	return &memNet{s: s, link: link}
}

// listen opens a UDP socket on ap, as tsnet's ListenPacket does.
func (m *memNet) listen(t *testing.T, ap netip.AddrPort) net.PacketConn {
	t.Helper()
	proto := ipv4.ProtocolNumber
	if ap.Addr().Is6() {
		proto = ipv6.ProtocolNumber
	}
	var wq waiter.Queue
	ep, err := m.s.NewEndpoint(udp.ProtocolNumber, proto, &wq)
	if err != nil {
		t.Fatal(err)
	}
	if err := ep.Bind(tcpip.FullAddress{NIC: 1, Addr: tcpip.AddrFromSlice(ap.Addr().AsSlice()), Port: ap.Port()}); err != nil {
		t.Fatal(err)
	}
	c := gonet.NewUDPConn(&wq, ep)
	t.Cleanup(func() { c.Close() })
	return c
}

// deliver hands the stack an inbound IP packet, as Tailscale's netstack does.
func (m *memNet) deliver(pkt []byte) {
	proto := ipv4.ProtocolNumber
	if pkt[0]>>4 == 6 {
		proto = ipv6.ProtocolNumber
	}
	pb := stack.NewPacketBuffer(stack.PacketBufferOptions{Payload: buffer.MakeWithData(bytes.Clone(pkt))})
	m.link.mu.Lock()
	d := m.link.d
	m.link.mu.Unlock()
	d.DeliverNetworkPacket(proto, pb)
	pb.DecRef()
}

// nextUDP returns the next UDP datagram the stack sent to dst, keeping any
// sent elsewhere for a later call.
func (m *memNet) nextUDP(t *testing.T, dst netip.AddrPort) packet.Parsed {
	t.Helper()
	match := func(b []byte) (packet.Parsed, bool) {
		var p packet.Parsed
		p.Decode(b)
		return p, p.IPProto == 17 && p.Dst == dst
	}
	for i, b := range m.pending {
		if p, ok := match(b); ok {
			m.pending = append(m.pending[:i], m.pending[i+1:]...)
			return p
		}
	}
	deadline := time.After(5 * time.Second)
	for {
		select {
		case b := <-m.link.sent:
			p, ok := match(b)
			if ok {
				return p
			}
			if p.IPProto == 17 {
				m.pending = append(m.pending, b)
			}
		case <-deadline:
			t.Fatalf("nothing sent to %v", dst)
		}
	}
}

// buildUDP6 is an IPv6 UDP datagram with a valid checksum, for delivery.
func buildUDP6(src, dst netip.AddrPort, payload []byte) []byte {
	p := make([]byte, 40+8+len(payload))
	p[0] = 0x60
	binary.BigEndian.PutUint16(p[4:], uint16(8+len(payload)))
	p[6], p[7] = 17, 64
	s16, d16 := src.Addr().As16(), dst.Addr().As16()
	copy(p[8:24], s16[:])
	copy(p[24:40], d16[:])
	u := p[40:]
	binary.BigEndian.PutUint16(u[0:], src.Port())
	binary.BigEndian.PutUint16(u[2:], dst.Port())
	binary.BigEndian.PutUint16(u[4:], uint16(8+len(payload)))
	copy(u[8:], payload)
	acc := sum16(s16[:], 0)
	acc = sum16(d16[:], acc)
	acc += 17 + uint32(8+len(payload))
	c := ^foldSum(sum16(u, acc))
	if c == 0 {
		c = 0xffff
	}
	binary.BigEndian.PutUint16(u[6:], c)
	return p
}

type hostDatagram struct {
	data []byte
	to   netip.AddrPort
}

// hostStub stands in for a session's host socket in the radio's namespace:
// the radio's datagrams arrive on in, and what the relay sends the radio
// appears on sent.
type hostStub struct {
	in   chan []byte
	sent chan hostDatagram
	once sync.Once
	done chan struct{}
}

func (h *hostStub) ReadFromUDPAddrPort(b []byte) (int, netip.AddrPort, error) {
	select {
	case p := <-h.in:
		return copy(b, p), testRadio, nil
	case <-h.done:
		return 0, netip.AddrPort{}, net.ErrClosed
	}
}

func (h *hostStub) WriteToUDP(b []byte, a *net.UDPAddr) (int, error) {
	ap := a.AddrPort()
	h.sent <- hostDatagram{bytes.Clone(b), netip.AddrPortFrom(ap.Addr().Unmap(), ap.Port())}
	return len(b), nil
}

func (h *hostStub) LocalAddr() net.Addr {
	return &net.UDPAddr{IP: net.IPv4(172, 30, 1, 1), Port: 40000}
}

func (h *hostStub) Close() error {
	h.once.Do(func() { close(h.done) })
	return nil
}

// memSession registers a session for client on r, its UDP bound as
// `client udpport` binds it, with a host stub for the radio side.
func memSession(t *testing.T, r *Relay, id uint64, client netip.AddrPort) (*Session, *hostStub) {
	t.Helper()
	h := &hostStub{in: make(chan []byte, 4), sent: make(chan hostDatagram, 4), done: make(chan struct{})}
	c, cFar := net.Pipe()
	rd, rdFar := net.Pipe()
	t.Cleanup(func() { cFar.Close(); rdFar.Close() })
	s := &Session{id: id, relay: r, client: c, radio: rd, host: h, clientIP: client.Addr(), done: make(chan struct{})}
	r.mu.Lock()
	r.sessions[id] = s
	r.mu.Unlock()
	s.bindClientUDP(client)
	go s.radioToClientUDP()
	t.Cleanup(func() { s.close("test over") })
	return s, h
}

// idleListener accepts no control connections, so Serve only runs its pumps.
// Serve calls Accept once its setup is done, which closes waiting.
type idleListener struct {
	once, first sync.Once
	done        chan struct{}
	waiting     chan struct{}
}

func (l *idleListener) Accept() (net.Conn, error) {
	l.first.Do(func() { close(l.waiting) })
	<-l.done
	return nil, net.ErrClosed
}

func (l *idleListener) Close() error {
	l.once.Do(func() { close(l.done) })
	return nil
}

func (l *idleListener) Addr() net.Addr { return &net.TCPAddr{} }

// serveUDP starts Serve, as production does before any session exists, and
// returns once its pumps are running.
func serveUDP(t *testing.T, r *Relay) {
	t.Helper()
	l := &idleListener{done: make(chan struct{}), waiting: make(chan struct{})}
	go r.Serve(l)
	t.Cleanup(func() { l.Close() })
	<-l.waiting
}

func nextHost(t *testing.T, h *hostStub) hostDatagram {
	t.Helper()
	select {
	case d := <-h.sent:
		return d
	case <-time.After(5 * time.Second):
		t.Fatal("nothing reached the radio")
	}
	return hostDatagram{}
}

func eventually(t *testing.T, what string, cond func() bool) {
	t.Helper()
	for deadline := time.Now().Add(5 * time.Second); !cond(); time.Sleep(time.Millisecond) {
		if time.Now().After(deadline) {
			t.Fatal(what)
		}
	}
}

// The radio's VITA-49 reaches an IPv6 client from the node's IPv6 address,
// port 4993, as an IPv4 client's comes from the IPv4 one.
func TestIPv6ClientGetsVITA49(t *testing.T) {
	m := newMemNet(t)
	r := &Relay{RadioAddr: testRadio.Addr().String(),
		ClientOut:  m.listen(t, netip.AddrPortFrom(testNode4, 4993)),
		ClientOut6: m.listen(t, netip.AddrPortFrom(testNode6, 4993))}
	r.init()
	client := netip.MustParseAddrPort("[fd7a:115c:a1e0::2]:61000")
	s, h := memSession(t, r, 1, client)
	vita := vitaPacket(1, 0x40000000)
	h.in <- vita
	got := m.nextUDP(t, client)
	if got.IPVersion != 6 || got.Src != netip.AddrPortFrom(testNode6, 4993) || !bytes.Equal(got.Payload(), vita) {
		t.Fatalf("IPv6 client got v%d %v -> %v, %d bytes", got.IPVersion, got.Src, got.Dst, len(got.Payload()))
	}
	eventually(t, "the datagram was not counted as delivered", func() bool { return s.rxPackets.Load() == 1 })
	if s.toClientErrs.Load() != 0 {
		t.Fatalf("%d send failures", s.toClientErrs.Load())
	}
}

// An IPv6 client's TX audio and primes reach the radio, from the session's
// host socket, as an IPv4 client's do; a stranger's are dropped.
func TestIPv6ClientUDPReachesTheRadio(t *testing.T) {
	m := newMemNet(t)
	r := &Relay{RadioAddr: testRadio.Addr().String(),
		ClientTX6:    m.listen(t, netip.AddrPortFrom(testNode6, radioVitaInPort)),
		ClientPrime6: m.listen(t, netip.AddrPortFrom(testNode6, radioPrimePort))}
	r.init()
	serveUDP(t, r)
	client := netip.MustParseAddrPort("[fd7a:115c:a1e0::2]:61000")
	s, h := memSession(t, r, 1, client)

	stranger := netip.MustParseAddrPort("[fd7a:115c:a1e0::9]:61000")
	m.deliver(buildUDP6(stranger, netip.AddrPortFrom(testNode6, radioVitaInPort), []byte("stranger")))
	m.deliver(buildUDP6(client, netip.AddrPortFrom(testNode6, radioVitaInPort), []byte("tx audio")))
	if d := nextHost(t, h); string(d.data) != "tx audio" || d.to != netip.AddrPortFrom(testRadio.Addr(), radioVitaInPort) {
		t.Fatalf("radio got %q at %v", d.data, d.to)
	}
	m.deliver(buildUDP6(client, netip.AddrPortFrom(testNode6, radioPrimePort), []byte("prime")))
	if d := nextHost(t, h); string(d.data) != "prime" || d.to != netip.AddrPortFrom(testRadio.Addr(), radioPrimePort) {
		t.Fatalf("radio got %q at %v", d.data, d.to)
	}
	if n := s.txPackets.Load(); n != 1 {
		t.Fatalf("%d TX datagrams counted, want 1", n)
	}
}

// An IPv4 client still takes the injected path, and ClientOut when injection
// is refused; its TX reaches the radio through ClientTX.
func TestIPv4ClientUnchangedOnTheStack(t *testing.T) {
	m := newMemNet(t)
	injected := make(chan []byte, 4)
	var refuse atomic.Bool
	r := &Relay{RadioAddr: testRadio.Addr().String(),
		ClientTX:   m.listen(t, netip.AddrPortFrom(testNode4, radioVitaInPort)),
		ClientOut:  m.listen(t, netip.AddrPortFrom(testNode4, 4993)),
		ClientOut6: m.listen(t, netip.AddrPortFrom(testNode6, 4993)),
		InjectSrc:  netip.AddrPortFrom(testNode4, 4993),
		Inject: func(p []byte) error {
			if refuse.Load() {
				return errors.New("refused")
			}
			injected <- p
			return nil
		}}
	r.init()
	serveUDP(t, r)
	client := netip.MustParseAddrPort("100.64.0.2:61000")
	s, h := memSession(t, r, 1, client)

	vita := vitaPacket(2, 0x40000000)
	h.in <- vita
	var q packet.Parsed
	select {
	case p := <-injected:
		q.Decode(p)
	case <-time.After(5 * time.Second):
		t.Fatal("the datagram was not injected")
	}
	if q.IPVersion != 4 || q.Src != r.InjectSrc || q.Dst != client || !bytes.Equal(q.Payload(), vita) {
		t.Fatalf("injected v%d %v -> %v", q.IPVersion, q.Src, q.Dst)
	}
	eventually(t, "the injected datagram was not counted", func() bool { return s.rxPackets.Load() == 1 })
	refuse.Store(true)
	h.in <- vita
	got := m.nextUDP(t, client)
	if got.IPVersion != 4 || got.Src != netip.AddrPortFrom(testNode4, 4993) || !bytes.Equal(got.Payload(), vita) {
		t.Fatalf("IPv4 fallback: v%d %v -> %v", got.IPVersion, got.Src, got.Dst)
	}
	m.deliver(buildUDP4(client, netip.AddrPortFrom(testNode4, radioVitaInPort), []byte("tx audio")))
	if d := nextHost(t, h); string(d.data) != "tx audio" || d.to != netip.AddrPortFrom(testRadio.Addr(), radioVitaInPort) {
		t.Fatalf("radio got %q at %v", d.data, d.to)
	}
}

// An IPv4 and an IPv6 client at once: each gets its own session's VITA-49
// on its own family, and each one's TX reaches only its own session.
func TestIPv4AndIPv6ClientsAtOnce(t *testing.T) {
	m := newMemNet(t)
	r := &Relay{RadioAddr: testRadio.Addr().String(),
		ClientTX:   m.listen(t, netip.AddrPortFrom(testNode4, radioVitaInPort)),
		ClientOut:  m.listen(t, netip.AddrPortFrom(testNode4, 4993)),
		ClientTX6:  m.listen(t, netip.AddrPortFrom(testNode6, radioVitaInPort)),
		ClientOut6: m.listen(t, netip.AddrPortFrom(testNode6, 4993))}
	r.init()
	serveUDP(t, r)
	c4 := netip.MustParseAddrPort("100.64.0.2:61000")
	c6 := netip.MustParseAddrPort("[fd7a:115c:a1e0::2]:61000")
	_, h4 := memSession(t, r, 1, c4)
	_, h6 := memSession(t, r, 2, c6)

	h4.in <- []byte("to the IPv4 client")
	h6.in <- []byte("to the IPv6 client")
	if got := m.nextUDP(t, c4); got.IPVersion != 4 || string(got.Payload()) != "to the IPv4 client" {
		t.Fatalf("IPv4 client got v%d %q", got.IPVersion, got.Payload())
	}
	if got := m.nextUDP(t, c6); got.IPVersion != 6 || string(got.Payload()) != "to the IPv6 client" {
		t.Fatalf("IPv6 client got v%d %q", got.IPVersion, got.Payload())
	}
	m.deliver(buildUDP6(c6, netip.AddrPortFrom(testNode6, radioVitaInPort), []byte("from the IPv6 client")))
	m.deliver(buildUDP4(c4, netip.AddrPortFrom(testNode4, radioVitaInPort), []byte("from the IPv4 client")))
	if d := nextHost(t, h6); string(d.data) != "from the IPv6 client" {
		t.Fatalf("IPv6 session's radio socket got %q", d.data)
	}
	if d := nextHost(t, h4); string(d.data) != "from the IPv4 client" {
		t.Fatalf("IPv4 session's radio socket got %q", d.data)
	}
}

type closeCounter struct {
	net.PacketConn
	closed int
}

func (c *closeCounter) Close() error {
	c.closed++
	return nil
}

// IPv6 sockets open all together or not at all; a failure closes the ones
// already open and leaves the IPv4 relay to run without them.
func TestIPv6PortsOpenTogetherOrNotAtAll(t *testing.T) {
	var opened []*closeCounter
	listen := func(failAt int) func(int) (net.PacketConn, error) {
		return func(port int) (net.PacketConn, error) {
			if port == failAt {
				return nil, errors.New("refused")
			}
			c := &closeCounter{}
			opened = append(opened, c)
			return c, nil
		}
	}
	tx, prime, out, err := openIPv6UDP(listen(4993))
	if err == nil || tx != nil || prime != nil || out != nil || len(opened) != 2 ||
		opened[0].closed != 1 || opened[1].closed != 1 {
		t.Fatalf("failed open: err %v, sockets %v %v %v, %d opened", err, tx, prime, out, len(opened))
	}
	opened = nil
	tx, prime, out, err = openIPv6UDP(listen(0))
	if err != nil || tx != opened[0] || prime != opened[1] || out != opened[2] || opened[0].closed != 0 {
		t.Fatalf("open: err %v", err)
	}
}
