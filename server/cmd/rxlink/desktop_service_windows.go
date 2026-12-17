package main

import (
	"bufio"
	"context"
	"crypto/rand"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"time"
	"unsafe"

	"github.com/Microsoft/go-winio"
	"golang.org/x/sys/windows"
	"golang.org/x/sys/windows/svc"
)

const (
	desktopService = "RemoteXSecureDesktop"
	controlPipe    = `\\.\pipe\RemoteX.SecureDesktop`
	workerPrefix   = `\\.\pipe\RemoteX.SecureDesktop.Worker.`
	// Byte I/O and attributes, excluding FILE_CREATE_PIPE_INSTANCE.
	clientPipeAccess = 0x00100183
)

var workerName = regexp.MustCompile(`^[A-Z2-7]{26}$`)

type desktopServiceHandler struct {
	owner  *windows.SID
	origin string
}

func serviceMode(args []string) error {
	switch {
	case len(args) == 3 && args[0] == "--desktop-service":
		owner, err := windows.StringToSid(args[1])
		if err != nil {
			return err
		}
		origin, err := url.Parse(args[2])
		if err != nil || origin.Scheme != "https" || origin.Host == "" || origin.User != nil || origin.Path != "" || origin.RawQuery != "" || origin.Fragment != "" {
			return errors.New("invalid secure desktop platform")
		}
		return svc.Run(desktopService, desktopServiceHandler{owner, origin.String()})
	case len(args) == 2 && args[0] == "--desktop-worker" && workerName.MatchString(args[1]):
		return serveDesktopWorker(workerPrefix + args[1])
	default:
		return errors.New("invalid service command")
	}
}

