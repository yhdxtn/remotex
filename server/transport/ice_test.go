package transport

import (
	"bytes"
	"context"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"io"
	"net"
	"os"
	"testing"
	"time"

	"github.com/pion/ice/v4"
	"github.com/pion/stun/v4"
	"github.com/pion/turn/v5"
)

func turnURI(t *testing.T) *stun.URI {
	t.Helper()
	var uri *stun.URI
	var err error
	if external := os.Getenv("REMOTEX_TEST_TURN_URI"); external != "" {
		uri, err = stun.ParseURI(external)
		if err != nil {
			t.Fatal(err)
		}
		uri.Username, uri.Password = os.Getenv("REMOTEX_TEST_TURN_USER"), os.Getenv("REMOTEX_TEST_TURN_PASSWORD")
		return uri
	}
	control, err := net.ListenPacket("udp4", "127.0.0.1:0")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = control.Close() })
	secret := rand.Text()
	server, err := turn.NewServer(turn.ServerConfig{
		Realm:       "remotex.test",
		AuthHandler: turn.NewLongTermAuthHandler(secret, nil),
		PacketConnConfigs: []turn.PacketConnConfig{{
			PacketConn:            control,
			RelayAddressGenerator: &turn.RelayAddressGeneratorStatic{RelayAddress: net.IPv4(127, 0, 0, 1), Address: "127.0.0.1"},
		}},
	})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { _ = server.Close() })
	uri, err = stun.ParseURI("turn:" + control.LocalAddr().String() + "?transport=udp")
	if err != nil {
		t.Fatal(err)
	}
	uri.Username, uri.Password, err = turn.GenerateLongTermCredentials(secret, time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	return uri
}

