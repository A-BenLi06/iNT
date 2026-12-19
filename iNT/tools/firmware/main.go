// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only Windows adapter for iDroid fwprep image.go and its AEA reader.
package main

import (
	"bytes"
	"crypto/rand"
	"crypto/sha256"
	"flag"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"

	apfs "github.com/blacktop/go-apfs"
	"github.com/blacktop/go-apfs/types"
	"golang.org/x/sync/errgroup"
	"idroid/tools/fwprep/aea"
)

func openVolume(v *io.SectionReader) (*apfs.Reader, error) {
	var magic [4]byte
	if _, err := v.ReadAt(magic[:], 0); err != nil {
		return nil, err
	}
	if string(magic[:]) != "AEA1" {
		return apfs.OpenReader(v, v.Size())
	}
	md, err := aea.ReadMetadata(v, v.Size())
	if err != nil {
		return nil, err
	}
	// Use only Apple's public restore-image service. Never follow arbitrary
	// URLs from a local IPSW or persist key material in the extraction tree.
	u, err := url.Parse(string(md["com.apple.wkms.fcs-key-url"]))
	if err != nil || u.Scheme != "https" || u.Host != "wkms-public.apple.com" || u.User != nil || !strings.HasPrefix(u.Path, "/fcs-keys/") {
		return nil, fmt.Errorf("expected Apple public restore metadata")
	}
	client := http.Client{Timeout: 25 * time.Second, CheckRedirect: func(req *http.Request, via []*http.Request) error {
		if len(via) > 3 || req.URL.Scheme != "https" || req.URL.User != nil || req.URL.Host != "fcs-keys-pub-prod.cdn-apple.com" {
			return http.ErrUseLastResponse
		}
		return nil
	}}
	resp, err := client.Get(u.String())
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode != 200 {
		return nil, fmt.Errorf("public restore metadata: %s", resp.Status)
	}
	pem, err := io.ReadAll(io.LimitReader(resp.Body, 1<<20))
	if err != nil || len(pem) == 0 {
		return nil, fmt.Errorf("empty restore metadata")
	}
	key, err := md.SymmetricKey(pem)
	if err != nil {
		return nil, err
	}
	reader, err := aea.NewReader(v, v.Size(), key, 128<<20)
	if err != nil {
		return nil, err
	}
	return apfs.OpenReader(reader, reader.Size())
}

func extract(r *apfs.Reader, path, dest string) error {
	entry, err := r.Lookup(path)
	if err != nil {
		return err
	}
	if dest == "" {
		entries, err := r.ReadDirID(entry.ID)
		if err != nil {
			return err
		}
		for _, item := range entries {
			fmt.Println(item.Name)
		}
		return nil
	}
	return extractFile(r, entry.ID, path, dest)
}

func extractFile(r volumeReader, id uint64, path, dest string) error {
	file, err := r.OpenFileID(id)
	if err != nil {
		return err
	}
	out, err := openOutput(filepath.Dir(dest))
	if err != nil {
		return err
	}
	defer out.Close()
	return writeFile(file, path, out, filepath.Base(dest))
}

func writeFile(file *apfs.File, path string, out *outputDir, dest string) error {
	if !file.Mode.IsRegular() || file.Size < 0 {
		return fmt.Errorf("expected a regular file")
	}
	return writeOutput(io.NewSectionReader(file, 0, file.Size), file.Size, path, out, dest)
}

func writeOutput(src io.Reader, size int64, path string, out *outputDir, dest string) error {
	if !validFilename(dest) {
		return fmt.Errorf("unsafe output name %q", dest)
	}
	tempName := ".extract-" + rand.Text()
	tmp, err := out.OpenFile(tempName, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0600)
	if err != nil {
		return err
	}
	defer out.Remove(tempName)
	_, err = io.CopyN(tmp, src, size)
	closeErr := tmp.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	if info, err := out.Lstat(dest); !os.IsNotExist(err) {
		if err == nil && out.existing[dest] && info.Mode().IsRegular() && info.Size() == size {
			a, aErr := digest(out, tempName)
			b, bErr := digest(out, dest)
			if aErr == nil && bErr == nil && a == b {
				fmt.Fprintf(os.Stderr, "Verified %s\n", path)
				return nil
			}
		}
		return fmt.Errorf("destination differs or inaccessible: %s", dest)
	}
	if err = out.Link(tempName, dest); err != nil {
		return err
	}
	fmt.Fprintf(os.Stderr, "Extracted %s (%d bytes)\n", path, size)
	return nil
}

func digest(out *outputDir, path string) ([32]byte, error) {
	f, err := out.openRegular(path)
	if err != nil {
		return [32]byte{}, err
	}
	defer f.Close()
	h := sha256.New()
	_, err = io.Copy(h, f)
	return [32]byte(h.Sum(nil)), err
}

type volumeReader interface {
	Lookup(string) (apfs.Entry, error)
	ReadDirID(uint64) ([]apfs.Entry, error)
	OpenFileID(uint64) (*apfs.File, error)
}

func cacheSet(r volumeReader, dir, dest string, files bool) error {
	if dest == "" {
		return fmt.Errorf("directory extraction requires -out")
	}
	entry, err := r.Lookup(dir)
	if err != nil {
		return err
	}
	if entry.Type != uint16(types.DT_DIR) {
		return fmt.Errorf("expected an APFS directory: %s", dir)
	}
	return extractDirectory(r, entry.ID, dir, dest, files)
}

