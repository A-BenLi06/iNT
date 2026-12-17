// SPDX-License-Identifier: GPL-3.0-or-later
// Read-only Windows adapter for iDroid fwprep image.go and its AEA reader.
package main

import (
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
	file, err := r.OpenFileID(entry.ID)
	if err != nil {
		return err
	}
	return writeFile(file, path, dest)
}
func writeFile(file *apfs.File, path, dest string) error {
	if !file.Mode.IsRegular() {
		return fmt.Errorf("expected a regular file")
	}
	if err := os.MkdirAll(filepath.Dir(dest), 0700); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(filepath.Dir(dest), ".extract-*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	_, err = io.CopyN(tmp, io.NewSectionReader(file, 0, file.Size), file.Size)
	closeErr := tmp.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	if info, err := os.Lstat(dest); !os.IsNotExist(err) {
		if err == nil && info.Mode().IsRegular() && info.Size() == file.Size {
			a, aErr := digest(tmp.Name())
			b, bErr := digest(dest)
			if aErr == nil && bErr == nil && a == b {
				fmt.Fprintf(os.Stderr, "Verified %s\n", path)
				return nil
			}
		}
		return fmt.Errorf("destination differs or inaccessible: %s", dest)
	}
	if err = os.Link(tmp.Name(), dest); err != nil {
		return err
	}
	fmt.Fprintf(os.Stderr, "Extracted %s (%d bytes)\n", path, file.Size)
	return nil
}

func digest(path string) ([32]byte, error) {
	f, err := os.Open(path)
	if err != nil {
		return [32]byte{}, err
	}
	defer f.Close()
	h := sha256.New()
	_, err = io.Copy(h, f)
	return [32]byte(h.Sum(nil)), err
}

func cacheSet(r *apfs.Reader, dir, dest string) error {
	if dest == "" {
		return fmt.Errorf("cache extraction requires -out")
	}
	entry, err := r.Lookup(dir)
	if err != nil {
		return err
	}
	entries, err := r.ReadDirID(entry.ID)
	if err != nil {
		return err
	}
	valid := regexp.MustCompile(`^dyld_shared_cache_arm64e?(\.[0-9]+(\.dyld[a-z]+)?)?$`)
	var group errgroup.Group
	group.SetLimit(6)
	matched := 0
	for _, item := range entries {
		if !valid.MatchString(item.Name) {
			continue
		}
		matched++
		file, err := r.OpenFileID(item.ID)
		if err != nil {
			_ = group.Wait()
			return err
		}
		target := filepath.Join(dest, item.Name)
		group.Go(func() error { return writeFile(file, item.Name, target) })
	}
	if matched == 0 {
		return fmt.Errorf("no ARM64 shared cache in %s", dir)
	}
	return group.Wait()
}

func run() error {
	caches := flag.Bool("cache-set", false, "copy the original ARM64 dyld cache and subcaches to -out")
	cache := flag.String("cache", ".cache/ipsw", "directory for HTTP range cache")
	device := flag.String("device", "", "BuildManifest DeviceClass")
	component := flag.String("volume", "OS", "BuildManifest component, e.g. Cryptex1,SystemOS")
	output := flag.String("out", "", "extract one regular file instead of listing a directory")
	flag.Parse()
	if flag.NArg() != 2 {
		return fmt.Errorf("usage: iuwp-firmware [options] <local IPSW or Apple URL> <path in volume>")
	}
	a, err := openArchive(flag.Arg(0), *cache)
	if err != nil {
		return err
	}
	defer a.close()
	volume, err := a.volume(*component, *device)
	if err != nil {
		return err
	}
	reader, err := openVolume(volume)
	if err != nil {
		return err
	}
	if *caches {
		if a.network != nil {
			a.network.bulk = true
		}
		return cacheSet(reader, flag.Arg(1), *output)
	}
	return extract(reader, flag.Arg(1), *output)
}

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "iuwp-firmware:", err)
		os.Exit(1)
	}
}
