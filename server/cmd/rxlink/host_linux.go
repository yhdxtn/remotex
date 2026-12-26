package main

import (
	"context"
	"errors"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"syscall"
	"time"
)

func serviceMode([]string) error {
	return errors.New("Linux hosts require an interactive X11 session")
}

// The platform sets trusted_host only on approvals using a saved trust ID.
// Linux accepts only a fresh, explicit approval for the current session.
func relaySecureHost(context.Context, config, io.Reader, io.Writer) (bool, error) {
	return true, errors.New("Linux desktop sharing requires one-time approval")
}

var localDisplay = regexp.MustCompile(`^:[0-9]+(\.0)?$`)
var localSession = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]{0,63}$`)

func activeX11(properties, display string, uid int) bool {
	if uid <= 0 || !localDisplay.MatchString(display) {
		return false
	}
	fields := make(map[string]string)
	for line := range strings.SplitSeq(properties, "\n") {
		key, value, ok := strings.Cut(line, "=")
		if ok {
			fields[key] = value
		}
	}
	return fields["Active"] == "yes" && fields["Remote"] == "no" &&
		fields["Type"] == "x11" && fields["LockedHint"] == "no" &&
		fields["User"] == strconv.Itoa(uid) && localDisplay.MatchString(fields["Display"]) &&
		strings.TrimSuffix(fields["Display"], ".0") == strings.TrimSuffix(display, ".0")
}

// Fail closed if the session disappears, changes seat, or cannot report lock
// state. The monitor runs only on the host and only while sharing.
func desktopState() byte {
	id := os.Getenv("XDG_SESSION_ID")
	if !localSession.MatchString(id) || os.Getenv("XDG_SESSION_TYPE") != "x11" || os.Getenv("WAYLAND_DISPLAY") != "" {
		return desktopLocked
	}
	ctx, cancel := context.WithTimeout(context.Background(), 600*time.Millisecond)
	defer cancel()
	out, err := exec.CommandContext(ctx, "/usr/bin/loginctl", "show-session", id,
		"-p", "User", "-p", "Active", "-p", "Type", "-p", "Remote", "-p", "LockedHint", "-p", "Display").Output()
	if err != nil || !activeX11(string(out), os.Getenv("DISPLAY"), os.Geteuid()) {
		return desktopLocked
	}
	return desktopUnlocked
}

func hostPaths(secureHost bool) (string, string, string, error) {
	if secureHost || desktopState() != desktopUnlocked {
		return "", "", "", errors.New("Linux sharing requires an unlocked local X11 session verified by logind")
	}
	self, err := os.Executable()
	if err != nil {
		return "", "", "", err
	}
	for _, name := range []string{filepath.Join(filepath.Dir(self), "sunshine", "sunshine"), "/usr/bin/sunshine"} {
		if info, err := os.Stat(name); err == nil && info.Mode().IsRegular() && info.Mode().Perm()&0111 != 0 {
			return os.Getenv("XDG_RUNTIME_DIR"), name, "capture = x11\n", nil
		}
	}
	return "", "", "", errors.New("install Sunshine with X11 capture support")
}

func startSunshine(cmd *exec.Cmd, dir string) (func(), error) {
	// Keep Sunshine state private to this session, including its default
	// configuration directory. Don't import an existing user profile.
	cmd.Env = append(cmd.Environ(), "CONFIGURATION_DIRECTORY="+dir, "SUNSHINE_MIGRATE_CONFIG=0")
	cmd.SysProcAttr = &syscall.SysProcAttr{Pdeathsig: syscall.SIGKILL}
	if err := cmd.Start(); err != nil {
		return nil, err
	}
	return func() { _ = cmd.Process.Kill() }, nil
}