func extractDirectory(r volumeReader, id uint64, dir, dest string, files bool) error {
	entries, err := r.ReadDirID(id)
	if err != nil {
		return err
	}
	valid := regexp.MustCompile(`^dyld_shared_cache_arm64e?(\.[0-9]+(\.dyld[a-z]+)?)?$`)
	selected := make([]apfs.Entry, 0, len(entries))
	names := make(map[string]bool)
	for _, item := range entries {
		if files && item.Type != uint16(types.DT_REG) || !files && !valid.MatchString(item.Name) {
			continue
		}
		key := strings.ToUpper(item.Name)
		if !validFilename(item.Name) || names[key] {
			return fmt.Errorf("unsafe or duplicate output name %q", item.Name)
		}
		names[key] = true
		selected = append(selected, item)
	}
	if !files && len(selected) == 0 {
		return fmt.Errorf("no ARM64 shared cache in %s", dir)
	}
	out, err := openOutput(dest)
	if err != nil {
		return err
	}
	defer out.Close()
	var group errgroup.Group
	group.SetLimit(6)
	for _, item := range selected {
		file, err := r.OpenFileID(item.ID)
		if err != nil {
			_ = group.Wait()
			return err
		}
		group.Go(func() error { return writeFile(file, item.Name, out, item.Name) })
	}
	return group.Wait()
}

// Resolve the complete list before writing any files. Each path is also used
// as a Windows destination under dest, so validate it before filepath.Join.
func extractPaths(r volumeReader, paths []string, dest string) error {
	if dest == "" || len(paths) == 0 {
		return fmt.Errorf("expected an output directory and at least one relative path")
	}
	seen := make(map[string]bool)
	for _, path := range paths {
		for _, name := range strings.Split(path, "/") {
			if !validFilename(name) {
				return fmt.Errorf("unsafe output path %q", path)
			}
		}
		key := strings.ToUpper(path)
		if seen[key] {
			return fmt.Errorf("duplicate output path %q", path)
		}
		seen[key] = true
	}
	entries := make([]apfs.Entry, len(paths))
	for i, path := range paths {
		entry, err := r.Lookup(path)
		if err != nil {
			return fmt.Errorf("%s: %w", path, err)
		}
		if entry.Type != uint16(types.DT_DIR) && entry.Type != uint16(types.DT_REG) {
			return fmt.Errorf("expected a regular file or directory: %s", path)
		}
		entries[i] = entry
	}
	for i, entry := range entries {
		path := paths[i]
		target := filepath.Join(dest, filepath.FromSlash(path))
		var err error
		if entry.Type == uint16(types.DT_DIR) {
			err = extractDirectory(r, entry.ID, path, target, true)
		} else {
			err = extractFile(r, entry.ID, path, target)
		}
		if err != nil {
			return fmt.Errorf("%s: %w", path, err)
		}
	}
	return nil
}

func run() error {
	trust := flag.Bool("static-trust-cache", false, "copy the manifest-verified StaticTrustCache IM4P to -out")
	caches := flag.Bool("cache-set", false, "copy the original ARM64 dyld cache and subcaches to -out")
	files := flag.Bool("files", false, "copy regular files directly in the specified directory to -out")
	paths := flag.Bool("paths", false, "copy files or directory contents under -out, preserving relative paths")
	cache := flag.String("cache", ".cache/ipsw", "directory for HTTP range cache")
	device := flag.String("device", "", "BuildManifest DeviceClass")
	component := flag.String("volume", "OS", "BuildManifest component, e.g. Cryptex1,SystemOS")
	output := flag.String("out", "", "output file, or directory with -files, -paths or -cache-set")
	flag.Parse()
	if *trust {
		if flag.NArg() != 1 || *output == "" || *files || *caches || *paths || *component != "OS" {
			return fmt.Errorf("usage: iuwp-firmware -static-trust-cache [-device class] -out file <local IPSW or Apple URL>")
		}
	} else if flag.NArg() < 2 || (!*paths && flag.NArg() != 2) {
		return fmt.Errorf("usage: iuwp-firmware [options] <local IPSW or Apple URL> <path in volume> [more paths with -paths]")
	}
	if (*files && *caches) || (*paths && (*caches || *files)) {
		return fmt.Errorf("-paths, -files and -cache-set are mutually exclusive")
	}
	if (*caches || *files || *paths) && *output == "" {
		return fmt.Errorf("directory extraction requires -out")
	}
	a, err := openArchive(flag.Arg(0), *cache)
	if err != nil {
		return err
	}
	defer a.close()
	if *trust {
		data, err := a.staticTrustCache(*device)
		if err != nil {
			return err
		}
		out, err := openOutput(filepath.Dir(*output))
		if err != nil {
			return err
		}
		defer out.Close()
		return writeOutput(bytes.NewReader(data), int64(len(data)), "StaticTrustCache", out, filepath.Base(*output))
	}
	volume, err := a.volume(*component, *device)
	if err != nil {
		return err
	}
	reader, err := openVolume(volume)
	if err != nil {
		return err
	}
	if *paths {
		return extractPaths(reader, flag.Args()[1:], *output)
	}
	if *caches || *files {
		if *caches && a.network != nil {
			a.network.bulk = true
		}
		return cacheSet(reader, flag.Arg(1), *output, *files)
	}
	return extract(reader, flag.Arg(1), *output)
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "iuwp-firmware:", err)
		os.Exit(1)
	}
}
