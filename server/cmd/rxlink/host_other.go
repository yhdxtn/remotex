//go:build !windows

package main

import (
	"context"
	"errors"
)

func prepareHost(context.Context) (func(context.Context, string) error, func(), error) {
	return nil, nil, errors.New("Sunshine management requires Windows")
}

func desktopState() byte { return 0 }
