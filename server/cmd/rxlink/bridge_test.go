package main

import (
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"io"
	"net"
	"testing"
	"time"
)

func TestTCPSelectorWithInitialData(t *testing.T) {
	viewer, host := probePair(t, 0)
	listener, err := net.Listen("tcp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	defer listener.Close()
	ctx, cancel := context.WithTimeout(t.Context(), 4*time.Second)
	defer cancel()
	go sendTCP(ctx, viewer, listener, 2)
	client, err := net.DialTimeout("tcp4", listener.Addr().String(), time.Second)
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()
	deadline, _ := ctx.Deadline()
	_ = client.SetDeadline(deadline)
	body := bytes.Repeat([]byte("RTSP request"), 1024)
	if _, err = client.Write(body); err != nil {
		t.Fatal(err)
	}
	if err = client.(*net.TCPConn).CloseWrite(); err != nil {
		t.Fatal(err)
	}
	s, err := host.AcceptStream(ctx)
	if err != nil {
		t.Fatal(err)
	}
	_ = s.SetDeadline(deadline)
	got, err := io.ReadAll(s)
	if err != nil || !bytes.Equal(got, append([]byte{2}, body...)) {
		t.Fatalf("selector or first TCP bytes lost: %v", err)
	}
	if _, err = s.Write([]byte("ok")); err != nil {
		t.Fatal(err)
	}
	if err = s.Close(); err != nil {
		t.Fatal(err)
	}
	if response, err := io.ReadAll(client); err != nil || string(response) != "ok" {
		t.Fatalf("TCP response lost: %v", err)
	}
}

func TestReadyDisplay(t *testing.T) {
	viewer, host := probePair(t, 0)
	ctx, cancel := context.WithTimeout(t.Context(), 3*time.Second)
	defer cancel()
	var c config
	if err := json.Unmarshal([]byte(`{"host_width":3440,"host_height":1440,"host_hz":165}`), &c); err != nil {
		t.Fatal(err)
	}
	// Windows service workers receive the same config through a JSON pipe.
	data, err := json.Marshal(c)
	if err != nil {
		t.Fatal(err)
	}
	var worker config
	if err := json.Unmarshal(data, &worker); err != nil {
		t.Fatal(err)
	}
	var legacy offer
	if err := json.Unmarshal([]byte(`{"aux":true,"probe":true}`), &legacy); err != nil || legacy.Display {
		t.Fatal("legacy offer changed")
	}
	for _, sender := range []*hostDisplay{nil, &worker.hostDisplay, {Width: 2560}} {
		out, err := host.OpenUniStreamSync(ctx)
		if err != nil {
			t.Fatal(err)
		}
		if err = writeReady(out, sender); err != nil {
			t.Fatal(err)
		}
		if _, err = out.Write([]byte{desktopUnlocked}); err != nil {
			t.Fatal(err)
		}
		if err = out.Close(); err != nil {
			t.Fatal(err)
		}
		in, err := viewer.AcceptUniStream(ctx)
		if err != nil {
			t.Fatal(err)
		}
		var received *hostDisplay
		if sender != nil {
			received = new(hostDisplay)
		}
		if err := readReady(ctx, in, received); err != nil {
			t.Fatal(err)
		}
		rest, err := io.ReadAll(in)
		if err != nil || !bytes.Equal(rest, []byte{desktopUnlocked}) {
			t.Fatalf("desktop state lost after ready: %v %v", rest, err)
		}
		if received == nil {
			continue
		}
		message := map[string]any{}
		received.addTo(message)
		if sender == &worker.hostDisplay {
			if message["host_width"] != uint32(3440) || message["host_height"] != uint32(1440) || message["host_hz"] != uint32(165) {
				t.Fatalf("unexpected dimensions: %v", message)
			}
		} else if len(message) != 1 || message["host_width"] != uint32(2560) {
			t.Fatalf("zero fields must be omitted: %v", message)
		}
	}
}

func TestReadyCancellation(t *testing.T) {
	viewer, host := probePair(t, 0)
	out, err := host.OpenUniStreamSync(t.Context())
	if err != nil {
		t.Fatal(err)
	}
	defer out.Close()
	if _, err = out.Write([]byte{hostReadyAck}); err != nil {
		t.Fatal(err)
	}
	in, err := viewer.AcceptUniStream(t.Context())
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(t.Context(), 100*time.Millisecond)
	defer cancel()
	started := time.Now()
	if err := readReady(ctx, in, &hostDisplay{}); err == nil || time.Since(started) > time.Second {
		t.Fatalf("incomplete display should abort on cancellation: %v", err)
	}
}

func TestFragmentsRoundTrip(t *testing.T) {
	const seq = 0x12345678
	var pending fragmentSet
	scratch := make([]byte, 0, maxFragments*payloadSize)
	for _, size := range []int{0, 1, 976, 1100, 1101, 2200, 2201, 8192} {
		payload := make([]byte, size)
		for i := range payload {
			payload[i] = byte(i)
		}
		buffer := append(make([]byte, frameHeaderSize), payload...)
		var frames [][]byte
		err := sendFragments(buffer, 2, seq, func(frame []byte) error {
			frames = append(frames, bytes.Clone(frame))
			return nil
		})
		clear(buffer)
		if err != nil || len(frames) != (size+1099)/1100 {
			t.Fatalf("packet size %d: got %d frames, error %v", size, len(frames), err)
		}
		var got []byte
		for i := len(frames) - 1; i >= 0; i-- {
			frame := frames[i]
			if len(frame) != 7+min(1100, size-1100*i) || frame[0] != 2 || binary.BigEndian.Uint32(frame[1:5]) != seq || int(frame[5]) != i || int(frame[6]) != len(frames) {
				t.Fatalf("packet size %d: invalid wire frame %d", size, i)
			}
			got = pending.add(seq, frame[5], frame[6], frame[7:], scratch)
			if i > 0 && got != nil {
				t.Fatal("incomplete datagram forwarded")
			}
		}
		if !bytes.Equal(got, payload) {
			t.Fatalf("packet size %d: reassembled payload differs", size)
		}
	}
}

func TestFragmentSendFailure(t *testing.T) {
	failure := errors.New("send failed")
	calls := 0
	err := sendFragments(make([]byte, 8192+frameHeaderSize), 0, 1, func([]byte) error {
		calls++
		return failure
	})
	if err != failure || calls != 1 {
		t.Fatalf("got %d sends, error %v", calls, err)
	}
}

func TestFragmentBufferReuse(t *testing.T) {
	buffer := make([]byte, frameHeaderSize+8192)
	scratch := make([]byte, 0, maxFragments*payloadSize)
	var pending fragmentSet
	var received [maxFragments][payloadSize]byte
	var size int
	allocs := testing.AllocsPerRun(1000, func() {
		_ = sendFragments(buffer, 0, 1, func(frame []byte) error {
			part := received[frame[5]][:]
			n := copy(part, frame[frameHeaderSize:])
			size = len(pending.add(1, frame[5], frame[6], part[:n], scratch))
			return nil
		})
	})
	if size != 8192 || allocs != 0 {
		t.Fatalf("framing and reassembly: %d bytes, %v allocations", size, allocs)
	}
}
