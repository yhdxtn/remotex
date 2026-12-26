package main

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"net/netip"
	"runtime"
	"sync"
	"sync/atomic"
	"time"

	"github.com/quic-go/quic-go"
)

// The control panel and arbitrary TCP destinations are never exposed.
var tcpPorts = [...]int{47989, 47984, 48010}
var udpPorts = [...]int{47998, 47999, 48000}

func addr(viewer bool, port int) string {
	if viewer {
		return fmt.Sprintf("127.0.0.2:%d", port)
	}
	return fmt.Sprintf("127.0.0.1:%d", port)
}

func forward(ctx context.Context, c net.Conn, s *quic.Stream) {
	defer c.Close()
	defer s.CancelRead(0)
	stop := context.AfterFunc(ctx, func() { c.Close(); s.CancelRead(0); s.CancelWrite(0) })
	defer stop()
	done := make(chan struct{})
	go func() {
		_, _ = io.Copy(s, c)
		_ = s.Close()
		close(done)
	}()
	_, _ = io.Copy(c, s)
	_ = c.(*net.TCPConn).CloseWrite()
	_ = c.SetReadDeadline(time.Now().Add(5 * time.Second))
	<-done
}

func receiveTCP(ctx context.Context, q *quic.Conn, tools *auxiliary) error {
	var toolStream atomic.Bool
	for {
		stream, err := q.AcceptStream(ctx)
		if err != nil {
			return err
		}
		go func() {
			var selector [1]byte
			_ = stream.SetReadDeadline(time.Now().Add(4 * time.Second))
			if _, err := io.ReadFull(stream, selector[:]); err != nil {
				stream.CancelRead(1)
				stream.CancelWrite(1)
				return
			}
			_ = stream.SetReadDeadline(time.Time{})
			if tools != nil && selector[0] == auxSelector && toolStream.CompareAndSwap(false, true) {
				tools.exchange(ctx, stream)
				return
			}
			if int(selector[0]) >= len(tcpPorts) {
				stream.CancelRead(1)
				stream.CancelWrite(1)
				return
			}
			dial := net.Dialer{Timeout: 3 * time.Second}
			c, err := dial.DialContext(ctx, "tcp4", addr(false, tcpPorts[selector[0]]))
			if err != nil {
				stream.CancelRead(1)
				stream.CancelWrite(1)
				return
			}
			forward(ctx, c, stream)
		}()
	}
}

func sendTCP(ctx context.Context, q *quic.Conn, listener net.Listener, index int) error {
	for {
		c, err := listener.Accept()
		if err != nil {
			return err
		}
		go func() {
			// HTTP, TLS and RTSP all start with client data. Send the port
			// selector in that same write, avoiding a separate QUIC packet
			// for every short-lived pairing and RTSP connection.
			var first [payloadSize]byte
			first[0] = byte(index)
			stop := context.AfterFunc(ctx, func() { c.Close() })
			_ = c.SetReadDeadline(time.Now().Add(4 * time.Second))
			n, _ := c.Read(first[1:])
			stop()
			if n == 0 {
				c.Close()
				return
			}
			_ = c.SetReadDeadline(time.Time{})
			stream, err := q.OpenStreamSync(ctx)
			if err != nil {
				c.Close()
				return
			}
			if _, err = stream.Write(first[:n+1]); err != nil {
				c.Close()
				stream.CancelRead(1)
				stream.CancelWrite(1)
				return
			}
			forward(ctx, c, stream)
		}()
	}
}

type flow struct {
	socket *net.UDPConn
	peer   atomic.Pointer[netip.AddrPort]
}

const (
	frameHeaderSize = 7
	payloadSize     = 1100
	maxFragments    = 8
)

func (f *flow) upload(q *quic.Conn, viewer bool, index byte) error {
	buffer := make([]byte, frameHeaderSize+8192)
	payload := buffer[frameHeaderSize:]
	var seq uint32
	for {
		var n int
		var err error
		var from netip.AddrPort
		if viewer {
			n, from, err = f.socket.ReadFromUDPAddrPort(payload)
		} else {
			n, err = f.socket.Read(payload)
		}
		if err != nil {
			return err
		}
		if viewer {
			if current := f.peer.Load(); current == nil || *current != from {
				peer := from
				f.peer.Store(&peer)
			}
		}
		seq++
		if err := sendFragments(buffer[:frameHeaderSize+n], index, seq, q.SendDatagram); err != nil {
			return err
		}
	}
}

