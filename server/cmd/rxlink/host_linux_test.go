package main

import (
	"strings"
	"testing"
)

func TestLinuxX11RequiresActiveUnlockedSession(t *testing.T) {
	const properties = "User=1000\nActive=yes\nRemote=no\nType=x11\nLockedHint=no\nDisplay=:0\n"
	if !activeX11(properties, ":0.0", 1000) {
		t.Fatal("desktop and login session did not match")
	}
	for _, change := range [][2]string{
		{"Active=yes", "Active=no"},
		{"Remote=no", "Remote=yes"},
		{"Type=x11", "Type=wayland"},
		{"LockedHint=no", "LockedHint=yes"},
		{"LockedHint=no", ""},
		{"User=1000", "User=1001"},
		{"Display=:0", "Display=:1"},
	} {
		if activeX11(strings.Replace(properties, change[0], change[1], 1), ":0", 1000) {
			t.Errorf("unexpected permission after %s changed", change[0])
		}
	}
	for _, display := range []string{"", "localhost:10.0", "host:0", ":0.1"} {
		if activeX11(properties, display, 1000) {
			t.Errorf("unexpected permission for %q", display)
		}
	}
	if handled, err := relaySecureHost(t.Context(), config{}, nil, nil); !handled || err == nil {
		t.Fatal("trusted host approval must not enable unattended Linux sharing")
	}
}
