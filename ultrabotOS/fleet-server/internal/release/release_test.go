package release

import (
	"bytes"
	"encoding/base64"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

type m = map[string]any

func svc(name string, critical bool, deps ...string) m {
	return m{"name": name, "exec": "bin/" + name, "args": []string{}, "depends_on": append([]string{}, deps...), "critical": critical,
		"health":  m{"interval_ms": 500, "timeout_ms": 1000, "failures": 3, "start_grace_ms": 5000},
		"restart": m{"max_restarts": 5, "window_ms": 60000, "backoff_initial_ms": 250, "backoff_max_ms": 8000}, "limits": m{"memory_mb": 128, "nofile": 256}}
}

func doc(change func(m)) []byte {
	d := m{"schema": 1, "name": "ultrabot-stack", "version": "1.2.3", "arch": "x86_64", "profiles": []string{"ultrabot-virtual"}, "min_agent_version": "0.1.0",
		"created_at": "2026-01-01T00:00:00Z", "notes": "", "artifact": m{"sha256": strings.Repeat("ab", 32), "size": 10},
		"services": []any{svc("a", true), svc("b", false, "a")}}
	if change != nil {
		change(d)
	}
	b, _ := json.Marshal(d)
	return b
}

func TestParse(t *testing.T) {
	if _, err := Parse(doc(nil)); err != nil {
		t.Fatal(err)
	}
	first := func(d m) m { return d["services"].([]any)[0].(m) }
	for name, raw := range map[string][]byte{
		"not JSON": []byte("x"), "empty": nil, "two documents": append(doc(nil), doc(nil)...), "array": []byte("[]"),
		"schema":          doc(func(d m) { d["schema"] = 2 }),
		"unknown field":   doc(func(d m) { d["extra"] = 1 }),
		"unknown nested":  doc(func(d m) { first(d)["user"] = "root" }),
		"version":         doc(func(d m) { d["version"] = "1.2.3-beta" }),
		"leading zero":    doc(func(d m) { d["version"] = "01.2.3" }),
		"name":            doc(func(d m) { d["name"] = "../x" }),
		"checksum":        doc(func(d m) { d["artifact"] = m{"sha256": "XY", "size": 1} }),
		"no size":         doc(func(d m) { d["artifact"] = m{"sha256": strings.Repeat("ab", 32), "size": 0} }),
		"no services":     doc(func(d m) { d["services"] = []any{} }),
		"no critical":     doc(func(d m) { first(d)["critical"] = false }),
		"same name twice": doc(func(d m) { d["services"] = []any{svc("a", true), svc("a", true)} }),
		"service name":    doc(func(d m) { first(d)["name"] = "a b" }),
		"absolute exec":   doc(func(d m) { first(d)["exec"] = "/bin/sh" }),
		"escaping exec":   doc(func(d m) { first(d)["exec"] = "bin/../../sh" }),
		"unknown dep":     doc(func(d m) { first(d)["depends_on"] = []string{"zzz"} }),
		"self dep":        doc(func(d m) { first(d)["depends_on"] = []string{"a"} }),
		"cycle":           doc(func(d m) { first(d)["depends_on"] = []string{"b"} }),
		"interval":        doc(func(d m) { first(d)["health"].(m)["interval_ms"] = 0 }),
		"memory":          doc(func(d m) { first(d)["limits"].(m)["memory_mb"] = -1 }),
	} {
		if _, err := Parse(raw); err == nil {
			t.Errorf("%s was accepted", name)
		}
	}
}

func TestCompareVersions(t *testing.T) {
	for _, c := range []struct {
		a, b string
		want int
	}{{"1.0.0", "1.0.0", 0}, {"1.9.0", "1.10.0", -1}, {"2.0.0", "1.99.99", 1}} {
		if got := CompareVersions(c.a, c.b); got != c.want {
			t.Errorf("%s and %s: %d", c.a, c.b, got)
		}
	}
}

func TestPackSignVerify(t *testing.T) {
	dir := t.TempDir()
	src := filepath.Join(dir, "src")
	os.MkdirAll(filepath.Join(src, "bin"), 0o755)
	for _, n := range []string{"a", "b"} {
		os.WriteFile(filepath.Join(src, "bin", n), []byte("program "+n), 0o755)
	}
	id, keyFile, _, err := GenerateKey(filepath.Join(dir, "keys"))
	if err != nil {
		t.Fatal(err)
	}
	if st, _ := os.Stat(keyFile); st.Mode().Perm() != 0o600 {
		t.Errorf("private key has mode %v", st.Mode())
	}
	key, err := ReadPrivateKey(keyFile)
	if err != nil {
		t.Fatal(err)
	}
	in := doc(func(d m) { delete(d, "artifact") })
	read := func(out, name string) []byte {
		b, err := os.ReadFile(filepath.Join(dir, out, name))
		if err != nil {
			t.Fatal(err)
		}
		return b
	}
	if _, err := Pack(src, in, key, filepath.Join(dir, "one")); err != nil {
		t.Fatal(err)
	}
	// Other times and other permissions of the owner must not change a byte.
	os.Chtimes(filepath.Join(src, "bin", "a"), time.Now(), time.Now().Add(-time.Hour))
	os.Chmod(filepath.Join(src, "bin", "b"), 0o700)
	if _, err := Pack(src, in, key, filepath.Join(dir, "two")); err != nil {
		t.Fatal(err)
	}
	for _, f := range []string{"manifest.json", "manifest.sig", "artifact.tar.gz"} {
		if !bytes.Equal(read("one", f), read("two", f)) {
			t.Errorf("%s differs between two runs", f)
		}
	}
	keys, err := LoadTrustedKeys(filepath.Join(dir, "keys"))
	if err != nil {
		t.Fatal(err)
	}
	man := read("one", "manifest.json")
	sig, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(read("one", "manifest.sig"))))
	if err != nil {
		t.Fatal(err)
	}
	if got, err := keys.Verify(man, sig, ""); err != nil || got != id {
		t.Errorf("verify: %q %v", got, err)
	}
	if _, err := keys.Verify(append(man, ' '), sig, ""); !errors.Is(err, ErrSignature) {
		t.Errorf("changed manifest: %v", err)
	}
	if _, err := keys.Verify(man, sig, "0123456789abcdef"); !errors.Is(err, ErrUnknownKey) {
		t.Errorf("unknown key: %v", err)
	}
	if _, err := (TrustedKeys{}).Verify(man, sig, ""); err == nil {
		t.Error("accepted without any trusted key")
	}
	parsed, err := Parse(man)
	if err != nil {
		t.Fatal(err)
	}
	file := filepath.Join(dir, "one", "artifact.tar.gz")
	if err := CheckArtifact(file, parsed); err != nil {
		t.Error(err)
	}
	raw := read("one", "artifact.tar.gz")
	raw[len(raw)/2] ^= 1
	os.WriteFile(file, raw, 0o600)
	if err := CheckArtifact(file, parsed); !errors.Is(err, ErrChecksum) {
		t.Errorf("changed artifact: %v", err)
	}

	os.Remove(filepath.Join(src, "bin", "b"))
	if _, err := Pack(src, in, key, filepath.Join(dir, "three")); err == nil {
		t.Error("packed a release without one of its programs")
	}
	os.Symlink("/bin/sh", filepath.Join(src, "bin", "b"))
	if _, err := Pack(src, in, key, filepath.Join(dir, "four")); err == nil {
		t.Error("packed a symbolic link")
	}
}

