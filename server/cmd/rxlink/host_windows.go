package main

import (
	"os"
	"os/exec"
	"path/filepath"
	"syscall"
	"unsafe"

	"golang.org/x/sys/windows"
)

func hostJob() (windows.Handle, error) {
	job, err := windows.CreateJobObject(nil, nil)
	if err != nil {
		return 0, err
	}
	limit := windows.JOBOBJECT_EXTENDED_LIMIT_INFORMATION{}
	limit.BasicLimitInformation.LimitFlags = windows.JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
	if _, err = windows.SetInformationJobObject(job, windows.JobObjectExtendedLimitInformation, uintptr(unsafe.Pointer(&limit)), uint32(unsafe.Sizeof(limit))); err != nil {
		windows.CloseHandle(job)
		return 0, err
	}
	return job, nil
}

func hostPaths(secureHost bool) (string, string, string, error) {
	self, err := os.Executable()
	if err != nil {
		return "", "", "", err
	}
	base := ""
	if secureHost {
		base = filepath.Join(filepath.Dir(self), "runtime")
	}
	// RemoteX sends only mouse and keyboard input. Avoid probing the unused
	// virtual pen/touch backend during the RTSP DESCRIBE exchange.
	const options = `nvenc_opengl_vulkan_on_dxgi = disabled
install_steam_audio_drivers = disabled
gamepad_driver = none
native_pen_touch = disabled
nvenc_preset = 3
nvenc_spatial_aq = enabled
minimum_fps_target = 8
`
	return base, filepath.Join(filepath.Dir(self), "sunshine", "sunshine.exe"), options, nil
}

func startSunshine(cmd *exec.Cmd, _ string) (func(), error) {
	// Closing the job also ends the host if the bridge exits unexpectedly.
	job, err := hostJob()
	if err != nil {
		return nil, err
	}
	cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	if err = cmd.Start(); err != nil {
		windows.CloseHandle(job)
		return nil, err
	}
	handle, err := windows.OpenProcess(windows.PROCESS_SET_QUOTA|windows.PROCESS_TERMINATE, false, uint32(cmd.Process.Pid))
	if err == nil {
		err = windows.AssignProcessToJobObject(job, handle)
		windows.CloseHandle(handle)
	}
	stop := func() {
		_ = cmd.Process.Kill()
		windows.CloseHandle(job)
	}
	if err != nil {
		stop()
		_ = cmd.Wait()
		return nil, err
	}
	return stop, nil
}
