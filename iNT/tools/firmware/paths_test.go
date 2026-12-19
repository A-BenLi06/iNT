// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"os"
	"path/filepath"
	"testing"

	apfs "github.com/blacktop/go-apfs"
	"github.com/blacktop/go-apfs/types"
)

type pathSample struct {
	sampleDir
	lookedUp bool
}

func (s *pathSample) Lookup(path string) (apfs.Entry, error) {
	s.lookedUp = true
	switch path {
	case "System/version.plist":
		return regular("version.plist", 2), nil
	case "alias":
		return apfs.Entry{Type: uint16(types.DT_LNK)}, nil
	}
	return s.sampleDir.Lookup(path)
}

func TestExtractPaths(t *testing.T) {
	src := &pathSample{sampleDir: sampleDir{
		regular("文.ttf", 3),
		{Name: "nested", Type: uint16(types.DT_DIR)},
		{Name: "link", Type: uint16(types.DT_LNK)},
	}}
	dest := t.TempDir()
	if err := extractPaths(src, []string{"System/version.plist", "System/Fonts"}, dest); err != nil {
		t.Fatal(err)
	}
	for path, id := range map[string]byte{"System/version.plist": 2, "System/Fonts/文.ttf": 3} {
		got, err := os.ReadFile(filepath.Join(dest, path))
		if err != nil || len(got) != 1 || got[0] != id {
			t.Fatal(path, got, err)
		}
	}
	if files, err := os.ReadDir(filepath.Join(dest, "System", "Fonts")); err != nil || len(files) != 1 {
		t.Fatal(files, err)
	}
	if extractPaths(src, []string{"alias"}, dest) == nil {
		t.Fatal("accepted a symlink")
	}
}

func TestExtractPathsValidation(t *testing.T) {
	dest := t.TempDir()
	t.Chdir(dest)
	check := func(paths []string, out string) {
		t.Helper()
		src := new(pathSample)
		if extractPaths(src, paths, out) == nil || src.lookedUp {
			t.Errorf("expected rejection before lookup for %q in %q", paths, out)
		}
	}
	check(nil, dest)
	check([]string{"System/Fonts"}, "")
	for _, path := range []string{"", "a//b", "a/", "./a", "a/../b", `a\b`, "/a", "C:/a", "a/NUL.txt", "dir./a", "system/FONTS"} {
		check([]string{"System/Fonts", path}, dest)
	}
}