func (h desktopServiceHandler) Execute(_ []string, changes <-chan svc.ChangeRequest, status chan<- svc.Status) (bool, uint32) {
	status <- svc.Status{State: svc.StartPending}
	listener, err := winio.ListenPipe(controlPipe, &winio.PipeConfig{
		SecurityDescriptor: "D:P(A;;GA;;;SY)(A;;0x100183;;;" + h.owner.String() + ")",
	})
	if err != nil {
		return false, uint32(windows.ERROR_ACCESS_DENIED)
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	defer listener.Close()
	done := make(chan struct{})
	go func() {
		defer close(done)
		for ctx.Err() == nil {
			client, err := listener.Accept()
			if err != nil {
				return
			}
			h.handle(ctx, client)
		}
	}()
	running := svc.Status{State: svc.Running, Accepts: svc.AcceptStop | svc.AcceptShutdown}
	status <- running
	for {
		select {
		case <-done:
			return false, uint32(windows.ERROR_SERVICE_NOT_ACTIVE)
		case change := <-changes:
			switch change.Cmd {
			case svc.Interrogate:
				status <- running
			case svc.Stop, svc.Shutdown:
				status <- svc.Status{State: svc.StopPending}
				cancel()
				_ = listener.Close()
				<-done
				return false, 0
			}
		}
	}
}

func pipeHandle(conn net.Conn) windows.Handle {
	return windows.Handle(conn.(interface{ Fd() uintptr }).Fd())
}

// Authenticate the local service endpoint before sending a device credential.
func checkServicePipe(conn net.Conn) error {
	var peer uint32
	if err := windows.GetNamedPipeServerProcessId(pipeHandle(conn), &peer); err != nil {
		return err
	}
	manager, err := windows.OpenSCManager(nil, nil, windows.SC_MANAGER_CONNECT)
	if err != nil {
		return err
	}
	defer windows.CloseServiceHandle(manager)
	service, err := windows.OpenService(manager, windows.StringToUTF16Ptr(desktopService), windows.SERVICE_QUERY_STATUS)
	if err != nil {
		return err
	}
	defer windows.CloseServiceHandle(service)
	var state windows.SERVICE_STATUS_PROCESS
	var needed uint32
	err = windows.QueryServiceStatusEx(service, windows.SC_STATUS_PROCESS_INFO, (*byte)(unsafe.Pointer(&state)), uint32(unsafe.Sizeof(state)), &needed)
	if err != nil {
		return err
	}
	if state.CurrentState != windows.SERVICE_RUNNING || peer == 0 || peer != state.ProcessId {
		return errors.New("secure desktop service identity could not be verified")
	}
	return nil
}

func relaySecureHost(ctx context.Context, c config, input io.Reader, sink io.Writer) (bool, error) {
	dial, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	pipe, err := winio.DialPipeAccess(dial, controlPipe, clientPipeAccess)
	if errors.Is(err, windows.ERROR_FILE_NOT_FOUND) {
		return false, nil
	}
	if err != nil {
		return true, fmt.Errorf("secure desktop service: %w", err)
	}
	defer pipe.Close()
	stop := context.AfterFunc(ctx, func() { _ = pipe.Close() })
	defer stop()
	if err = checkServicePipe(pipe); err != nil {
		return true, err
	}
	_ = pipe.SetWriteDeadline(time.Now().Add(5 * time.Second))
	if err = json.NewEncoder(pipe).Encode(c); err != nil {
		return true, err
	}
	_ = pipe.SetWriteDeadline(time.Time{})
	go func() { _, _ = io.Copy(pipe, input); _ = pipe.Close() }()
	_, err = io.Copy(sink, pipe)
	return true, err
}

func (h desktopServiceHandler) handle(ctx context.Context, client net.Conn) {
	defer client.Close()
	stop := context.AfterFunc(ctx, func() { _ = client.Close() })
	defer stop()
	if err := h.runClient(ctx, client); err != nil && ctx.Err() == nil {
		_ = client.SetWriteDeadline(time.Now().Add(time.Second))
		_ = json.NewEncoder(client).Encode(map[string]string{"error": err.Error()})
	}
}

func (h desktopServiceHandler) runClient(ctx context.Context, client net.Conn) error {
	var pid, session uint32
	console := windows.WTSGetActiveConsoleSessionId()
	if console == 0 || console == 0xffffffff || windows.GetNamedPipeClientProcessId(pipeHandle(client), &pid) != nil ||
		windows.ProcessIdToSessionId(pid, &session) != nil || session != console {
		return errors.New("secure desktop requires the active console session")
	}
	var consoleUser windows.Token
	if err := windows.WTSQueryUserToken(console, &consoleUser); err != nil {
		return errors.New("cannot identify the current Windows console user")
	}
	defer consoleUser.Close()
	user, err := consoleUser.GetTokenUser()
	if err != nil || !h.owner.Equals(user.User.Sid) {
		return errors.New("secure desktop is unavailable for this Windows account")
	}
	_ = client.SetReadDeadline(time.Now().Add(5 * time.Second))
	input := bufio.NewReader(client)
	line, err := input.ReadSlice('\n')
	var c config
	if err != nil || json.Unmarshal(line, &c) != nil || c.Viewer || c.Origin != h.origin || !sessionID.MatchString(c.Session) || c.Credential == "" {
		return errors.New("invalid secure desktop request")
	}
	_ = client.SetReadDeadline(time.Time{})
	name := rand.Text()
	listener, err := winio.ListenPipe(workerPrefix+name, &winio.PipeConfig{SecurityDescriptor: "D:P(A;;GA;;;SY)"})
	if err != nil {
		return err
	}
	defer listener.Close()
	start, stop := context.WithTimeout(ctx, 6*time.Second)
	defer stop()
	stopListen := context.AfterFunc(start, func() { _ = listener.Close() })
	defer stopListen()
	proc, cleanup, err := startDesktopWorker(console, name)
	if err != nil {
		return err
	}
	defer cleanup()
	worker, err := listener.Accept()
	if err != nil {
		return errors.New("secure desktop worker did not start")
	}
	defer worker.Close()
	stopListen()
	if err = windows.GetNamedPipeClientProcessId(pipeHandle(worker), &pid); err != nil || pid != proc {
		return errors.New("secure desktop worker identity could not be verified")
	}
	stopWorker := context.AfterFunc(ctx, func() { _ = worker.Close(); _ = client.Close() })
	defer stopWorker()
	_ = worker.SetWriteDeadline(time.Now().Add(3 * time.Second))
	if err = json.NewEncoder(worker).Encode(c); err != nil {
		return err
	}
	_ = worker.SetWriteDeadline(time.Time{})
	go func() { _, _ = io.Copy(worker, input); _ = worker.Close() }()
	_, err = io.Copy(client, worker)
	return err
}

func startDesktopWorker(session uint32, name string) (uint32, func(), error) {
	self, err := os.Executable()
	if err != nil {
		return 0, nil, err
	}
	var source, token windows.Token
	if err = windows.OpenProcessToken(windows.CurrentProcess(), windows.TOKEN_DUPLICATE|windows.TOKEN_QUERY, &source); err != nil {
		return 0, nil, err
	}
	defer source.Close()
	if err = windows.DuplicateTokenEx(source, windows.MAXIMUM_ALLOWED, nil, windows.SecurityImpersonation, windows.TokenPrimary, &token); err != nil {
		return 0, nil, err
	}
	defer token.Close()
	if err = windows.SetTokenInformation(token, windows.TokenSessionId, (*byte)(unsafe.Pointer(&session)), 4); err != nil {
		return 0, nil, err
	}
	job, err := hostJob()
	if err != nil {
		return 0, nil, err
	}
	application := windows.StringToUTF16Ptr(self)
	command := windows.StringToUTF16Ptr(windows.ComposeCommandLine([]string{self, "--desktop-worker", name}))
	directory := windows.StringToUTF16Ptr(filepath.Dir(self))
	info := windows.StartupInfo{Cb: uint32(unsafe.Sizeof(windows.StartupInfo{})), Desktop: windows.StringToUTF16Ptr(`winsta0\default`)}
	var process windows.ProcessInformation
	err = windows.CreateProcessAsUser(token, application, command, nil, nil, false,
		windows.CREATE_NO_WINDOW|windows.CREATE_SUSPENDED, nil, directory, &info, &process)
	if err != nil {
		windows.CloseHandle(job)
		return 0, nil, err
	}
	defer windows.CloseHandle(process.Thread)
	cleanup := func() {
		if result, _ := windows.WaitForSingleObject(process.Process, 2000); result != windows.WAIT_OBJECT_0 {
			_ = windows.TerminateProcess(process.Process, 0)
		}
		_ = windows.CloseHandle(job)
		_ = windows.CloseHandle(process.Process)
	}
	if err = windows.AssignProcessToJobObject(job, process.Process); err == nil {
		_, err = windows.ResumeThread(process.Thread)
	}
	if err != nil {
		cleanup()
		return 0, nil, err
	}
	return process.ProcessId, cleanup, nil
}

func serveDesktopWorker(path string) error {
	user, err := windows.GetCurrentProcessToken().GetTokenUser()
	if err != nil || !user.User.Sid.IsWellKnown(windows.WinLocalSystemSid) {
		return errors.New("secure desktop worker requires LocalSystem")
	}
	connect, stop := context.WithTimeout(context.Background(), 5*time.Second)
	defer stop()
	pipe, err := winio.DialPipeContext(connect, path)
	if err != nil {
		return err
	}
	defer pipe.Close()
	if err = checkServicePipe(pipe); err != nil {
		return err
	}
	_ = pipe.SetReadDeadline(time.Now().Add(5 * time.Second))
	input := bufio.NewReader(pipe)
	line, err := input.ReadSlice('\n')
	var c config
	if err != nil || json.Unmarshal(line, &c) != nil || c.Viewer {
		return errors.New("invalid service startup data")
	}
	_ = pipe.SetReadDeadline(time.Time{})
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	if err = run(ctx, c, input, pipe, true); err != nil && ctx.Err() == nil {
		_ = pipe.SetWriteDeadline(time.Now().Add(time.Second))
		_ = json.NewEncoder(pipe).Encode(map[string]string{"error": err.Error()})
	}
	return nil
}
