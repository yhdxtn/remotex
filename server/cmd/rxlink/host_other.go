//go:build !windows && !linux

package main

import (
	"context"
	"errors"
	"io"
)

func prepareHost(context.Context, bool) (func(context.Context, string) error, func(), error) {
	return nil, nil, errors.New("Sunshine management requires Windows or Linux X11")
}

func desktopState() byte { return 0 }

func relaySecureHost(context.Context, config, io.Reader, io.Writer) (bool, error) { return false, nil }

func serviceMode([]string) error { return errors.New("secure desktop service requires Windows") }
