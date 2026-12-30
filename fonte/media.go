package main

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"slices"
	"sync"
	"time"
)

// Only the launcher knows the random path prefix. A session adds a second
// opaque ID so neither reader ever has to put provider credentials in a URL.
type mediaSessions struct {
	sync.Mutex
	sessions map[string]*mediaFile
}

func (s *mediaSessions) serve(op string, w http.ResponseWriter, r *http.Request) {
	if r.Method == "POST" && op == "open" {
		source, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 32768))
		if err != nil {
			http.Error(w, "Invalid source", 400)
			return
		}
		m, err := openMedia(context.Background(), string(source), mediaClient)
		if err != nil {
			w.WriteHeader(http.StatusNoContent)
			return
		}
		id := fmt.Sprintf("%s/%d.%s", key(), m.size, m.ext)
		s.Lock()
		if s.sessions == nil {
			s.sessions = make(map[string]*mediaFile)
		}
		s.sessions[id] = m
		s.Unlock()
		if _, err = io.WriteString(w, id); err != nil || r.Context().Err() != nil {
			s.close(id)
		}
		return
	}
	if r.Method == "POST" {
		s.close(op)
		return
	}
	s.Lock()
	m := s.sessions[op]
	s.Unlock()
	if m == nil || (r.Method != "GET" && r.Method != "HEAD") {
		http.NotFound(w, r)
		return
	}
	m.ServeHTTP(w, r)
}

func (s *mediaSessions) close(id string) {
	s.Lock()
	m := s.sessions[id]
	delete(s.sessions, id)
	s.Unlock()
	if m != nil {
		m.cancel()
	}
}

// Media Foundation and libmpv seek independently in the same MKV. Keep
// recently read pages in memory so their overlapping reads share one GET.
const (
	mediaPage  = 512 << 10
	mediaPages = 192
	mediaBatch = 32
)

var mediaClient = &http.Client{
	Timeout: 25 * time.Second,
	CheckRedirect: func(r *http.Request, via []*http.Request) error {
		if len(via) >= 8 || r.URL.Scheme != "https" || r.URL.User != nil {
			return errors.New("invalid media redirect")
		}
		r.Header.Del("Referer")
		return nil
	},
}

type mediaBlock struct {
	ready chan struct{}
	data  []byte
	err   error
	next  int64
}

type mediaFile struct {
	ext     string
	ctx     context.Context
	cancel  context.CancelFunc
	client  *http.Client
	source  string
	size    int64
	etag    string
	mu      sync.Mutex
	pages   map[int64]*mediaBlock
	order   []int64
	workers chan struct{}
}

func (m *mediaFile) request(first, last int64) (*http.Response, int64, error) {
	req, err := http.NewRequestWithContext(m.ctx, "GET", m.source, nil)
	if err != nil {
		return nil, 0, err
	}
	req.Header.Set("Range", fmt.Sprintf("bytes=%d-%d", first, last))
	req.Header.Set("Accept-Encoding", "identity")
	if m.etag != "" {
		req.Header.Set("If-Match", m.etag)
	}
	resp, err := m.client.Do(req)
	if err != nil {
		return nil, 0, err
	}
	var a, b, size int64
	n, _ := fmt.Sscanf(resp.Header.Get("Content-Range"), "bytes %d-%d/%d", &a, &b, &size)
	if resp.StatusCode != http.StatusPartialContent || n != 3 || a != first || size <= a ||
		b != min(last, size-1) || (m.size != 0 && size != m.size) ||
		(m.etag != "" && resp.Header.Get("ETag") != "" && resp.Header.Get("ETag") != m.etag) ||
		(resp.ContentLength >= 0 && resp.ContentLength != b-a+1) {
		resp.Body.Close()
		return nil, 0, errors.New("unexpected media range")
	}
	return resp, size, nil
}

func openMedia(ctx context.Context, source string, client *http.Client) (*mediaFile, error) {
	u, err := url.Parse(source)
	if err != nil || u.Scheme != "https" || u.Hostname() == "" || u.User != nil {
		return nil, errors.New("invalid media URL")
	}
	ctx, cancel := context.WithCancel(ctx)
	m := &mediaFile{source: source, client: client, ctx: ctx, cancel: cancel,
		pages: make(map[int64]*mediaBlock), workers: make(chan struct{}, 3)}
	resp, size, err := m.request(0, mediaPage-1)
	if err != nil {
		cancel()
		return nil, err
	}
	defer resp.Body.Close()
	data := make([]byte, min(size, mediaPage))
	if _, err = io.ReadFull(resp.Body, data); err != nil {
		cancel()
		return nil, err
	}
	switch {
	case bytes.HasPrefix(data, []byte{0x1a, 0x45, 0xdf, 0xa3}) &&
		bytes.Contains(data[:min(len(data), 4096)], []byte("matroska")):
		m.ext = "mkv"
	case len(data) >= 16 && string(data[4:8]) == "ftyp" &&
		(string(data[8:11]) == "iso" || string(data[8:11]) == "mp4" || string(data[8:12]) == "M4V "):
		// Keep the spatial audio reader on the same resolved resource as video.
		m.ext = "mp4"
	default:
		cancel()
		return nil, errors.New("unsupported media container")
	}
	m.size = size
	// Reuse the resolved URL. Reopening an add-on redirect for each range
	// can create a different session (or a different file) on each seek.
	m.source = resp.Request.URL.String()
	if tag := resp.Header.Get("ETag"); len(tag) > 1 && tag[0] == '"' {
		m.etag = tag
	}
	head := &mediaBlock{data: data, ready: make(chan struct{})}
	close(head.ready)
	m.pages[0] = head
	return m, nil
}

