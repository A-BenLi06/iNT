// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"bytes"
	"fmt"
	"os"
	"path/filepath"
	"testing"

	apfs "github.com/blacktop/go-apfs"
	"github.com/blacktop/go-apfs/types"
)

type sampleDir []apfs.Entry

func (s sampleDir) Lookup(string) (apfs.Entry, error) {
	return apfs.Entry{ID: 1, Type: uint16(types.DT_DIR)}, nil
}
func (s sampleDir) ReadDirID(id uint64) ([]apfs.Entry, error) {
	if id != 1 {
		return nil, fmt.Errorf("unexpected recursion")
	}
	return s, nil
}
func (s sampleDir) OpenFileID(id uint64) (*apfs.File, error) {
	if id == 0 {
		return nil, fmt.Errorf("non-regular entry opened")
	}
	return &apfs.File{ReaderAt: bytes.NewReader([]byte{byte(id)}), Size: 1}, nil
}
func regular(name string, id uint64) apfs.Entry {
	return apfs.Entry{Name: name, ID: id, Type: uint16(types.DT_REG)}
}

func TestDirectoryModes(t *testing.T) {
	src := sampleDir{
		{Name: "child", Type: uint16(types.DT_DIR)},
		{Name: "alias", Type: uint16(types.DT_LNK)},
		regular("文😀.dat", 1), regular("dyld_shared_cache_arm64e.01", 2),
	}
	for _, files := range []bool{false, true} {
		dest := filepath.Join(t.TempDir(), "one", "two")
		for range 2 {
			if err := cacheSet(src, "test", dest, files); err != nil {
				t.Fatal(err)
			}
		}
		entries, err := os.ReadDir(dest)
		if err != nil || len(entries) != 1 && !files || len(entries) != 2 && files {
			t.Fatal(entries, err)
		}
		for _, entry := range src[2:] {
			if !files && entry.ID == 1 {
				continue
			}
			got, err := os.ReadFile(filepath.Join(dest, entry.Name))
			if err != nil || !bytes.Equal(got, []byte{byte(entry.ID)}) {
				t.Fatal(got, err)
			}
		}
	}
}

func TestUnsafeNames(t *testing.T) {
	for _, name := range []string{
		"", ".", "..", "a..\\b", "..\\file", "a/b", "a:b", "C:foo", "name.", "name ",
		"nuL.txt", "PRN .dat", "Com1", "lpt².tmp", "CONOUT$", "a?b", "a<b", "\x00", "\xff",
	} {
		if validFilename(name) {
			t.Errorf("accepted %q", name)
		}
	}
	src := sampleDir{regular("alpha", 1), regular("ALPHA", 1)}
	if cacheSet(src, "test", t.TempDir(), true) == nil {
		t.Fatal("accepted colliding input names")
	}
}

func TestOutputAliases(t *testing.T) {
	dest := t.TempDir()
	original := filepath.Join(t.TempDir(), "original")
	if err := os.WriteFile(original, []byte{1}, 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Link(original, filepath.Join(dest, "alias")); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dest, "plain"), []byte{1}, 0600); err != nil {
		t.Fatal(err)
	}
	for _, entry := range []apfs.Entry{regular("alias", 1), regular("PLAIN", 1), regular("plain", 2)} {
		if cacheSet(sampleDir{entry}, "test", dest, true) == nil {
			t.Fatalf("accepted alias or conflict %q", entry.Name)
		}
	}
	for _, path := range []string{original, filepath.Join(dest, "plain")} {
		if data, err := os.ReadFile(path); err != nil || !bytes.Equal(data, []byte{1}) {
			t.Fatal("unexpected overwrite", data, err)
		}
	}
}

func TestLinkedOutputDirectory(t *testing.T) {
	outside := t.TempDir()
	link := filepath.Join(t.TempDir(), "link")
	if err := os.Symlink(outside, link); err != nil {
		t.Skipf("cannot create symbolic link: %v", err)
	}
	if cacheSet(sampleDir{regular("test", 1)}, "test", filepath.Join(link, "sub"), true) == nil {
		t.Fatal("accepted linked parent")
	}
	if entries, err := os.ReadDir(outside); err != nil || len(entries) != 0 {
		t.Fatal(entries, err)
	}
}
