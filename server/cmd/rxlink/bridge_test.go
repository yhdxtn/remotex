package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"testing"
)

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
