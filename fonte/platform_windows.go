package main

import (
	"fmt"
	"os/exec"
	"path/filepath"
	"runtime"
	"sync/atomic"
	"syscall"
	"unsafe"
)

var uiPID atomic.Uint32

func ptr(s string) *uint16 { p, _ := syscall.UTF16PtrFromString(s); return p }
func launch(s string) error {
	cmd := exec.Command(filepath.Join(dir, "Prisma.UI.exe"), s)
	cmd.Dir = dir
	e := cmd.Start()
	if e == nil {
		uiPID.Store(uint32(cmd.Process.Pid))
		defer uiPID.Store(0)
		// Pass the launcher's foreground permission to the process that owns the window.
		syscall.NewLazyDLL("user32.dll").NewProc("AllowSetForegroundWindow").Call(uintptr(cmd.Process.Pid))
		e = cmd.Wait()
	}
	if e != nil {
		return fmt.Errorf("Falha ao iniciar a janela do Prisma. Extraia o pacote completo e verifique o WebView2. %w", e)
	}
	return nil
}
func alert(s string) {
	syscall.NewLazyDLL("user32.dll").NewProc("MessageBoxW").Call(0, uintptr(unsafe.Pointer(ptr(s))), uintptr(unsafe.Pointer(ptr("Prisma"))), 16)
}
// Only use a visible, unowned window from this launcher's WinForms process.
func pickerOwner() uintptr {
	pid := uiPID.Load()
	if pid == 0 {
		return 0
	}
	user := syscall.NewLazyDLL("user32.dll")
	next := user.NewProc("FindWindowExW")
	process := user.NewProc("GetWindowThreadProcessId")
	visible := user.NewProc("IsWindowVisible")
	window := user.NewProc("GetWindow")
	var hwnd uintptr
	for {
		hwnd, _, _ = next.Call(0, hwnd, 0, 0)
		if hwnd == 0 {
			return 0
		}
		var id uint32
		process.Call(hwnd, uintptr(unsafe.Pointer(&id)))
		if id != pid {
			continue
		}
		shown, _, _ := visible.Call(hwnd)
		owner, _, _ := window.Call(hwnd, 4) // GW_OWNER
		if shown != 0 && owner == 0 {
			return hwnd
		}
	}
}

func pick() string {
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	// The file picker belongs to the launcher, separate from the WinForms UI.
	setDPI := syscall.NewLazyDLL("user32.dll").NewProc("SetThreadDpiAwarenessContext")
	if previous, _, _ := setDPI.Call(^uintptr(3)); previous != 0 { // PER_MONITOR_AWARE_V2 (-4)
		defer setDPI.Call(previous)
	}
	var buf [32768]uint16
	filter := syscall.StringToUTF16("Vídeos|*.mkv;*.mp4;*.mov;*.webm;*.m4v;*.avi;*.ts;*.m2ts;*.mpg;*.mpeg;*.ogv|")
	for i, c := range filter {
		if c == 124 {
			filter[i] = 0
		}
	}
	var d struct {
		Size                           uint32
		Owner, Instance                uintptr
		Filter, Custom                 *uint16
		Max, Index                     uint32
		File                           *uint16
		N                              uint32
		Title                          *uint16
		M                              uint32
		Dir, Caption                   *uint16
		Flags                          uint32
		Off, Ext                       uint16
		Default                        *uint16
		Data, Hook, Template, Reserved uintptr
		R, Ex                          uint32
	}
	d.Size = uint32(unsafe.Sizeof(d))
	d.Owner = pickerOwner()
	d.File = &buf[0]
	d.N = 32768
	d.Filter = &filter[0]
	d.Index = 1
	d.Flags = 0x80000 | 0x1000 | 0x800 | 8
	n, _, _ := syscall.NewLazyDLL("comdlg32.dll").NewProc("GetOpenFileNameW").Call(uintptr(unsafe.Pointer(&d)))
	if n == 0 {
		return ""
	}
	return syscall.UTF16ToString(buf[:])
}