func (m *mediaFile) fetch(first int64, blocks []*mediaBlock) {
	var err error
	defer func() {
		if err == nil {
			return
		}
		m.mu.Lock()
		defer m.mu.Unlock()
		for i, b := range blocks {
			if b == nil {
				continue
			}
			b.err = err
			close(b.ready)
			if m.pages[first+int64(i)] == b {
				delete(m.pages, first+int64(i))
			}
		}
		m.order = slices.DeleteFunc(m.order, func(n int64) bool { return m.pages[n] == nil })
	}()
	select {
	case m.workers <- struct{}{}:
		defer func() { <-m.workers }()
	case <-m.ctx.Done():
		err = m.ctx.Err()
		return
	}
	lastPage := first + int64(len(blocks)) - 1
	last := min(m.size-1, lastPage*mediaPage+(mediaPage-1))
	for i, b := range blocks {
		offset := (first + int64(i)) * mediaPage
		b.data = make([]byte, min(mediaPage, m.size-offset))
	}
	// Retry only the missing suffix after an interrupted response.
	i := 0
	for attempt := 0; attempt < 2; attempt++ {
		var resp *http.Response
		resp, _, err = m.request((first+int64(i))*mediaPage, last)
		if err == nil {
			for ; i < len(blocks); i++ {
				if _, err = io.ReadFull(resp.Body, blocks[i].data); err != nil {
					break
				}
				close(blocks[i].ready)
				blocks[i] = nil
			}
			resp.Body.Close()
		}
		if err == nil || m.ctx.Err() != nil {
			return
		}
	}
}

func (m *mediaFile) page(index int64) *mediaBlock {
	m.mu.Lock()
	defer m.mu.Unlock()
	if b := m.pages[index]; b != nil {
		// Start the following range halfway through sequential playback.
		// An isolated seek to the index never triggers another batch.
		if b.next != 0 && m.pages[b.next] == nil {
			m.schedule(b.next)
			b.next = 0
		}
		return b
	}
	return m.schedule(index)
}

// Called with m.mu held. Publish the entire range before starting the GET.
func (m *mediaFile) schedule(index int64) *mediaBlock {
	var batch []*mediaBlock
	for n := index; n < index+mediaBatch && n <= (m.size-1)/mediaPage && m.pages[n] == nil; n++ {
		b := &mediaBlock{ready: make(chan struct{})}
		batch = append(batch, b)
		m.pages[n] = b
		m.order = append(m.order, n)
	}
	if len(batch) == mediaBatch && index+mediaBatch <= (m.size-1)/mediaPage {
		batch[mediaBatch/2].next = index + mediaBatch
	}
	for len(m.order) > mediaPages {
		delete(m.pages, m.order[0])
		m.order = m.order[1:]
	}
	go m.fetch(index, batch)
	return m.pages[index]
}

type mediaReader struct {
	file *mediaFile
	ctx  context.Context
}

func (r mediaReader) ReadAt(p []byte, off int64) (int, error) {
	if off < 0 {
		return 0, errors.New("negative media offset")
	}
	n := 0
	for len(p) > 0 {
		if off >= r.file.size {
			return n, io.EOF
		}
		b := r.file.page(off / mediaPage)
		select {
		case <-r.ctx.Done():
			return n, r.ctx.Err()
		case <-r.file.ctx.Done():
			return n, r.file.ctx.Err()
		case <-b.ready:
		}
		if b.err != nil {
			return n, b.err
		}
		got := copy(p, b.data[off%mediaPage:])
		p = p[got:]
		off += int64(got)
		n += got
	}
	return n, nil
}

func (m *mediaFile) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if m.ext == "mp4" {
		w.Header().Set("Content-Type", "video/mp4")
	} else {
		w.Header().Set("Content-Type", "video/x-matroska")
	}
	reader := io.NewSectionReader(mediaReader{m, r.Context()}, 0, m.size)
	http.ServeContent(w, r, "movie."+m.ext, time.Time{}, reader)
}
