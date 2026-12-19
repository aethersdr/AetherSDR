package main

import (
	"bufio"
	"bytes"
	"errors"
	"fmt"
	"log"
	"net"
	"net/netip"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// SmartSDR ports on the radio. The radio sends VITA-49 from 4993 and accepts
// client VITA-49 (TX audio, DAX TX, netcw) on 4991; the TCP API is 4992.
const (
	radioAPIPort    = 4992
	radioVitaInPort = 4991
	radioPrimePort  = 4992
)

// Relay bridges tailnet clients to the radio. One Session per accepted
// control connection; UDP is demultiplexed by the client's tailnet address.
type Relay struct {
	RadioAddr string // SSDR_RADIO_ADDRESS, normally 172.30.1.1

	// DialRadio opens the radio API connection (net.Dial in production).
	DialRadio func() (net.Conn, error)
	// HostUDP opens the per-session UDP socket in the radio's network
	// namespace, bound to local: the address the shim's own radio connection
	// comes from, which is where the radio sends this session's VITA-49.
	// Bound there it no longer listens on the radio's LAN address, though
	// Linux still delivers to it a datagram a LAN host routes to that
	// address; the source filter (fromRadio) is what drops those.
	HostUDP func(local netip.Addr) (*net.UDPConn, error)

	// Tailnet-side UDP sockets: TX in (4991), primes in (4992), VITA out (4993).
	ClientTX    net.PacketConn
	ClientPrime net.PacketConn
	ClientOut   net.PacketConn
	// The same three on the node's IPv6 tailnet address, for clients that
	// connect over IPv6; nil when the node has none.
	ClientTX6, ClientPrime6, ClientOut6 net.PacketConn
	// Inject, when set, sends radio -> client datagrams straight to the
	// tailnet device as packets from InjectSrc (udp4.go); ClientOut stays
	// the path for anything that doesn't fit the tailnet MTU.
	Inject    func(pkt []byte) error
	InjectSrc netip.AddrPort

	// Authorize decides whether a tailnet peer may connect. It returns a
	// human-readable identity for logs.
	Authorize func(remote net.Addr) (string, bool)

	// MaxMTU clamps `network_mtu=` so VITA-49 fits the tunnel (0 = no clamp).
	MaxMTU int

	// Radio UDP ports; zero means the SmartSDR defaults (tests override).
	RadioTXPort, RadioPrimePort int

	// OpenForward opens a tailnet listener on port for a radio side channel
	// that only the requesting session may use (see forward.go). Nil
	// disables side-channel forwarding.
	OpenForward func(port int, session uint64, client netip.Addr, closed func() bool) error
	// ForgetForward withdraws a closed session from every side channel. Nil
	// when side channels are disabled.
	ForgetForward func(session uint64)

	// LocalAddrs lists this host's own addresses (net.InterfaceAddrs when
	// nil). Only the radio may feed a session's host socket: the container
	// shares the radio's network namespace, so the radio's datagrams carry
	// one of these addresses. Binding the socket to the radio-facing address
	// keeps it off the LAN address; this filter drops what still arrives.
	// The kernel normally drops a packet arriving from outside with a local
	// source address, but that depends on the radio's rp_filter and
	// accept_local settings.
	LocalAddrs func() []netip.Addr

	radioIP netip.Addr // RadioAddr, parsed once in init

	locals localAddrCache

	mu       sync.Mutex
	byClient map[netip.AddrPort]*Session // client UDP address -> session
	sessions map[uint64]*Session
	nextID   atomic.Uint64
	verbs    verbLog
}

// hostConn is a session's UDP socket in the radio's network namespace
// (*net.UDPConn from HostUDP).
type hostConn interface {
	ReadFromUDPAddrPort(b []byte) (int, netip.AddrPort, error)
	WriteToUDP(b []byte, addr *net.UDPAddr) (int, error)
	LocalAddr() net.Addr
	Close() error
}

var errNoIPv6 = errors.New("no tailnet IPv6 address for an IPv6 client")

// openIPv6UDP opens the client ports (TX, primes, VITA-49 out) on the node's
// IPv6 address. On any failure it closes what it opened and returns none, so
// trouble on IPv6 never stops the IPv4 relay.
func openIPv6UDP(listen func(port int) (net.PacketConn, error)) (tx, prime, out net.PacketConn, err error) {
	var opened []net.PacketConn
	for _, port := range []int{radioVitaInPort, radioPrimePort, 4993} {
		pc, err := listen(port)
		if err != nil {
			for _, o := range opened {
				o.Close()
			}
			return nil, nil, nil, err
		}
		opened = append(opened, pc)
	}
	return opened[0], opened[1], opened[2], nil
}

// Session is one AetherSDR control connection relayed to the radio.
type Session struct {
	id        uint64
	relay     *Relay
	who       string
	peer      string
	client    net.Conn
	radio     net.Conn
	host      hostConn
	clientIP  netip.Addr
	udpClient atomic.Pointer[netip.AddrPort] // where VITA-49 goes on the tailnet
	closeOnce sync.Once
	closed    atomic.Bool // set first in close, before side channels are withdrawn
	done      chan struct{}

	rxPackets, txPackets atomic.Uint64

	pendingMu         sync.Mutex
	pending           map[string]pendingReply // sequence numbers of commands whose replies the relay acts on
	pendingFullLogged bool                    // the cap on pending has been hit and logged

	// UDP diagnostics, reported in /v1/status and the caller's /v1/session.
	fromRadio, toClientErrs, maxDatagram atomic.Uint64
	// Datagrams on the host socket that did not come from the radio; dropped.
	fromOthers   atomic.Uint64
	lastRejected atomic.Pointer[string]
	vita         vitaStats
	lastSendErr  atomic.Pointer[string]

	// The shim's own MTU clamp, sent once after `client gui` with a sequence
	// number the client never uses; its reply is not forwarded.
	mtuInjected bool
	mtuSeq      string
}

func (r *Relay) init() {
	r.mu.Lock()
	if r.byClient == nil {
		r.byClient = map[netip.AddrPort]*Session{}
	}
	if r.sessions == nil {
		r.sessions = map[uint64]*Session{}
	}
	if a, err := netip.ParseAddr(r.RadioAddr); err == nil {
		r.radioIP = a.Unmap()
	}
	r.mu.Unlock()
}

// Serve accepts control connections until l is closed.
func (r *Relay) Serve(l net.Listener) error {
	r.init()
	if r.RadioTXPort == 0 {
		r.RadioTXPort = radioVitaInPort
	}
	if r.RadioPrimePort == 0 {
		r.RadioPrimePort = radioPrimePort
	}
	go r.pumpClientUDP(r.ClientTX, r.RadioTXPort, true)
	go r.pumpClientUDP(r.ClientPrime, r.RadioPrimePort, false)
	go r.pumpClientUDP(r.ClientTX6, r.RadioTXPort, true)
	go r.pumpClientUDP(r.ClientPrime6, r.RadioPrimePort, false)
	for {
		c, err := l.Accept()
		if err != nil {
			return err
		}
		go r.handle(c)
	}
}

func addrPortOf(a net.Addr) (netip.AddrPort, bool) {
	switch v := a.(type) {
	case *net.UDPAddr:
		ap := v.AddrPort()
		return netip.AddrPortFrom(ap.Addr().Unmap(), ap.Port()), true
	case *net.TCPAddr:
		ap := v.AddrPort()
		return netip.AddrPortFrom(ap.Addr().Unmap(), ap.Port()), true
	}
	ap, err := netip.ParseAddrPort(a.String())
	if err != nil {
		return netip.AddrPort{}, false
	}
	return netip.AddrPortFrom(ap.Addr().Unmap(), ap.Port()), true
}

func (r *Relay) handle(c net.Conn) {
	who, ok := "anonymous", true
	if r.Authorize != nil {
		who, ok = r.Authorize(c.RemoteAddr())
	}
	if !ok {
		log.Printf("reject control connection from %s (%s)", c.RemoteAddr(), who)
		c.Close()
		return
	}
	clientAP, okAddr := addrPortOf(c.RemoteAddr())
	if !okAddr {
		log.Printf("reject %s: unparseable address", c.RemoteAddr())
		c.Close()
		return
	}
	radio, err := r.DialRadio()
	if err != nil {
		log.Printf("radio dial failed for %s: %v", who, err)
		c.Close()
		return
	}
	local, okLocal := addrPortOf(radio.LocalAddr())
	if !okLocal {
		log.Printf("radio connection for %s has no local address: %v", who, radio.LocalAddr())
		radio.Close()
		c.Close()
		return
	}
	host, err := r.HostUDP(local.Addr())
	if err != nil {
		log.Printf("host UDP socket failed for %s: %v", who, err)
		radio.Close()
		c.Close()
		return
	}
	s := &Session{
		id: r.nextID.Add(1), relay: r, who: who, peer: peerName(who), client: c, radio: radio,
		host: host, clientIP: clientAP.Addr().Unmap(), done: make(chan struct{}),
	}
	log.Printf("session %d: %s from %s -> radio %s, host UDP %s", s.id, who, c.RemoteAddr(), radio.RemoteAddr(), host.LocalAddr())
	r.mu.Lock()
	r.sessions[s.id] = s
	r.mu.Unlock()
	// Check again now that the session is registered: an allowlist saved
	// during the radio dial above either finds this session (Revoke) or is
	// already in force for this check, so a connection can't slip between.
	if r.Authorize != nil {
		if who, ok := r.Authorize(c.RemoteAddr()); !ok {
			s.close(fmt.Sprintf("%s is no longer on the allowlist", who))
			return
		}
	}

	go s.radioToClientTCP()
	go s.clientToRadioTCP()
	go s.radioToClientUDP()
	<-s.done
	log.Printf("session %d closed (rx %d / tx %d datagrams)", s.id, s.rxPackets.Load(), s.txPackets.Load())
}

// close tears the whole session down. Closing the radio connection is what
// makes the radio drop this GUI client and unkey any transmitter it owns
// (Principle VI): the relay never keeps a radio session alive for a client
// it can no longer hear.
func (s *Session) close(reason string) {
	s.closeOnce.Do(func() {
		s.closed.Store(true)
		log.Printf("session %d: closing: %s", s.id, reason)
		s.radio.Close()
		s.client.Close()
		s.host.Close()
		s.relay.mu.Lock()
		delete(s.relay.sessions, s.id)
		for k, v := range s.relay.byClient {
			if v == s {
				delete(s.relay.byClient, k)
			}
		}
		s.relay.mu.Unlock()
		if s.relay.ForgetForward != nil {
			s.relay.ForgetForward(s.id)
		}
		close(s.done)
	})
}

// Radio -> client control bytes are forwarded verbatim, line by line, so
// replies that announce a side-channel port can open a tailnet forwarder
// before the client acts on them.
func (s *Session) radioToClientTCP() {
	br := bufio.NewReaderSize(s.radio, 64*1024)
	for {
		line, err := readLine(br, maxControlLine)
		if len(line) > 0 {
			var port int
			line, port = s.handleReply(line)
			if port > 0 && s.relay.OpenForward != nil {
				if ferr := s.relay.OpenForward(port, s.id, s.clientIP, s.closed.Load); ferr != nil {
					log.Printf("session %d: cannot forward radio port %d: %v", s.id, port, ferr)
				} else {
					log.Printf("session %d: forwarding radio side channel on TCP %d", s.id, port)
				}
			}
			if ours, accepted := s.injectedReply(line); ours {
				if !accepted {
					log.Printf("session %d: radio refused the MTU clamp: %s", s.id, bytes.TrimSpace(line))
				}
				continue
			}
			if _, werr := s.client.Write(line); werr != nil {
				s.close(fmt.Sprintf("client write failed: %v", werr))
				return
			}
		}
		if err != nil {
			s.close(fmt.Sprintf("radio side ended: %v", err))
			return
		}
	}
}

var (
	fileCmdRe  = regexp.MustCompile(`^C[A-Z]*(\d+)\|file (upload|download)\b`)
	infoCmdRe  = regexp.MustCompile(`^C[A-Z]*(\d+)\|info\s*$`)
	replyRe    = regexp.MustCompile(`^R(\d+)\|0+\|(\d+)\s*$`)
	okReplyRe  = regexp.MustCompile(`^R\d+\|0+\|`)
	anyReplyRe = regexp.MustCompile(`^R(\d+)\|`)
	verbRe     = regexp.MustCompile(`^C[A-Z]*\d+\|([a-z_]+)(?: ([a-z_]+))?`)
)

// pendingReply is what the relay does with the reply to a remembered command.
type pendingReply uint8

const (
	pendingTransfer pendingReply = iota + 1 // file upload/download: the reply names a side-channel port
	pendingInfo                             // info: the reply names the radio's LAN address
)

// noteCommand remembers file transfer and `info` commands, whose replies the
// relay acts on, and records the command verb for diagnostics.
func (s *Session) noteCommand(line []byte) {
	if m := verbRe.FindSubmatch(line); m != nil {
		v := string(m[1])
		if len(m[2]) > 0 {
			v += " " + string(m[2])
		}
		s.relay.verbs.add(v)
	}
	if m := fileCmdRe.FindSubmatch(line); m != nil {
		s.expectReply(string(m[1]), pendingTransfer)
	} else if m := infoCmdRe.FindSubmatch(line); m != nil {
		s.expectReply(string(m[1]), pendingInfo)
	}
}

// expectReply remembers that the reply to command seq needs what.
func (s *Session) expectReply(seq string, what pendingReply) {
	s.pendingMu.Lock()
	defer s.pendingMu.Unlock()
	if s.pending == nil {
		s.pending = map[string]pendingReply{}
	}
	// Bounded: a client that never reads its replies can't grow it.
	if len(s.pending) < maxPendingReplies {
		s.pending[seq] = what
		return
	}
	if !s.pendingFullLogged {
		s.pendingFullLogged = true
		log.Printf("session %d: %d replies already pending; not acting on the reply to C%s", s.id, maxPendingReplies, seq)
	}
}

// takeReply ends the wait for the reply to command seq and returns what that
// reply needs, or 0 if nothing was waiting. Any reply to the sequence number,
// failed ones included, ends it, so a stale entry can never act on a later
// reply.
func (s *Session) takeReply(seq string) pendingReply {
	s.pendingMu.Lock()
	defer s.pendingMu.Unlock()
	what, ok := s.pending[seq]
	if ok {
		delete(s.pending, seq)
	}
	return what
}

// maxPendingReplies bounds commands awaiting a reply the relay acts on.
const maxPendingReplies = 64

// handleReply acts on a radio line that answers a remembered command, and
// returns the line to forward. A successful reply to a file transfer command
// (`R<seq>|0|<port>`) returns the side-channel port to open; a successful
// reply to `info` has its ip= rewritten (rewriteInfo). Every other line is
// returned unchanged, with port 0.
func (s *Session) handleReply(line []byte) (out []byte, port int) {
	body := bytes.TrimRight(line, "\r\n")
	r := anyReplyRe.FindSubmatch(body)
	if r == nil {
		return line, 0
	}
	switch s.takeReply(string(r[1])) {
	case pendingTransfer:
		return line, transferPort(body)
	case pendingInfo:
		if okReplyRe.Match(body) {
			return s.rewriteInfo(line, body), 0
		}
	}
	return line, 0
}

// transferPort returns the port in a successful file transfer reply, or 0.
func transferPort(body []byte) int {
	m := replyRe.FindSubmatch(body)
	if m == nil {
		return 0
	}
	port, err := strconv.Atoi(string(m[2]))
	if err != nil || port < 1024 || port > 65535 || port == radioAPIPort {
		return 0
	}
	return port
}

// rewriteInfo puts the address the client dialed into a successful reply to
// its `info` command, in place of the radio's own `ip=`. That is the radio's
// LAN address, which a tailnet client can't reach, and a client that connects
// to the address `info` names rather than the one it was given (as SmartSDR
// for Mac does) would otherwise time out. Only that reply changes:
// `radio static_net_params` status is the radio's own setting, which a client
// may edit and send back. netmask= and gateway= are left as the radio sent
// them. body is line without its line ending.
func (s *Session) rewriteInfo(line, body []byte) []byte {
	local, ok := addrPortOf(s.client.LocalAddr())
	// Only an IPv4 address goes into ip=: a client that dialed the shim's
	// Tailscale IPv6 address (fd7a:…) gets the reply as the radio sent it,
	// rather than an address form clients may not expect.
	if !ok || !local.Addr().Is4() {
		log.Printf("session %d: client dialed %v, not an IPv4 address; info's ip= left as the radio sent it", s.id, s.client.LocalAddr())
		return line
	}
	out := replaceInfoIP(body, local.Addr().String())
	return append(out, line[len(body):]...)
}

// replaceInfoIP replaces the value of the reply's own ip= field: the first
// one that starts a field (after `|` or `,`) outside a quoted value, so a
// quoted value such as a nickname that contains ",ip=" is left alone. The
// value runs to the next `,`, space or tab. body is returned unchanged when it has
// no such field.
func replaceInfoIP(body []byte, ip string) []byte {
	quoted := false
	for i, c := range body {
		if c == '"' {
			quoted = !quoted
			continue
		}
		if quoted || (c != '|' && c != ',') || !bytes.HasPrefix(body[i+1:], []byte("ip=")) {
			continue
		}
		start := i + 1 + len("ip=")
		end := start
		for end < len(body) && body[end] != ',' && body[end] != ' ' && body[end] != '\t' {
			end++
		}
		out := make([]byte, 0, len(body)-(end-start)+len(ip))
		out = append(out, body[:start]...)
		out = append(out, ip...)
		return append(out, body[end:]...)
	}
	return body
}

var (
	udpportRe = regexp.MustCompile(`^(C[A-Z]*\d+\|client udpport )(\d+)\s*$`)
	mtuRe     = regexp.MustCompile(`(\bnetwork_mtu=)(\d+)`)
)

// rewriteLine adjusts the two commands that carry transport details:
// `client udpport N` (the radio must send to the relay's host socket, not to
// the client's port) and `network_mtu=` (VITA-49 must fit the tunnel MTU).
// It reports the client's own UDP port when it sees `client udpport`.
func (s *Session) rewriteLine(line []byte) ([]byte, int) {
	body := bytes.TrimRight(line, "\r\n")
	ending := line[len(body):]
	if m := udpportRe.FindSubmatch(body); m != nil {
		port, err := strconv.Atoi(string(m[2]))
		if err == nil && port > 0 && port < 65536 {
			hostPort := s.host.LocalAddr().(*net.UDPAddr).Port
			out := append([]byte{}, m[1]...)
			out = strconv.AppendInt(out, int64(hostPort), 10)
			return append(out, ending...), port
		}
	}
	if s.relay.MaxMTU > 0 && bytes.Contains(body, []byte("network_mtu=")) {
		out := mtuRe.ReplaceAllFunc(body, func(m []byte) []byte {
			sm := mtuRe.FindSubmatch(m)
			v, err := strconv.Atoi(string(sm[2]))
			if err != nil || v <= s.relay.MaxMTU {
				return m
			}
			return append(append([]byte{}, sm[1]...), strconv.Itoa(s.relay.MaxMTU)...)
		})
		return append(out, ending...), 0
	}
	return line, 0
}

// maxControlLine bounds one SmartSDR control line in either direction. The
// longest real ones (radio status and list replies) are a few KB; the cap
// only stops a peer from making the shim, which shares the radio's memory
// and has no container limit, buffer an endless line.
const maxControlLine = 1 << 20

var errLineTooLong = errors.New("control line longer than 1 MiB")

// readLine reads through the next '\n' like ReadBytes, but fails with
// errLineTooLong instead of growing past max. A final line without '\n' is
// returned with the reader's error, as ReadBytes does.
func readLine(br *bufio.Reader, max int) ([]byte, error) {
	var line []byte
	for {
		frag, err := br.ReadSlice('\n')
		if len(line)+len(frag) > max {
			return nil, errLineTooLong
		}
		line = append(line, frag...)
		if err != bufio.ErrBufferFull {
			return line, err
		}
	}
}

// Client -> radio control text, line by line so the two transport commands
// can be rewritten. All other bytes pass through unchanged.
func (s *Session) clientToRadioTCP() {
	br := bufio.NewReaderSize(s.client, 64*1024)
	for {
		line, err := readLine(br, maxControlLine)
		if len(line) > 0 {
			s.noteCommand(line)
			out, clientPort := s.rewriteLine(line)
			if clientPort > 0 {
				s.bindClientUDP(netip.AddrPortFrom(s.clientIP, uint16(clientPort)))
			}
			if _, werr := s.radio.Write(out); werr != nil {
				s.close(fmt.Sprintf("radio write failed: %v", werr))
				return
			}
			if inj := s.mtuInjection(line); inj != nil {
				if _, werr := s.radio.Write(inj); werr != nil {
					s.close(fmt.Sprintf("radio write failed: %v", werr))
					return
				}
			}
		}
		if err != nil {
			s.close(fmt.Sprintf("client side ended: %v", err))
			return
		}
	}
}

var clientGuiRe = regexp.MustCompile(`^C[A-Z]*\d+\|client gui\b`)

// mtuInjection returns the shim's own `client set network_mtu=` command to
// send right after the client's `client gui`, so VITA-49 fits the tunnel even
// when the client (SmartSDR, for one) never sets an MTU itself.
func (s *Session) mtuInjection(line []byte) []byte {
	if s.mtuInjected || s.relay.MaxMTU <= 0 || !clientGuiRe.Match(line) {
		return nil
	}
	s.mtuInjected = true
	s.pendingMu.Lock()
	s.mtuSeq = strconv.FormatUint(990000000+s.id, 10)
	s.pendingMu.Unlock()
	log.Printf("session %d: clamping radio network MTU to %d", s.id, s.relay.MaxMTU)
	return []byte(fmt.Sprintf("C%s|client set enforce_network_mtu=1 network_mtu=%d\n", s.mtuSeq, s.relay.MaxMTU))
}

// injectedReply reports whether line answers the shim's own command, and if
// so whether the radio accepted it.
func (s *Session) injectedReply(line []byte) (ours, accepted bool) {
	s.pendingMu.Lock()
	seq := s.mtuSeq
	s.pendingMu.Unlock()
	if seq == "" || !bytes.HasPrefix(line, []byte("R"+seq+"|")) {
		return false, false
	}
	return true, okReplyRe.Match(line)
}

// bindClientUDP points the session's UDP at ap. A repeated `client udpport`
// (AetherSDR retries after a collision) replaces the earlier address, which
// would otherwise keep relaying that port's datagrams into this session.
func (s *Session) bindClientUDP(ap netip.AddrPort) {
	prev := s.udpClient.Swap(&ap)
	s.relay.mu.Lock()
	if prev != nil && *prev != ap && s.relay.byClient[*prev] == s {
		delete(s.relay.byClient, *prev)
	}
	s.relay.byClient[ap] = s
	s.relay.mu.Unlock()
	log.Printf("session %d: client UDP %s <-> host %s", s.id, ap, s.host.LocalAddr())
}

// Radio -> client VITA-49: everything the radio sends to this session's host
// socket goes to the client's registered tailnet address. Datagrams from any
// other sender (a LAN host that found the port) are dropped and counted.
func (s *Session) radioToClientUDP() {
	buf := make([]byte, 65536)
	for {
		n, src, err := s.host.ReadFromUDPAddrPort(buf)
		if err != nil {
			s.close(fmt.Sprintf("host UDP ended: %v", err))
			return
		}
		if !s.relay.fromRadio(src.Addr()) {
			// Dropping must stay cheap under a flood: name the sender only on
			// the 1st, 2nd, 4th, 8th… drop.
			if n := s.fromOthers.Add(1); n&(n-1) == 0 {
				from := src.String()
				s.lastRejected.Store(&from)
				if n == 1 {
					log.Printf("session %d: dropping datagrams from %s: not the radio", s.id, from)
				}
			}
			continue
		}
		s.fromRadio.Add(1)
		s.vita.note(buf[:n])
		if uint64(n) > s.maxDatagram.Load() {
			s.maxDatagram.Store(uint64(n))
		}
		dst := s.udpClient.Load()
		if dst == nil {
			continue // radio is early; the client hasn't registered yet
		}
		if err := s.relay.toClient(buf[:n], *dst); err == nil {
			s.rxPackets.Add(1)
		} else {
			s.toClientErrs.Add(1)
			msg := err.Error()
			s.lastSendErr.Store(&msg)
		}
	}
}

// toClient sends one radio datagram to the client. An IPv4 client's is
// injected into the tailnet device when the relay can (udp4.go), otherwise
// sent through ClientOut; an IPv6 client's goes through ClientOut6.
func (r *Relay) toClient(p []byte, dst netip.AddrPort) error {
	if !dst.Addr().Is4() {
		if r.ClientOut6 == nil {
			return errNoIPv6
		}
		_, err := r.ClientOut6.WriteTo(p, net.UDPAddrFromAddrPort(dst))
		return err
	}
	if r.Inject != nil && r.InjectSrc.Addr().Is4() && 28+len(p) <= injectMaxPacket {
		if err := r.Inject(buildUDP4(r.InjectSrc, dst, p)); err == nil {
			return nil
		}
	}
	_, err := r.ClientOut.WriteTo(p, net.UDPAddrFromAddrPort(dst))
	return err
}

// fromRadio reports whether a host-socket datagram's source is the radio:
// RadioAddr or one of this host's own addresses. The address list is
// re-read at most once a second, when an unknown source arrives.
func (r *Relay) fromRadio(a netip.Addr) bool {
	a = a.Unmap()
	if r.radioIP.IsValid() && r.radioIP == a {
		return true
	}
	return r.locals.has(a, r.LocalAddrs)
}

// localAddrCache answers "is this one of the host's own addresses?" without
// a netlink dump per question: the set is re-read at most once a second,
// and only when an unknown address is asked about. A failed listing keeps
// the previous set rather than refusing everything until the next refresh.
type localAddrCache struct {
	mu  sync.Mutex
	set map[netip.Addr]bool
	at  time.Time
}

// has reports whether a is a host address; list is interfaceAddrs when nil.
func (c *localAddrCache) has(a netip.Addr, list func() []netip.Addr) bool {
	a = a.Unmap()
	c.mu.Lock()
	known, stale := c.set[a], c.set == nil || time.Since(c.at) > time.Second
	if known || !stale {
		c.mu.Unlock()
		return known
	}
	c.at = time.Now() // one refresh at a time; others answer from the old set
	c.mu.Unlock()
	if list == nil {
		list = interfaceAddrs
	}
	addrs := list() // a netlink dump, outside the lock
	c.mu.Lock()
	defer c.mu.Unlock()
	if len(addrs) > 0 || c.set == nil {
		c.set = map[netip.Addr]bool{}
		for _, l := range addrs {
			c.set[l.Unmap()] = true
		}
	}
	return c.set[a]
}

func interfaceAddrs() []netip.Addr {
	as, err := net.InterfaceAddrs()
	if err != nil {
		log.Printf("listing local addresses: %v", err)
		return nil
	}
	out := make([]netip.Addr, 0, len(as))
	for _, a := range as {
		if p, ok := a.(*net.IPNet); ok {
			if ip, ok := netip.AddrFromSlice(p.IP); ok {
				out = append(out, ip.Unmap())
			}
		}
	}
	return out
}

// Client -> radio datagrams (TX VITA-49 on 4991, primes on 4992) leave from
// the session's host socket, so the radio sees one address per client, as it
// would on a LAN.
func (r *Relay) pumpClientUDP(pc net.PacketConn, radioPort int, countTX bool) {
	if pc == nil {
		return
	}
	buf := make([]byte, 65536)
	dst := &net.UDPAddr{IP: net.ParseIP(r.RadioAddr), Port: radioPort}
	for {
		n, src, err := pc.ReadFrom(buf)
		if err != nil {
			log.Printf("tailnet UDP %d ended: %v", radioPort, err)
			return
		}
		ap, ok := addrPortOf(src)
		if !ok {
			continue
		}
		r.mu.Lock()
		s := r.byClient[ap]
		r.mu.Unlock()
		if s == nil {
			continue // unknown sender: drop (Principle VII)
		}
		if _, err := s.host.WriteToUDP(buf[:n], dst); err == nil && countTX {
			s.txPackets.Add(1)
		}
	}
}

// waitClosed is used by tests.
func (s *Session) waitClosed(d time.Duration) bool {
	select {
	case <-s.done:
		return true
	case <-time.After(d):
		return false
	}
}

// RecentCommands reports recently seen command verbs (no arguments).
func (r *Relay) RecentCommands() []string { return r.verbs.snapshot() }

// SessionInfo is one relayed session's UDP picture, for /v1/status.
type SessionInfo struct {
	ID            uint64 `json:"id"`
	Peer          string `json:"peer"` // tailnet machine name, never a login
	ClientUDP     string `json:"client_udp"`
	FromRadio     uint64 `json:"from_radio"`
	ToClient      uint64 `json:"to_client"`
	ToClientFails uint64 `json:"to_client_failures"`
	FromClient    uint64 `json:"from_client"`
	MaxDatagram   uint64 `json:"max_datagram"`
	LastSendError string `json:"last_send_error"`
	// Datagrams on the host socket from anything but the radio, dropped.
	// Nonzero on a healthy session would mean the radio's own source
	// address isn't recognised, so its VITA-49 is being dropped too.
	// LastRejected names a recent sender; it is a station-LAN address, so
	// only /v1/status (on the LAN) carries it, never /v1/session.
	FromOthers   uint64 `json:"from_other_sources"`
	LastRejected string `json:"last_rejected_source,omitempty"`
	// Per-stream packets and sequence gaps as datagrams leave the radio,
	// before the tunnel.
	Streams []StreamInfo `json:"streams"`

	clientIP netip.Addr // matches /v1/session callers; never serialized
}

// Sessions reports every relayed session's UDP counters.
func (r *Relay) Sessions() []SessionInfo {
	r.mu.Lock()
	all := make([]*Session, 0, len(r.sessions))
	for _, s := range r.sessions {
		all = append(all, s)
	}
	r.mu.Unlock()
	out := make([]SessionInfo, 0, len(all))
	for _, s := range all {
		info := SessionInfo{
			ID: s.id, Peer: s.peer, FromRadio: s.fromRadio.Load(), ToClient: s.rxPackets.Load(),
			ToClientFails: s.toClientErrs.Load(), FromClient: s.txPackets.Load(),
			MaxDatagram: s.maxDatagram.Load(),
			Streams:     s.vita.snapshot(),
			clientIP:    s.clientIP,
		}
		if ap := s.udpClient.Load(); ap != nil {
			info.ClientUDP = ap.String()
		}
		if e := s.lastSendErr.Load(); e != nil {
			info.LastSendError = *e
		}
		info.FromOthers = s.fromOthers.Load()
		if e := s.lastRejected.Load(); e != nil {
			info.LastRejected = *e
		}
		out = append(out, info)
	}
	return out
}

// SessionCount reports how many AetherSDR sessions are being relayed.
func (r *Relay) SessionCount() int {
	r.mu.Lock()
	defer r.mu.Unlock()
	return len(r.sessions)
}

// Revoke ends every session whose caller authorize now refuses; each closes
// its radio connection, so the radio drops that client and unkeys anything it
// owned (Principle VI). It reports how many it ended.
func (r *Relay) Revoke(authorize func(net.Addr) (string, bool)) int {
	r.mu.Lock()
	all := make([]*Session, 0, len(r.sessions))
	for _, s := range r.sessions {
		all = append(all, s)
	}
	r.mu.Unlock()
	n := 0
	for _, s := range all {
		if who, ok := authorize(s.client.RemoteAddr()); !ok {
			s.close(fmt.Sprintf("%s is no longer on the allowlist", who))
			n++
		}
	}
	return n
}

// CloseAll ends every session; each one closes its radio connection, so the
// radio drops those clients (Principle VI). Used when the tailnet goes away.
func (r *Relay) CloseAll(reason string) {
	r.mu.Lock()
	all := make([]*Session, 0, len(r.sessions))
	for _, s := range r.sessions {
		all = append(all, s)
	}
	r.mu.Unlock()
	for _, s := range all {
		s.close(reason)
	}
}

// peerName drops the login from "login on machine", keeping the machine name.
func peerName(who string) string {
	if i := strings.LastIndex(who, " on "); i >= 0 {
		return who[i+len(" on "):]
	}
	return who
}