// The first header uses reserved space. Each later header reuses the tail of
// the previous fragment. quic-go v0.66.0 copies data before SendDatagram returns.
func sendFragments(buffer []byte, index byte, seq uint32, send func([]byte) error) error {
	n := len(buffer) - frameHeaderSize
	count := byte((n + payloadSize - 1) / payloadSize)
	for pos := 0; pos < n; pos += payloadSize {
		end := min(n, pos+payloadSize)
		frame := buffer[pos : frameHeaderSize+end]
		frame[0] = index
		binary.BigEndian.PutUint32(frame[1:5], seq)
		frame[5], frame[6] = byte(pos/payloadSize), count
		if err := send(frame); err != nil {
			return err
		}
	}
	return nil
}

type fragmentSet struct {
	seq   uint32
	count byte
	parts [maxFragments][]byte
}

func (s *fragmentSet) add(seq uint32, index, count byte, data, scratch []byte) []byte {
	if count < 1 || count > maxFragments || index >= count || len(data) > payloadSize {
		return nil
	}
	if count == 1 {
		return data
	}
	if seq != s.seq || count != s.count {
		*s = fragmentSet{seq: seq, count: count}
	}
	s.parts[index] = data
	for _, part := range s.parts[:count] {
		if part == nil {
			return nil
		}
	}
	packet := scratch[:0]
	for _, part := range s.parts[:count] {
		packet = append(packet, part...)
	}
	*s = fragmentSet{}
	return packet
}

func download(ctx context.Context, q *quic.Conn, viewer bool, flows []*flow) error {
	var pending [3][64]fragmentSet
	// Both UDP writes complete before this goroutine reuses the assembly buffer.
	scratch := make([]byte, 0, maxFragments*payloadSize)
	for {
		msg, err := q.ReceiveDatagram(ctx)
		if err != nil {
			return err
		}
		if len(msg) <= frameHeaderSize || int(msg[0]) >= len(flows) {
			continue
		}
		f := flows[msg[0]]
		seq := binary.BigEndian.Uint32(msg[1:5])
		packet := pending[msg[0]][seq%64].add(seq, msg[5], msg[6], msg[frameHeaderSize:], scratch)
		if packet == nil {
			continue
		}
		if viewer {
			if peer := f.peer.Load(); peer != nil {
				_, err = f.socket.WriteToUDPAddrPort(packet, *peer)
			}
		} else {
			_, err = f.socket.Write(packet)
		}
		if err != nil {
			return err
		}
	}
}

const (
	hostReadyAck    byte = 1
	desktopLocked   byte = 2
	desktopUnlocked byte = 3
	desktopSecure   byte = 4
)

// Only the capability bit is signaled through the server. The optional
// geometry travels with the first byte on the authenticated ready stream.
type hostDisplay struct {
	Width  uint32 `json:"host_width,omitempty"`
	Height uint32 `json:"host_height,omitempty"`
	Hz     uint32 `json:"host_hz,omitempty"`
}

func (d hostDisplay) addTo(message map[string]any) {
	if d.Width > 0 {
		message["host_width"] = d.Width
	}
	if d.Height > 0 {
		message["host_height"] = d.Height
	}
	if d.Hz > 0 {
		message["host_hz"] = d.Hz
	}
}

func writeReady(stream io.Writer, display *hostDisplay) error {
	data := []byte{hostReadyAck}
	if display != nil {
		data = binary.BigEndian.AppendUint32(data, display.Width)
		data = binary.BigEndian.AppendUint32(data, display.Height)
		data = binary.BigEndian.AppendUint32(data, display.Hz)
	}
	_, err := stream.Write(data)
	return err
}

func readReady(ctx context.Context, stream *quic.ReceiveStream, display *hostDisplay) error {
	stop := context.AfterFunc(ctx, func() { stream.CancelRead(0) })
	defer stop()
	var ack [1]byte
	if _, err := io.ReadFull(stream, ack[:]); err != nil || ack[0] != hostReadyAck {
		return errors.New("host did not become ready")
	}
	if display == nil {
		return nil
	}
	_ = stream.SetReadDeadline(time.Now().Add(4 * time.Second))
	defer stream.SetReadDeadline(time.Time{})
	return binary.Read(stream, binary.BigEndian, display)
}