func TestICEDataPaths(t *testing.T) {
	server := turnURI(t)
	localTURN := os.Getenv("REMOTEX_TEST_TURN_URI") == ""
	cases := []struct {
		name  string
		types []ice.CandidateType
		relay bool
	}{
		{"direct_preferred", []ice.CandidateType{ice.CandidateTypeHost, ice.CandidateTypeRelay}, false},
		{"relay_required", []ice.CandidateType{ice.CandidateTypeRelay}, true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
			defer cancel()
			options := []ice.AgentOption{ice.WithCandidateTypes(tc.types), ice.WithNetworkTypes([]ice.NetworkType{ice.NetworkTypeUDP4})}
			if localTURN {
				options = append(options, ice.WithIncludeLoopback())
			}
			left, leftDesc, err := Gather(ctx, []*stun.URI{server}, options...)
			if err != nil {
				t.Fatal(err)
			}
			defer left.Close()
			right, rightDesc, err := Gather(ctx, []*stun.URI{server}, options...)
			if err != nil {
				t.Fatal(err)
			}
			defer right.Close()
			type outcome struct {
				conn net.Conn
				err  error
			}
			done := make(chan outcome, 1)
			go func() { conn, err := right.Connect(ctx, leftDesc, false); done <- outcome{conn, err} }()
			a, err := left.Connect(ctx, rightDesc, true)
			if err != nil {
				t.Fatal(err)
			}
			b := <-done
			if b.err != nil {
				t.Fatal(b.err)
			}
			for _, pair := range [][2]net.Conn{{a, b.conn}, {b.conn, a}} {
				payload := make([]byte, 950)
				if _, err := rand.Read(payload); err != nil {
					t.Fatal(err)
				}
				if _, err := pair[0].Write(payload); err != nil {
					t.Fatal(err)
				}
				if err := pair[1].SetReadDeadline(time.Now().Add(3 * time.Second)); err != nil {
					t.Fatal(err)
				}
				receive := make([]byte, 1200)
				n, err := pair[1].Read(receive)
				if err != nil || !bytes.Equal(receive[:n], payload) {
					t.Fatalf("packet did not arrive intact: %d %v", n, err)
				}
			}
			for _, endpoint := range []*Endpoint{left, right} {
				selected, err := endpoint.SelectedPath()
				if err != nil || selected.Relayed != tc.relay {
					t.Fatalf("unexpected path %+v %v", selected, err)
				}
				t.Logf("nominated candidate types: %s -> %s", selected.Local, selected.Remote)
			}
			checkSecureChannel(ctx, t, a, b.conn)
		})
	}
}
func checkSecureChannel(ctx context.Context, t *testing.T, a, b net.Conn) {
	t.Helper()
	first, err := NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	second, err := NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	type result struct {
		channel *SecureChannel
		err     error
	}
	ready := make(chan result, 1)
	go func() {
		channel, err := OpenSecure(ctx, b, second, first.Fingerprint(), false)
		ready <- result{channel, err}
	}()
	left, err := OpenSecure(ctx, a, first, second.Fingerprint(), true)
	if err != nil {
		t.Fatal(err)
	}
	defer left.Close()
	other := <-ready
	if other.err != nil {
		t.Fatal(other.err)
	}
	right := other.channel
	defer right.Close()
	stream, err := left.Conn.OpenStreamSync(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if _, err = stream.Write([]byte("RTSP stream framing check")); err != nil {
		t.Fatal(err)
	}
	if err = stream.Close(); err != nil {
		t.Fatal(err)
	}
	remote, err := right.Conn.AcceptStream(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if received, err := io.ReadAll(remote); err != nil || string(received) != "RTSP stream framing check" {
		t.Fatalf("reliable stream mismatch: %q %v", received, err)
	}
	packet := make([]byte, 1107)
	if _, err = rand.Read(packet); err != nil {
		t.Fatal(err)
	}
	expected := bytes.Clone(packet)
	if err = right.Conn.SendDatagram(packet); err != nil {
		t.Fatal(err)
	}
	// rxlink reuses the entire buffer immediately after SendDatagram returns.
	clear(packet)
	if received, err := left.Conn.ReceiveDatagram(ctx); err != nil || !bytes.Equal(received, expected) {
		t.Fatalf("unexpected media datagram: %d %v", len(received), err)
	}
}

func TestUnexpectedCertificateRejected(t *testing.T) {
	first, err := NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	second, err := NewIdentity()
	if err != nil {
		t.Fatal(err)
	}
	peer, err := x509.ParseCertificate(second.certificate.Certificate[0])
	if err != nil {
		t.Fatal(err)
	}
	state := tls.ConnectionState{PeerCertificates: []*x509.Certificate{peer}}
	if err = first.config(second.Fingerprint(), true).VerifyConnection(state); err != nil {
		t.Fatal(err)
	}
	if err = first.config(first.Fingerprint(), false).VerifyConnection(state); err == nil {
		t.Fatal("unapproved peer pin accepted")
	}
}

func TestICEPeerMatch(t *testing.T) {
	peer := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 3456}
	mapped := &net.UDPAddr{IP: peer.IP.To4(), Port: peer.Port}
	if !sameEndpoint(peer, mapped) {
		t.Fatal("equivalent UDP endpoints did not match")
	}
	if allocs := testing.AllocsPerRun(1000, func() { sameEndpoint(peer, mapped) }); allocs != 0 {
		t.Fatalf("UDP endpoint comparison allocated %v times", allocs)
	}
	packets := &icePackets{peer: peer}
	for _, dst := range []net.Addr{
		nil, (*net.UDPAddr)(nil),
		&net.UDPAddr{IP: net.IPv4(127, 0, 0, 2), Port: peer.Port},
		&net.UDPAddr{IP: peer.IP, Port: peer.Port + 1},
		&net.UDPAddr{IP: peer.IP, Port: peer.Port, Zone: "unexpected"},
	} {
		if _, err := packets.WriteTo([]byte{1}, dst); err == nil {
			t.Fatalf("accepted invalid peer %v", dst)
		}
	}
}
