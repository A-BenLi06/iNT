// SPDX-License-Identifier: GPL-3.0-or-later
// HTTP range validation follows iDroid docker/fetch-firmware.py. Stored ZIP
// members are addressed without downloading the entire restore archive.
package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha256"
	"crypto/sha512"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/blacktop/go-plist"
)

type remote struct {
	client   *http.Client
	url, dir string
	size     int64
	received atomic.Int64
	bulk     bool
	locks    [64]sync.Mutex
}

func checkCDN(u *url.URL) error {
	if u.Scheme != "https" || u.User != nil || (u.Host != "updates.cdn-apple.com" && u.Host != "secure-appldnld.apple.com") {
		return fmt.Errorf("expected an HTTPS Apple restore image URL")
	}
	return nil
}

func (r *remote) fetch(first, last int64) ([]byte, error) {
	req, err := http.NewRequest(http.MethodGet, r.url, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Range", fmt.Sprintf("bytes=%d-%d", first, last))
	req.Header.Set("Accept-Encoding", "identity")
	resp, err := r.client.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	var a, b, total int64
	cr := resp.Header.Get("Content-Range")
	n, parseErr := fmt.Sscanf(cr, "bytes %d-%d/%d", &a, &b, &total)
	if resp.StatusCode != 206 || n != 3 || parseErr != nil || a != first || b != last ||
		total <= last || (r.size != 0 && total != r.size) || cr != fmt.Sprintf("bytes %d-%d/%d", a, b, total) {
		return nil, fmt.Errorf("bad HTTP range %d %q, requested %d-%d", resp.StatusCode, cr, first, last)
	}
	data, err := io.ReadAll(io.LimitReader(resp.Body, last-first+2))
	if err != nil || int64(len(data)) != last-first+1 {
		return nil, io.ErrUnexpectedEOF
	}
	if r.size == 0 {
		r.size = total
	}
	r.received.Add(int64(len(data)))
	return data, nil
}

func (r *remote) ReadAt(p []byte, off int64) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	if off < 0 || off >= r.size {
		return 0, io.EOF
	}
	if r.bulk && len(p) > 64<<10 {
		const block int64 = 2 << 20
		done := 0
		for done < len(p) {
			first := off &^ (block - 1)
			last := min(first+block, r.size) - 1
			if off > last {
				return done, io.EOF
			}
			n := min(len(p)-done, int(last-off+1))
			if err := r.readBlock(p[done:done+n], off, first, last); err != nil {
				return done, err
			}
			done += n
			off += int64(n)
		}
		return done, nil
	}
	// Coalesce the multiple tiny reads of each ZIP or AEA header.
	first, last := off, min(off+int64(len(p)), r.size)-1
	if len(p) < 16384 {
		first = off &^ 16383
		last = min((last | 16383), r.size-1)
	}
	if last-first >= 32<<20 {
		return 0, fmt.Errorf("excessive remote read")
	}
	n := min(len(p), int(last-off+1))
	if err := r.readBlock(p[:n], off, first, last); err != nil {
		return 0, err
	}
	if n < len(p) {
		return n, io.EOF
	}
	return n, nil
}

