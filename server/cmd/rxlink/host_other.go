//go:build !windows

package main

import (
	"context"
	"errors"
)

func startHost(context.Context, string) (func(), error) {
	return nil, errors.New("Sunshine management requires Windows")
}