// After readiness each byte represents one state change, independently of video.
func desktopStage(state byte) string {
	switch state {
	case desktopLocked:
		return "locked"
	case desktopUnlocked:
		return "unlocked"
	case desktopSecure:
		return "secure_desktop"
	}
	return ""
}

func sendDesktopState(ctx context.Context, cancel context.CancelFunc, stream *quic.SendStream, secureHost bool, tools *auxiliary) {
	defer stream.Close()
	if runtime.GOOS == "linux" {
		// X11 sharing requires the lock-state monitor for the entire session.
		defer cancel()
	}
	ticker := time.NewTicker(750 * time.Millisecond)
	defer ticker.Stop()
	var previous byte
	for {
		state := desktopState()
		if runtime.GOOS == "linux" && state != desktopUnlocked {
			return
		}
		if secureHost && state == desktopLocked {
			state = desktopSecure
		}
		if state != 0 && state != previous {
			if tools != nil {
				_ = tools.output.Encode(map[string]string{"stage": desktopStage(state)})
			}
			_ = stream.SetWriteDeadline(time.Now().Add(2 * time.Second))
			if _, err := stream.Write([]byte{state}); err != nil {
				return
			}
			previous = state
		}
		select {
		case <-ctx.Done():
			return
		case <-ticker.C:
		}
	}
}

func receiveDesktopState(ctx context.Context, stream *quic.ReceiveStream, progress func(string)) {
	stop := context.AfterFunc(ctx, func() { stream.CancelRead(0) })
	defer stop()
	var state [1]byte
	for {
		if _, err := io.ReadFull(stream, state[:]); err != nil {
			return
		}
		if stage := desktopStage(state[0]); stage != "" {
			progress(stage)
		}
	}
}

func bridge(ctx context.Context, q *quic.Conn, viewer bool, display *hostDisplay, ready func() error, progress func(string), secureHost bool, tools *auxiliary) error {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	var group sync.WaitGroup
	var sockets []io.Closer
	defer func() {
		cancel()
		for _, socket := range sockets {
			socket.Close()
		}
		group.Wait()
	}()
	failures := make(chan error, 8)
	run := func(fn func() error) { group.Go(func() { failures <- fn() }) }
	flows := make([]*flow, 0, 3)
	for i, port := range udpPorts {
		endpoint, err := net.ResolveUDPAddr("udp4", addr(viewer, port))
		if err != nil {
			return err
		}
		var socket *net.UDPConn
		if viewer {
			socket, err = net.ListenUDP("udp4", endpoint)
		} else {
			socket, err = net.DialUDP("udp4", nil, endpoint)
		}
		if err != nil {
			return err
		}
		sockets = append(sockets, socket)
		f := &flow{socket: socket}
		flows = append(flows, f)
		run(func() error { return f.upload(q, viewer, byte(i)) })
	}
	run(func() error { return download(ctx, q, viewer, flows) })
	var stateStream func()
	if viewer {
		for i, port := range tcpPorts {
			l, err := net.Listen("tcp4", addr(true, port))
			if err != nil {
				return err
			}
			sockets = append(sockets, l)
			run(func() error { return sendTCP(ctx, q, l, i) })
		}
		stream, err := q.AcceptUniStream(ctx)
		if err != nil {
			return err
		}
		if err = readReady(ctx, stream, display); err != nil {
			return err
		}
		stateStream = func() { receiveDesktopState(ctx, stream, progress) }
	} else {
		run(func() error { return receiveTCP(ctx, q, tools) })
		stream, err := q.OpenUniStreamSync(ctx)
		if err != nil {
			return err
		}
		if err = writeReady(stream, display); err != nil {
			return err
		}
		stateStream = func() { sendDesktopState(ctx, cancel, stream, secureHost, tools) }
	}
	if err := ready(); err != nil {
		return err
	}
	group.Go(stateStream)
	if viewer && tools != nil {
		group.Go(func() { tools.open(ctx, q) })
	}
	select {
	case err := <-failures:
		return err
	case <-ctx.Done():
		return ctx.Err()
	}
}
