//go:build rx_dropudp

package main

import (
	"fmt"
	"github.com/pion/ice/v4"
	pion "github.com/pion/transport/v5"
	"github.com/pion/transport/v5/stdnet"
	"net"
	"os"
	"sync/atomic"
)

// Test-only fault injection. Leave real interfaces, candidates and ICE
// selection intact. Discard outbound direct UDP like a restrictive firewall.
type restrictedNet struct{ pion.Net }
type restrictedConn struct{ pion.UDPConn }

var lost atomic.Uint64

func (n restrictedNet) ListenUDP(network string, addr *net.UDPAddr) (pion.UDPConn, error) {
	c, err := n.Net.ListenUDP(network, addr)
	if err != nil {
		return nil, err
	}
	return restrictedConn{c}, nil
}
func (c restrictedConn) WriteTo(data []byte, dest net.Addr) (int, error) {
	lost.Add(1)
	return len(data), nil
}
func (c restrictedConn) WriteToUDP(data []byte, dest *net.UDPAddr) (int, error) {
	return c.WriteTo(data, dest)
}
func init() {
	n, err := stdnet.NewNet()
	if err != nil {
		panic(err)
	}
	extraOptions = append(extraOptions, ice.WithNet(restrictedNet{n}))
	onNominated = func(local, remote string) {
		f, err := os.Create("ice-fault.log")
		if err != nil {
			panic(err)
		}
		defer f.Close()
		fmt.Fprintf(f, "dropped UDP sends=%d, nominated %s/%s\n", lost.Load(), local, remote)
	}
}
