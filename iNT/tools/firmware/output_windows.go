// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"syscall"
	"unicode/utf8"
)

// A single APFS name must stay a single Windows name. IsLocal checks DOS
// devices, including numbered COM/LPT names with superscript digits.
func validFilename(name string) bool {
	base, _, _ := strings.Cut(name, ".")
	base = strings.TrimRight(base, " ")
	return utf8.ValidString(name) && filepath.IsLocal(name) &&
		(base == "" || filepath.IsLocal(base)) &&
		!strings.ContainsAny(name, "/\\:<>\"|?*") && !strings.HasSuffix(name, ".") &&
		!strings.HasSuffix(name, " ") && strings.IndexFunc(name, func(c rune) bool { return c < 32 }) < 0
}

type outputDir struct {
	*os.Root
	existing map[string]bool
}

// Anchor each directory lookup at the parent handle. Never traverse a
// junction or symlink when creating a missing part of the destination.
func openOutput(dest string) (*outputDir, error) {
	abs, err := filepath.Abs(dest)
	if err != nil {
		return nil, err
	}
	vol := filepath.VolumeName(abs)
	if vol == "" || strings.HasPrefix(vol, "\\\\?\\") || strings.HasPrefix(vol, "\\\\.\\") {
		return nil, fmt.Errorf("invalid output volume %q", vol)
	}
	root, err := os.OpenRoot(vol + "\\")
	if err != nil {
		return nil, err
	}
	for _, part := range strings.Split(abs[len(vol):], "\\") {
		if part == "" {
			continue
		}
		if !validFilename(part) {
			root.Close()
			return nil, fmt.Errorf("invalid output directory %q", part)
		}
		info, err := root.Lstat(part)
		if os.IsNotExist(err) {
			if err = root.Mkdir(part, 0700); err == nil {
				info, err = root.Lstat(part)
			}
		}
		if err != nil {
			root.Close()
			return nil, err
		}
		if !info.IsDir() || isReparse(info) {
			root.Close()
			return nil, fmt.Errorf("expected a plain output directory %q", part)
		}
		child, err := root.OpenRoot(part)
		root.Close()
		if err != nil {
			return nil, err
		}
		root = child
	}
	// Only verify existing files by their actual long names. Opening an
	// unlisted name could resolve to an 8.3 alias or another case variant.
	d, err := root.Open(".")
	if err != nil {
		root.Close()
		return nil, err
	}
	defer d.Close()
	names, err := d.Readdirnames(-1)
	if err != nil {
		root.Close()
		return nil, err
	}
	out := &outputDir{root, make(map[string]bool, len(names))}
	for _, name := range names {
		out.existing[name] = true
	}
	return out, nil
}

func isReparse(info os.FileInfo) bool {
	return info.Sys().(*syscall.Win32FileAttributeData).FileAttributes&syscall.FILE_ATTRIBUTE_REPARSE_POINT != 0
}

func (out *outputDir) openRegular(name string) (*os.File, error) {
	info, err := out.Lstat(name)
	if err != nil {
		return nil, err
	}
	if !info.Mode().IsRegular() || isReparse(info) {
		return nil, fmt.Errorf("expected a plain output file %q", name)
	}
	f, err := out.Open(name)
	if err != nil {
		return nil, err
	}
	var attr syscall.ByHandleFileInformation
	if err := syscall.GetFileInformationByHandle(syscall.Handle(f.Fd()), &attr); err != nil {
		f.Close()
		return nil, err
	}
	if attr.NumberOfLinks != 1 {
		f.Close()
		return nil, fmt.Errorf("unexpected hard link %q", name)
	}
	return f, nil
}
