package main

import (
	"context"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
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

func receiveTCP(ctx context.Context, q *quic.Conn) error {
	for {
		stream, err := q.AcceptStream(ctx)
		if err != nil {
			return err
		}
		go func() {
			var selector [1]byte
			_ = stream.SetReadDeadline(time.Now().Add(4 * time.Second))
			if _, err := io.ReadFull(stream, selector[:]); err != nil || int(selector[0]) >= len(tcpPorts) {
				stream.CancelRead(1)
				stream.CancelWrite(1)
				return
			}
			_ = stream.SetReadDeadline(time.Time{})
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
			stream, err := q.OpenStreamSync(ctx)
			if err != nil {
				c.Close()
				return
			}
			if _, err = stream.Write([]byte{byte(index)}); err != nil {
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
	peer   atomic.Pointer[net.UDPAddr]
}

const payloadSize = 1100

func (f *flow) upload(q *quic.Conn, viewer bool, index byte) error {
	packet := make([]byte, 8192)
	var seq uint32
	for {
		n, from, err := f.socket.ReadFromUDP(packet)
		if err != nil {
			return err
		}
		if viewer {
			f.peer.Store(from)
		}
		seq++
		for pos := 0; pos < n; pos += payloadSize {
			end := min(n, pos+payloadSize)
			frame := make([]byte, 7+end-pos)
			frame[0] = index
			binary.BigEndian.PutUint32(frame[1:5], seq)
			frame[5], frame[6] = byte(pos/payloadSize), byte((n+payloadSize-1)/payloadSize)
			copy(frame[7:], packet[pos:end])
			if err = q.SendDatagram(frame); err != nil {
				return err
			}
		}
	}
}

type fragmentSet struct {
	seq   uint32
	count byte
	parts [8][]byte
}

func (s *fragmentSet) add(seq uint32, index, count byte, data []byte) []byte {
	if count < 1 || count > 8 || index >= count || len(data) > payloadSize {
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
	var packet []byte
	for _, part := range s.parts[:count] {
		packet = append(packet, part...)
	}
	*s = fragmentSet{}
	return packet
}

func download(ctx context.Context, q *quic.Conn, viewer bool, flows []*flow) error {
	var pending [3][64]fragmentSet
	for {
		msg, err := q.ReceiveDatagram(ctx)
		if err != nil {
			return err
		}
		if len(msg) < 8 || int(msg[0]) >= len(flows) {
			continue
		}
		f := flows[msg[0]]
		seq := binary.BigEndian.Uint32(msg[1:5])
		packet := pending[msg[0]][seq%64].add(seq, msg[5], msg[6], msg[7:])
		if packet == nil {
			continue
		}
		if viewer {
			if peer := f.peer.Load(); peer != nil {
				_, err = f.socket.WriteToUDP(packet, peer)
			}
		} else {
			_, err = f.socket.Write(packet)
		}
		if err != nil {
			return err
		}
	}
}

func bridge(ctx context.Context, q *quic.Conn, viewer bool, ready func() error) error {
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
		var ack [1]byte
		if _, err = io.ReadFull(stream, ack[:]); err != nil || ack[0] != 1 {
			return errors.New("host did not become ready")
		}
	} else {
		run(func() error { return receiveTCP(ctx, q) })
		stream, err := q.OpenUniStreamSync(ctx)
		if err != nil {
			return err
		}
		if _, err = stream.Write([]byte{1}); err != nil {
			return err
		}
		_ = stream.Close()
	}
	if err := ready(); err != nil {
		return err
	}
	select {
	case err := <-failures:
		return err
	case <-ctx.Done():
		return ctx.Err()
	}
}
