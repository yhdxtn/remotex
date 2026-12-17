package main

import (
	"bufio"
	"context"
	"encoding/json"
	"io"
	"sync"
	"time"

	"github.com/quic-go/quic-go"
)

const (
	auxSelector = 0x52
	maxAuxLine  = 256 << 10
)

type sessionOutput struct {
	mu      sync.Mutex
	encoder *json.Encoder
}

func (w *sessionOutput) Encode(message any) error {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.encoder.Encode(message)
}

type auxiliary struct {
	input  <-chan json.RawMessage
	output *sessionOutput
}

func scanMessages(r io.Reader, each func(json.RawMessage) bool) {
	scanner := bufio.NewScanner(r)
	scanner.Buffer(make([]byte, 4096), maxAuxLine)
	for scanner.Scan() {
		line := scanner.Bytes()
		if len(line) == 0 || line[0] != '{' || !json.Valid(line) || !each(append(json.RawMessage(nil), line...)) {
			return
		}
	}
}

func localMessages(ctx context.Context, r io.Reader, disconnected context.CancelFunc) <-chan json.RawMessage {
	messages := make(chan json.RawMessage, 4)
	go func() {
		defer disconnected()
		defer close(messages)
		scanMessages(r, func(line json.RawMessage) bool {
			select {
			case messages <- line:
				return true
			case <-ctx.Done():
				return false
			}
		})
	}()
	return messages
}

func (a *auxiliary) open(ctx context.Context, q *quic.Conn) {
	s, err := q.OpenStreamSync(ctx)
	if err != nil {
		return
	}
	_ = s.SetWriteDeadline(time.Now().Add(4 * time.Second))
	if _, err = s.Write([]byte{auxSelector}); err != nil {
		s.CancelRead(1)
		s.CancelWrite(1)
		return
	}
	a.exchange(ctx, s)
}

func (a *auxiliary) exchange(ctx context.Context, s *quic.Stream) {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	stop := context.AfterFunc(ctx, func() { s.CancelRead(0); s.CancelWrite(0) })
	defer stop()
	defer s.CancelRead(0)
	defer s.CancelWrite(0)
	if a.output.Encode(map[string]bool{"tools": true}) != nil {
		return
	}
	defer a.output.Encode(map[string]bool{"tools": false})
	finished := make(chan struct{})
	go func() {
		defer close(finished)
		defer s.CancelRead(0)
		for {
			select {
			case <-ctx.Done():
				return
			case line, ok := <-a.input:
				if !ok {
					return
				}
				_ = s.SetWriteDeadline(time.Now().Add(15 * time.Second))
				if _, err := s.Write(append(line, '\n')); err != nil {
					return
				}
			}
		}
	}()
	scanMessages(s, func(line json.RawMessage) bool {
		return a.output.Encode(map[string]json.RawMessage{"aux": line}) == nil
	})
	cancel()
	<-finished
}
