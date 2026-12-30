package main

import (
	"bytes"
	"context"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
)

func fakeMKV() []byte {
	data := make([]byte, mediaPage)
	copy(data, "\x1a\x45\xdf\xa3matroska")
	return data
}

func TestMediaSharedIndex(t *testing.T) {
	const size int64 = 80<<30 + 90
	var requests atomic.Int32
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		requests.Add(1)
		var first, last int64
		switch r.Header.Get("Range") {
		case fmt.Sprintf("bytes=0-%d", mediaPage-1):
			last = mediaPage - 1
		case fmt.Sprintf("bytes=%d-%d", size-90, size-1):
			first, last = size-90, size-1
			if r.Header.Get("If-Match") != "\"version1\"" {
				t.Error("missing validator")
			}
		default:
			t.Error("unexpected read", r.Header.Get("Range"))
			w.WriteHeader(400)
			return
		}
		w.Header().Set("ETag", "\"version1\"")
		w.Header().Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", first, last, size))
		w.WriteHeader(206)
		if first == 0 {
			w.Write(fakeMKV())
		} else {
			w.Write(bytes.Repeat([]byte{42}, 90))
		}
	}))
	defer srv.Close()
	m, err := openMedia(context.Background(), srv.URL, srv.Client())
	if err != nil {
		t.Fatal(err)
	}
	defer m.cancel()
	var wg sync.WaitGroup
	for i := 0; i < 2; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			r := httptest.NewRequest("GET", "/movie.mkv", nil)
			r.Header.Set("Range", "bytes=-80")
			w := httptest.NewRecorder()
			m.ServeHTTP(w, r)
			if w.Code != 206 || !bytes.Equal(w.Body.Bytes(), bytes.Repeat([]byte{42}, 80)) {
				t.Error("bad suffix", w.Code, w.Body.Len())
			}
		}()
	}
	wg.Wait()
	if requests.Load() != 2 {
		t.Fatal("duplicate range", requests.Load())
	}
	s := mediaSessions{sessions: map[string]*mediaFile{"id": m}}
	s.close("id")
	if m.ctx.Err() == nil {
		t.Fatal("reader still active")
	}
	w := httptest.NewRecorder()
	s.serve("id", w, httptest.NewRequest("GET", "/id", nil))
	if w.Code != 404 {
		t.Fatal("session not released")
	}
}

func TestMediaRetryMissingSuffix(t *testing.T) {
	const size = 3*mediaPage + 15
	var requests atomic.Int32
	data := append(fakeMKV(), bytes.Repeat([]byte{9}, size-mediaPage)...)
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		n := requests.Add(1)
		first, last := 0, mediaPage-1
		if n > 1 {
			first, last = int(n-1)*mediaPage, size-1
		}
		if n > 3 || r.Header.Get("Range") != fmt.Sprintf("bytes=%d-%d", first, last) {
			t.Error("wrong retry", r.Header.Get("Range"))
			w.WriteHeader(400)
			return
		}
		w.Header().Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", first, last, size))
		w.Header().Set("Content-Length", fmt.Sprint(last-first+1))
		w.WriteHeader(206)
		if n == 2 {
			last = 2*mediaPage + 3
		}
		w.Write(data[first : last+1])
	}))
	defer srv.Close()
	m, err := openMedia(context.Background(), srv.URL, srv.Client())
	if err != nil {
		t.Fatal(err)
	}
	defer m.cancel()
	dst := make([]byte, size+1)
	n, err := (mediaReader{m, context.Background()}).ReadAt(dst, 0)
	if err != io.EOF || n != size || !bytes.Equal(data, dst[:n]) || requests.Load() != 3 {
		t.Fatal(n, err, requests.Load())
	}
}

func TestMP4SharedAudioAndVideo(t *testing.T) {
	data := []byte("\x00\x00\x00\x10ftypisom\x00\x00\x00\x01")
	var requests atomic.Int32
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		requests.Add(1)
		w.Header().Set("Content-Range", "bytes 0-15/16")
		w.WriteHeader(http.StatusPartialContent)
		w.Write(data)
	}))
	defer srv.Close()
	m, err := openMedia(context.Background(), srv.URL, srv.Client())
	if err != nil {
		t.Fatal(err)
	}
	defer m.cancel()
	for i := 0; i < 2; i++ {
		r := httptest.NewRequest("GET", "/movie.mp4", nil)
		r.Header.Set("Range", "bytes=4-11")
		w := httptest.NewRecorder()
		m.ServeHTTP(w, r)
		if w.Code != 206 || w.Header().Get("Content-Type") != "video/mp4" || w.Body.String() != "ftypisom" {
			t.Fatal("invalid MP4 response", w.Code, w.Header())
		}
	}
	if requests.Load() != 1 {
		t.Fatal("readers did not share the MP4 header")
	}
}

func TestMediaRejectsUnsupportedSources(t *testing.T) {
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/no-range" {
			w.WriteHeader(200)
			return
		}
		content := "not mkv"
		if r.URL.Path == "/bad-range" {
			w.Header().Set("Content-Range", "bytes 3-9/10")
		} else {
			w.Header().Set("Content-Range", "bytes 0-6/7")
		}
		w.WriteHeader(206)
		io.WriteString(w, content)
	}))
	defer srv.Close()
	for _, src := range []string{srv.URL + "/no-range", srv.URL + "/bad-range", srv.URL + "/mp4",
		strings.Replace(srv.URL, "https:", "http:", 1), strings.Replace(srv.URL, "//", "//name@", 1)} {
		if m, err := openMedia(context.Background(), src, srv.Client()); err == nil {
			m.cancel()
			t.Fatal("accepted", src)
		}
	}
}
