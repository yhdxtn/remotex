package main

import (
	"os"
	"unsafe"

	"golang.org/x/sys/windows"
)

var (
	wts      = windows.NewLazySystemDLL("wtsapi32.dll")
	wtsQuery = wts.NewProc("WTSQuerySessionInformationW")
	wtsFree  = wts.NewProc("WTSFreeMemory")
)

func desktopState() byte {
	var session uint32
	if windows.ProcessIdToSessionId(uint32(os.Getpid()), &session) != nil {
		return 0
	}
	var data *struct {
		level uint32
		_     uint32 // WTSINFOEXW aligns its data union to eight bytes.
		id    uint32
		state int32
		flags int32
	}
	var size uint32
	const wtsSessionInfoEx = 25
	ok, _, _ := wtsQuery.Call(0, uintptr(session), wtsSessionInfoEx, uintptr(unsafe.Pointer(&data)), uintptr(unsafe.Pointer(&size)))
	if ok == 0 || data == nil {
		return 0
	}
	defer wtsFree.Call(uintptr(unsafe.Pointer(data)))
	if size < uint32(unsafe.Sizeof(*data)) || data.level != 1 || data.id != session {
		return 0
	}
	switch data.flags {
	case 0:
		return desktopLocked
	case 1:
		return desktopUnlocked
	default:
		return 0
	}
}