// TestSharedLimits uses the cases that edge-agent/tests/crypto_manifest_test.cpp uses too.
func TestSharedLimits(t *testing.T) {
	raw, err := os.ReadFile("../../../communication/manifest-limits.json")
	if err != nil {
		t.Fatal(err)
	}
	var shared struct {
		Base  json.RawMessage
		Cases []struct {
			At            string
			Value         any
			Remove        bool
			Server, Robot bool
		}
	}
	if err := json.Unmarshal(raw, &shared); err != nil {
		t.Fatal(err)
	}
	if _, err := Parse(shared.Base); err != nil {
		t.Fatalf("base: %v", err)
	}
	if len(shared.Cases) < 50 {
		t.Fatalf("only %d cases", len(shared.Cases))
	}
	for _, c := range shared.Cases {
		var d any
		if err := json.Unmarshal(shared.Base, &d); err != nil {
			t.Fatal(err)
		}
		keys := strings.Split(c.At, "/")[1:]
		at := d
		for _, k := range keys[:len(keys)-1] {
			if list, ok := at.([]any); ok {
				i, err := strconv.Atoi(k)
				if err != nil {
					t.Fatal(err)
				}
				at = list[i]
			} else {
				at = at.(m)[k]
			}
		}
		last := keys[len(keys)-1]
		if _, ok := at.(m)[last]; !ok {
			t.Fatalf("%s is not in the base", c.At)
		}
		if at.(m)[last] = c.Value; c.Remove {
			delete(at.(m), last)
		}
		changed, _ := json.Marshal(d)
		_, err := Parse(changed)
		if (err == nil) != c.Server {
			t.Errorf("%s = %.60v: accepted %v, want %v (%v)", c.At, c.Value, err == nil, c.Server, err)
		}
		if c.Server && !c.Robot {
			t.Errorf("%s = %.60v: the server accepts what a robot refuses", c.At, c.Value)
		}
	}
}