func (r *remote) readBlock(p []byte, off, first, last int64) error {
	mu := &r.locks[(first>>21)%int64(len(r.locks))]
	mu.Lock()
	defer mu.Unlock()
	path := filepath.Join(r.dir, fmt.Sprintf("%x-%x.bin", first, last))
	if info, err := os.Stat(path); err == nil && info.Size() == last-first+1 {
		f, err := os.Open(path)
		if err != nil {
			return err
		}
		defer f.Close()
		_, err = f.ReadAt(p, off-first)
		return err
	}
	var data []byte
	var err error
	for attempt := 0; attempt < 3; attempt++ {
		data, err = r.fetch(first, last)
		if err == nil {
			break
		}
		time.Sleep(time.Duration(attempt+1) * time.Second)
	}
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(r.dir, ".range-*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	_, err = tmp.Write(data)
	closeErr := tmp.Close()
	if err != nil {
		return err
	}
	if closeErr != nil {
		return closeErr
	}
	if err = os.Rename(tmp.Name(), path); err != nil {
		return err
	}
	copy(p, data[off-first:])
	return nil
}

type archive struct {
	io.ReaderAt
	size    int64
	file    *os.File
	network *remote
}

func openArchive(location, cache string) (*archive, error) {
	if !strings.Contains(location, "://") {
		f, err := os.Open(location)
		if err != nil {
			return nil, err
		}
		info, err := f.Stat()
		if err != nil {
			f.Close()
			return nil, err
		}
		return &archive{ReaderAt: f, size: info.Size(), file: f}, nil
	}
	u, err := url.Parse(location)
	if err != nil {
		return nil, err
	}
	if err = checkCDN(u); err != nil {
		return nil, err
	}
	client := &http.Client{Timeout: 60 * time.Second, CheckRedirect: func(req *http.Request, via []*http.Request) error {
		if len(via) > 4 {
			return fmt.Errorf("too many redirects")
		}
		return checkCDN(req.URL)
	}}
	r := &remote{client: client, url: location, dir: filepath.Join(cache, fmt.Sprintf("%x", sha256.Sum256([]byte(location))))}
	if err = os.MkdirAll(r.dir, 0700); err != nil {
		return nil, err
	}
	if _, err = r.fetch(0, 0); err != nil {
		return nil, err
	}
	return &archive{ReaderAt: r, size: r.size, network: r}, nil
}

func (a *archive) close() {
	if a.file != nil {
		a.file.Close()
	}
	if a.network != nil {
		fmt.Fprintf(os.Stderr, "Received %.2f MiB of %.2f MiB\n", float64(a.network.received.Load())/(1<<20), float64(a.size)/(1<<20))
	}
}

type manifest struct {
	ProductVersion, ProductBuildVersion string
	BuildIdentities                     []struct {
		Info     struct{ DeviceClass string }
		Manifest map[string]componentInfo
	}
}

type componentInfo struct {
	Info   struct{ Path string }
	Digest []byte
}

func (a *archive) component(component, device string) (*zip.File, []byte, error) {
	z, err := zip.NewReader(a, a.size)
	if err != nil {
		return nil, nil, err
	}
	f, err := z.Open("BuildManifest.plist")
	if err != nil {
		return nil, nil, err
	}
	defer f.Close()
	raw, err := io.ReadAll(io.LimitReader(f, (32<<20)+1))
	if err != nil || len(raw) > 32<<20 {
		return nil, nil, fmt.Errorf("invalid BuildManifest.plist")
	}
	var m manifest
	if _, err = plist.Unmarshal(raw, &m); err != nil {
		return nil, nil, err
	}
	var chosen componentInfo
	for _, id := range m.BuildIdentities {
		if device != "" && !strings.EqualFold(id.Info.DeviceClass, device) {
			continue
		}
		entry := id.Manifest[component]
		if entry.Info.Path == "" {
			continue
		}
		if chosen.Info.Path != "" && (chosen.Info.Path != entry.Info.Path || !bytes.Equal(chosen.Digest, entry.Digest)) {
			return nil, nil, fmt.Errorf("ambiguous %s component, supply -device", component)
		}
		chosen = entry
	}
	name := chosen.Info.Path
	if name == "" {
		return nil, nil, fmt.Errorf("no %s for that device in manifest", component)
	}
	var file *zip.File
	for _, item := range z.File {
		if item.Name != name {
			continue
		}
		if file != nil {
			return nil, nil, fmt.Errorf("duplicate IPSW member %s", name)
		}
		file = item
	}
	if file == nil {
		return nil, nil, fmt.Errorf("missing IPSW member %s", name)
	}
	fmt.Fprintf(os.Stderr, "%s (%s) %s %s\n", m.ProductVersion, m.ProductBuildVersion, component, name)
	return file, chosen.Digest, nil
}

func (a *archive) volume(component, device string) (*io.SectionReader, error) {
	item, _, err := a.component(component, device)
	if err != nil {
		return nil, err
	}
	if item.Method != zip.Store || item.Flags&1 != 0 || item.CompressedSize64 != item.UncompressedSize64 {
		return nil, fmt.Errorf("expected stored, seekable IPSW volume")
	}
	offset, err := item.DataOffset()
	if err != nil {
		return nil, err
	}
	if offset < 0 || offset > a.size || item.UncompressedSize64 > uint64(a.size-offset) {
		return nil, fmt.Errorf("invalid ZIP volume bounds")
	}
	return io.NewSectionReader(a, offset, int64(item.UncompressedSize64)), nil
}

func (a *archive) staticTrustCache(device string) ([]byte, error) {
	file, expected, err := a.component("StaticTrustCache", device)
	if err != nil {
		return nil, err
	}
	const limit = 16 << 20
	if len(expected) != sha512.Size384 || file.Flags&1 != 0 || file.UncompressedSize64 == 0 ||
		file.UncompressedSize64 > limit || file.CompressedSize64 > limit || !file.Mode().IsRegular() {
		return nil, fmt.Errorf("invalid StaticTrustCache member or missing SHA-384 digest")
	}
	f, err := file.Open()
	if err != nil {
		return nil, err
	}
	defer f.Close()
	data, err := io.ReadAll(io.LimitReader(f, limit+1))
	if err != nil {
		return nil, err
	}
	sum := sha512.Sum384(data)
	if len(data) > limit || !bytes.Equal(sum[:], expected) {
		return nil, fmt.Errorf("StaticTrustCache SHA-384 mismatch")
	}
	return data, nil
}
