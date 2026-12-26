package main

import (
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestResolveOnlySelectedFiles(t *testing.T) {
	path := filepath.Join(t.TempDir(), "vídeo #1.mkv")
	if e := os.WriteFile(path, []byte("test"), 0600); e != nil {
		t.Fatal(e)
	}
	id := key()
	paths[id] = path
	defer delete(paths, id)
	for _, tc := range []struct {
		op, id string
		status int
	}{
		{"resolve", id, 200}, {"resolve", "unknown", 400}, {"video", id, 404}, {"native", id, 404}, {"playlist", id, 404}, {"online", id, 404}, {"openwith", id, 404},
	} {
		w := httptest.NewRecorder()
		serve(tc.op, w, httptest.NewRequest("POST", "/"+tc.op+"?id="+tc.id, nil))
		if w.Code != tc.status || (w.Code == 200 && w.Body.String() != path) {
			t.Fatal(tc, w.Code, w.Body.String())
		}
	}
}
func TestHistory(t *testing.T) {
	db = t.TempDir()
	for _, s := range []string{`{"history":[]}`, `{"history":[{"name":"Ação"}]}`, "{"} {
		w := httptest.NewRecorder()
		serve("save", w, httptest.NewRequest("POST", "/save", strings.NewReader(s)))
		if (w.Code == 400) != (s == "{") {
			t.Fatal(s, w.Code)
		}
	}
	w := httptest.NewRecorder()
	serve("state", w, httptest.NewRequest("POST", "/state", nil))
	if !strings.Contains(w.Body.String(), "Ação") {
		t.Fatal(w.Body.String())
	}
}
