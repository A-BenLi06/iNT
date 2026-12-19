// SPDX-License-Identifier: GPL-3.0-or-later
package main

import (
	"archive/zip"
	"bytes"
	"crypto/sha512"
	"encoding/base64"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"net/url"
	"strings"
	"testing"
)

func TestStaticTrustCache(t *testing.T) {
	const data = "raw IM4P"
	hash := sha512.Sum384([]byte(data))
	digest := base64.StdEncoding.EncodeToString(hash[:])
	oversize := strings.Repeat("x", (16<<20)+1)
	largeHash := sha512.Sum384([]byte(oversize))
	for _, tc := range []struct {
		name, contents, digest string
		copies                 int
		valid                  bool
	}{
		{"intact", data, digest, 1, true},
		{"altered", "different", digest, 1, false},
		{"missing digest", data, "", 1, false},
		{"duplicate", data, digest, 2, false},
		{"missing", data, digest, 0, false},
		{"oversized", oversize, base64.StdEncoding.EncodeToString(largeHash[:]), 1, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			var buf bytes.Buffer
			z := zip.NewWriter(&buf)
			m, _ := z.Create("BuildManifest.plist")
			fmt.Fprintf(m, `<plist version="1.0"><dict><key>BuildIdentities</key><array>
			<dict><key>Info</key><dict><key>DeviceClass</key><string>x</string></dict>
			<key>Manifest</key><dict><key>StaticTrustCache</key><dict><key>Digest</key><data>%s</data>
			<key>Info</key><dict><key>Path</key><string>Firmware/cache</string></dict></dict></dict></dict>
			</array></dict></plist>`, tc.digest)
			for range tc.copies {
				entry, _ := z.Create("Firmware/cache")
				io.WriteString(entry, tc.contents)
			}
			if err := z.Close(); err != nil {
				t.Fatal(err)
			}
			a := archive{ReaderAt: bytes.NewReader(buf.Bytes()), size: int64(buf.Len())}
			got, err := a.staticTrustCache("X")
			if (err == nil) != tc.valid || tc.valid && string(got) != data {
				t.Fatal(got, err)
			}
			if _, err := a.staticTrustCache("y"); err == nil {
				t.Fatal("accepted mismatched device")
			}
		})
	}
}

func TestRange(t *testing.T) {
	for _, test := range []struct {
		status       int
		header, body string
		valid        bool
	}{
		{206, "bytes 0-3/4", "abcd", true},
		{206, "bytes 1-4/5", "abcd", false},
		{206, "bytes 0-3/4", "abc", false},
		{206, "bytes 0-3/4", "abcde", false},
		{200, "bytes 0-3/4", "abcd", false},
		{206, "bytes 0-3/5", "abcd", false},
	} {
		server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, req *http.Request) {
			if req.Header.Get("Range") != "bytes=0-3" {
				t.Error("unexpected range")
			}
			w.Header().Set("Content-Range", test.header)
			w.WriteHeader(test.status)
			io.WriteString(w, test.body)
		}))
		r := remote{client: server.Client(), url: server.URL, dir: t.TempDir(), size: 4}
		if test.valid {
			buf := make([]byte, 4)
			for i := 0; i < 2; i++ {
				n, err := r.ReadAt(buf, 1)
				if err != io.EOF || n != 3 || string(buf[:3]) != "bcd" {
					t.Fatal(n, err, buf)
				}
			}
			if r.received.Load() != 4 {
				t.Fatal("failed to reuse range")
			}
		} else if _, err := r.fetch(0, 3); err == nil {
			t.Error("accepted", test)
		}
		server.Close()
	}
}
func TestHosts(t *testing.T) {
	for _, s := range []string{"http://updates.cdn-apple.com/", "https://updates.cdn-apple.com.example.org/", "https://user@updates.cdn-apple.com/"} {
		u, _ := url.Parse(s)
		if checkCDN(u) == nil {
			t.Fatal(s)
		}
	}
}
func TestVolume(t *testing.T) {
	var buf bytes.Buffer
	z := zip.NewWriter(&buf)
	m, _ := z.Create("BuildManifest.plist")
	io.WriteString(m, `<plist version="1.0"><dict><key>BuildIdentities</key><array>
    <dict><key>Info</key><dict><key>DeviceClass</key><string>x</string></dict><key>Manifest</key><dict><key>OS</key><dict><key>Info</key><dict><key>Path</key><string>a</string></dict></dict></dict></dict>
    <dict><key>Info</key><dict><key>DeviceClass</key><string>y</string></dict><key>Manifest</key><dict><key>OS</key><dict><key>Info</key><dict><key>Path</key><string>b</string></dict></dict></dict></dict>
    </array></dict></plist>`)
	f, _ := z.CreateHeader(&zip.FileHeader{Name: "a", Method: zip.Store})
	io.WriteString(f, "disk")
	f, _ = z.Create("b")
	io.WriteString(f, "compressed")
	if err := z.Close(); err != nil {
		t.Fatal(err)
	}
	a := archive{ReaderAt: bytes.NewReader(buf.Bytes()), size: int64(buf.Len())}
	for _, key := range []string{"", "z", "y"} {
		if _, err := a.volume("OS", key); err == nil {
			t.Fatal(key)
		}
	}
	v, err := a.volume("OS", "x")
	if err != nil {
		t.Fatal(err)
	}
	b, err := io.ReadAll(v)
	if err != nil || string(b) != "disk" {
		t.Fatal(b, err)
	}
}
