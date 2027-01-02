package main

import (
	"crypto/rand"
	_ "embed"
	"encoding/hex"
	"encoding/json"
	"io"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"sync"
)

//go:embed index.html
var page string

func key() string {
	b := make([]byte, 20)
	if _, e := rand.Read(b); e != nil {
		panic(e)
	}
	return hex.EncodeToString(b)
}

var mu sync.Mutex
var paths = map[string]string{}
var dir, db string

func main() {
	exe, _ := os.Executable()
	dir = filepath.Dir(exe)
	conf, e := os.UserConfigDir()
	if e != nil {
		alert(e.Error())
		return
	}
	db = filepath.Join(conf, "PrismaCinema")
	if e = os.MkdirAll(db, 0700); e != nil {
		alert(e.Error())
		return
	}
	if f, e := os.OpenFile(filepath.Join(db, "player.log"), os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0600); e == nil {
		log.SetOutput(f)
	}
	data, _ := os.ReadFile(filepath.Join(db, "files.json"))
	json.Unmarshal(data, &paths)
	if paths == nil {
		paths = map[string]string{}
	}
	l, e := net.Listen("tcp4", "127.0.0.1:0")
	if e != nil {
		alert(e.Error())
		return
	}
	host := l.Addr().String()
	prefix := "/" + key() + "/"
	base := "http://" + host
	media := &mediaSessions{}
	h := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Host != host || !strings.HasPrefix(r.URL.Path, prefix) || (r.Header.Get("Origin") != "" && r.Header.Get("Origin") != base) {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Referrer-Policy", "no-referrer")
		w.Header().Set("Cache-Control", "no-store")
		w.Header().Set("X-Frame-Options", "DENY")
		w.Header().Set("Content-Security-Policy", "default-src 'self'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; img-src https: data:; media-src 'self' https: blob:; connect-src 'self' https:; base-uri 'none'; object-src 'none'")
		op := strings.TrimPrefix(r.URL.Path, prefix)
		if strings.HasPrefix(op, "media/") {
			media.serve(strings.TrimPrefix(op, "media/"), w, r)
			return
		}
		if op == "" {
			w.Header().Set("Content-Type", "text/html; charset=utf-8")
			io.WriteString(w, page)
			return
		}
		if r.Method != "POST" {
			http.Error(w, "Método inválido", 405)
			return
		}
		serve(op, w, r)
	})
	go func() {
		if err := launch(base + prefix); err != nil {
			alert(err.Error())
		}
		l.Close()
	}()
	http.Serve(l, h)
}
func save(name string, b []byte) error {
	f, e := os.CreateTemp(db, "writing")
	if e != nil {
		return e
	}
	defer os.Remove(f.Name())
	_, e = f.Write(b)
	ec := f.Close()
	if e != nil {
		return e
	}
	if ec != nil {
		return ec
	}
	return os.Rename(f.Name(), filepath.Join(db, name))
}
func serve(op string, w http.ResponseWriter, r *http.Request) {
	fail := func(s string) { http.Error(w, s, 400) }
	q := r.URL.Query()
	id := q.Get("id")
	mu.Lock()
	p := paths[id]
	mu.Unlock()
	switch op {
	case "folder":
		source, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 32768))
		req, parseErr := http.NewRequestWithContext(r.Context(), "GET", string(source), nil)
		if err != nil || parseErr != nil || req.URL.Scheme != "https" || req.URL.Hostname() == "" || req.URL.User != nil {
			fail("Endereço inválido.")
			return
		}
		req.Header.Set("Range", "bytes=0-2097151")
		resp, err := mediaClient.Do(req)
		if err != nil {
			fail("Não foi possível consultar a pasta.")
			return
		}
		defer resp.Body.Close()
		if resp.StatusCode != 200 && resp.StatusCode != 206 {
			fail("Fonte indisponível. Confira se o provedor já liberou os episódios.")
			return
		}
		kind := strings.ToLower(resp.Header.Get("Content-Type"))
		if !strings.Contains(kind, "html") && !strings.Contains(kind, "json") && !strings.HasPrefix(kind, "text/plain") {
			io.WriteString(w, "null")
			return
		}
		const limit = 2 << 20
		body, err := io.ReadAll(io.LimitReader(resp.Body, limit+1))
		if err != nil || len(body) >= limit {
			fail("Não foi possível ler a lista completa da pasta.")
			return
		}
		w.Header().Set("Content-Type", "application/json")
		json.NewEncoder(w).Encode(map[string]string{"base": resp.Request.URL.String(), "body": string(body)})
	case "ping":
		return
	case "state":
		mu.Lock()
		defer mu.Unlock()
		b, _ := os.ReadFile(filepath.Join(db, "state.json"))
		if !json.Valid(b) {
			b = []byte("{}")
		}
		json.NewEncoder(w).Encode(map[string]any{"data": json.RawMessage(b)})
		return
	case "save":
		b, e := io.ReadAll(http.MaxBytesReader(w, r.Body, 8<<20))
		if e != nil || !json.Valid(b) {
			fail("Biblioteca inválida ou cheia")
			return
		}
		mu.Lock()
		defer mu.Unlock()
		if e = save("state.json", b); e != nil {
			fail(e.Error())
		}
		return
	case "open":
		p = pick()
		if p == "" {
			io.WriteString(w, "null")
			return
		}
		mu.Lock()
		defer mu.Unlock()
		id = key()
		for k, v := range paths {
			if v == p {
				id = k
			}
		}
		paths[id] = p
		b, _ := json.Marshal(paths)
		if e := save("files.json", b); e != nil {
			fail(e.Error())
			return
		}
		json.NewEncoder(w).Encode(map[string]string{"id": id, "name": filepath.Base(p)})
		return
	case "resolve":
		if p == "" {
			fail("Abra o arquivo novamente.")
			return
		}
		if i, err := os.Stat(p); err != nil || !i.Mode().IsRegular() {
			fail("Arquivo indisponível.")
			return
		}
		io.WriteString(w, p)
	default:
		http.NotFound(w, r)
	}
}
