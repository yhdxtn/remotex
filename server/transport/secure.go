package transport

import (
	"context"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"math/big"
	"net"
	"time"

	"github.com/quic-go/quic-go"
)

type Identity struct {
	certificate tls.Certificate
	fingerprint [sha256.Size]byte
}

// NewIdentity creates a certificate used for one approved session.
func NewIdentity() (Identity, error) {
	public, private, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return Identity{}, err
	}
	serial, err := rand.Int(rand.Reader, new(big.Int).Lsh(big.NewInt(1), 128))
	if err != nil {
		return Identity{}, err
	}
	now := time.Now()
	template := &x509.Certificate{
		SerialNumber: serial,
		NotBefore:    now.Add(-time.Minute),
		NotAfter:     now.Add(30 * time.Minute),
		KeyUsage:     x509.KeyUsageDigitalSignature,
		ExtKeyUsage:  []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth, x509.ExtKeyUsageClientAuth},
	}
	raw, err := x509.CreateCertificate(rand.Reader, template, template, public, private)
	if err != nil {
		return Identity{}, err
	}
	return Identity{certificate: tls.Certificate{Certificate: [][]byte{raw}, PrivateKey: private}, fingerprint: sha256.Sum256(raw)}, nil
}

func (i Identity) Fingerprint() [sha256.Size]byte { return i.fingerprint }

func (i Identity) config(expected [sha256.Size]byte, dial bool) *tls.Config {
	cfg := &tls.Config{
		MinVersion:             tls.VersionTLS13,
		NextProtos:             []string{"remotex-transport-1"},
		Certificates:           []tls.Certificate{i.certificate},
		SessionTicketsDisabled: true,
		VerifyConnection: func(state tls.ConnectionState) error {
			if len(state.PeerCertificates) != 1 {
				return errors.New("exactly one peer certificate is required")
			}
			peer := state.PeerCertificates[0]
			got := sha256.Sum256(peer.Raw)
			if subtle.ConstantTimeCompare(expected[:], got[:]) != 1 {
				return errors.New("unexpected peer certificate")
			}
			now := time.Now()
			if now.Before(peer.NotBefore) || now.After(peer.NotAfter) {
				return errors.New("peer certificate expired or not yet valid")
			}
			return nil
		},
	}
	if dial {
		// Peer certificates are ephemeral. VerifyConnection enforces the exact pin
		// exchanged over authenticated signaling and TLS proves key possession.
		cfg.InsecureSkipVerify = true
	} else {
		cfg.ClientAuth = tls.RequireAnyClientCert
	}
	return cfg
}

// icePackets gives QUIC a stable packet address over the connected ICE agent.
type icePackets struct {
	net.Conn
	peer  net.Addr
	local net.Addr
}

func (p *icePackets) ReadFrom(data []byte) (int, net.Addr, error) {
	n, err := p.Conn.Read(data)
	return n, p.peer, err
}
func (p *icePackets) LocalAddr() net.Addr { return p.local }

func sameEndpoint(a, b net.Addr) bool {
	if a == nil || b == nil {
		return false
	}
	left, leftUDP := a.(*net.UDPAddr)
	right, rightUDP := b.(*net.UDPAddr)
	if leftUDP && rightUDP {
		return left != nil && right != nil && left.Port == right.Port && left.Zone == right.Zone && left.IP.Equal(right.IP)
	}
	return a.String() == b.String()
}

func (p *icePackets) WriteTo(data []byte, peer net.Addr) (int, error) {
	if !sameEndpoint(peer, p.peer) {
		return 0, errors.New("destination does not match ICE peer")
	}
	return p.Conn.Write(data)
}

type SecureChannel struct {
	Conn      *quic.Conn
	transport *quic.Transport
	listener  *quic.Listener
	packets   *icePackets
}

// OpenSecure wraps a nominated ICE packet socket. Supply the certificate
// fingerprint from the authenticated, authorized session description.
func OpenSecure(ctx context.Context, socket net.Conn, identity Identity, peer [sha256.Size]byte, dial bool) (*SecureChannel, error) {
	if len(identity.certificate.Certificate) != 1 || peer == ([sha256.Size]byte{}) {
		return nil, errors.New("local identity and peer certificate pin are required")
	}
	p := &icePackets{Conn: socket, peer: socket.RemoteAddr(), local: socket.LocalAddr()}
	if p.peer == nil || p.local == nil {
		return nil, errors.New("ICE peer has no nominated addresses")
	}
	t := &quic.Transport{Conn: p}
	c := &SecureChannel{transport: t, packets: p}
	config := &quic.Config{EnableDatagrams: true, KeepAlivePeriod: 4 * time.Second, MaxIdleTimeout: 60 * time.Second, InitialPacketSize: 1200, DisablePathMTUDiscovery: true}
	cfg := identity.config(peer, dial)
	var err error
	if dial {
		c.Conn, err = t.Dial(ctx, p.peer, cfg, config)
	} else {
		c.listener, err = t.Listen(cfg, config)
		if err == nil {
			c.Conn, err = c.listener.Accept(ctx)
		}
	}
	if err != nil {
		_ = c.Close()
		return nil, err
	}
	if !c.Conn.ConnectionState().SupportsDatagrams.Remote {
		_ = c.Close()
		return nil, errors.New("peer did not negotiate QUIC datagrams")
	}
	return c, nil
}

func (c *SecureChannel) Close() error {
	if c.Conn != nil {
		_ = c.Conn.CloseWithError(0, "")
	}
	if c.listener != nil {
		_ = c.listener.Close()
	}
	return errors.Join(c.transport.Close(), c.packets.Close())
}
