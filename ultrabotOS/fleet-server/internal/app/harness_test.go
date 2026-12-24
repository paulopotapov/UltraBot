package app_test

import (
	"bytes"
	"context"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"encoding/json"
	"encoding/pem"
	"fmt"
	"io"
	"log/slog"
	"math/big"
	"mime/multipart"
	"net"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/jackc/pgx/v5"

	"ultrabotos/fleet-server/internal/app"
	"ultrabotos/fleet-server/internal/fakeagent"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

func TestMain(m *testing.M) {
	level := slog.LevelError + 4
	if os.Getenv("UBOS_TEST_LOG") != "" {
		level = slog.LevelDebug
	}
	slog.SetDefault(slog.New(slog.NewTextHandler(os.Stderr, &slog.HandlerOptions{Level: level})))
	os.Exit(m.Run())
}

type env struct {
	t      *testing.T
	ctx    context.Context
	cfg    app.Config
	app    *app.App
	cancel context.CancelFunc
	ended  chan error
	dir    string
	roots  *x509.CertPool
	caCert *x509.Certificate // device CA
	caKey  *ecdsa.PrivateKey
	keys   release.TrustedKeys
	priv   ed25519.PrivateKey
	tokens map[string]string
	noise  int // incompressible bytes in each release
}

const password = "correct horse battery"

func must(t testing.TB, err error) {
	t.Helper()
	if err != nil {
		t.Fatal(err)
	}
}

func makeCA(t *testing.T, name string) (*x509.Certificate, *ecdsa.PrivateKey) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	must(t, err)
	tpl := &x509.Certificate{SerialNumber: big.NewInt(1), Subject: pkix.Name{CommonName: name}, NotBefore: time.Now().Add(-time.Hour), NotAfter: time.Now().Add(90 * 24 * time.Hour),
		IsCA: true, BasicConstraintsValid: true, KeyUsage: x509.KeyUsageCertSign}
	der, err := x509.CreateCertificate(rand.Reader, tpl, tpl, key.Public(), key)
	must(t, err)
	cert, err := x509.ParseCertificate(der)
	must(t, err)
	return cert, key
}

func signLeaf(t *testing.T, ca *x509.Certificate, caKey *ecdsa.PrivateKey, cn string, usage x509.ExtKeyUsage) (*ecdsa.PrivateKey, []byte) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	must(t, err)
	der, err := x509.CreateCertificate(rand.Reader, &x509.Certificate{SerialNumber: big.NewInt(time.Now().UnixNano()), Subject: pkix.Name{CommonName: cn},
		NotBefore: time.Now().Add(-time.Hour), NotAfter: time.Now().Add(90 * 24 * time.Hour), KeyUsage: x509.KeyUsageDigitalSignature, ExtKeyUsage: []x509.ExtKeyUsage{usage},
		DNSNames: []string{"localhost"}, IPAddresses: []net.IP{net.IPv4(127, 0, 0, 1)}}, ca, key.Public(), caKey)
	must(t, err)
	return key, der
}

func writePEM(t *testing.T, file, typ string, der []byte) string {
	must(t, os.WriteFile(file, pem.EncodeToMemory(&pem.Block{Type: typ, Bytes: der}), 0o600))
	return file
}

func keyDER(t *testing.T, k *ecdsa.PrivateKey) []byte {
	der, err := x509.MarshalECPrivateKey(k)
	must(t, err)
	return der
}

// newEnv prepares a private database, certificates and a running server with short intervals.
func newEnv(t *testing.T, adjust ...func(*app.Config)) *env {
	t.Helper()
	base := os.Getenv("UBOS_TEST_DB_URL")
	if base == "" {
		t.Skip("UBOS_TEST_DB_URL is not set; run ./test.sh")
	}
	ctx := context.Background()
	admin, err := pgx.Connect(ctx, base)
	must(t, err)
	defer admin.Close(ctx)
	name := "ubt_" + strings.ReplaceAll(store.NewID(), "-", "")
	_, err = admin.Exec(ctx, "CREATE DATABASE "+name)
	must(t, err)
	u, err := url.Parse(base)
	must(t, err)
	u.Path = "/" + name

	dir := t.TempDir()
	e := &env{t: t, ctx: ctx, dir: dir, roots: x509.NewCertPool(), tokens: map[string]string{}, noise: 200 << 10}
	webCA, webKey := makeCA(t, "web")
	e.roots.AddCert(webCA)
	e.caCert, e.caKey = makeCA(t, "devices")
	leafKey, leaf := signLeaf(t, webCA, webKey, "localhost", x509.ExtKeyUsageServerAuth)
	_, _, _, err = release.GenerateKey(filepath.Join(dir, "keys"))
	must(t, err)
	e.priv, err = release.ReadPrivateKey(filepath.Join(dir, "keys", "signing.key"))
	must(t, err)
	e.keys, err = release.LoadTrustedKeys(filepath.Join(dir, "keys"))
	must(t, err)
	pw := filepath.Join(dir, "password")
	must(t, os.WriteFile(pw, []byte(password+"\n"), 0o600))
	writePEM(t, filepath.Join(dir, "web-ca.crt"), "CERTIFICATE", webCA.Raw)

	c := app.Defaults(filepath.Join(dir, "data"))
	must(t, os.MkdirAll(c.DataDir, 0o700))
	c.DBURL = u.String()
	c.DeviceCACert, c.DeviceCAKey = writePEM(t, filepath.Join(dir, "dca.crt"), "CERTIFICATE", e.caCert.Raw), writePEM(t, filepath.Join(dir, "dca.key"), "EC PRIVATE KEY", keyDER(t, e.caKey))
	c.TLSCert, c.TLSKey = writePEM(t, filepath.Join(dir, "srv.crt"), "CERTIFICATE", leaf), writePEM(t, filepath.Join(dir, "srv.key"), "EC PRIVATE KEY", keyDER(t, leafKey))
	c.TrustedKeysDir = filepath.Join(dir, "keys")
	c.PasswordFiles = map[string]string{"admin": pw, "operator": pw, "viewer": pw}
	c.HTTPAddr, c.EnrollAddr, c.FleetAddr, c.MetricsAddr = "127.0.0.1:0", "127.0.0.1:0", "127.0.0.1:0", "127.0.0.1:0"
	c.Fleet.Heartbeat, c.Fleet.Telemetry, c.Fleet.Resend = 100*time.Millisecond, 100*time.Millisecond, 400*time.Millisecond
	c.Fleet.StreamGrace, c.Fleet.SweepInterval, c.Fleet.EnrollPerIP = 400*time.Millisecond, 50*time.Millisecond, 1000
	c.Fleet.Reconnect = 100 * time.Millisecond
	c.Deploy.Tick, c.Deploy.TransferTime, c.Deploy.ResultGrace = 50*time.Millisecond, 4*time.Second, 500*time.Millisecond
	c.Deploy.CommandTTL, c.Deploy.Pause = time.Second, time.Second
	c.Lab.Tick, c.Lab.CommandTTL, c.Lab.RecoveryDeadline, c.Lab.DeployDeadline = 50*time.Millisecond, 2*time.Second, 2*time.Second, 6*time.Second
	c.Lab.HealthTimeout, c.Lab.MinSustained = time.Second, 500*time.Millisecond
	c.Alerts.Tick = 100 * time.Millisecond
	for _, f := range adjust {
		f(&c)
	}
	e.cfg = c
	e.start()
	t.Cleanup(e.stop)
	return e
}

func (e *env) start() {
	e.t.Helper()
	ctx, cancel := context.WithCancel(e.ctx)
	var a *app.App
	var err error
	// The addresses of the previous run may need a moment to become free.
	for i := 0; i < 50; i++ {
		if a, err = app.New(ctx, e.cfg); err == nil || !strings.Contains(err.Error(), "address already in use") {
			break
		}
		time.Sleep(50 * time.Millisecond)
	}
	must(e.t, err)
	e.app, e.cancel, e.ended = a, cancel, make(chan error, 1)
	e.cfg.HTTPAddr, e.cfg.EnrollAddr, e.cfg.FleetAddr, e.cfg.MetricsAddr = a.HTTPAddr, a.EnrollAddr, a.FleetAddr, a.MetricsAddr
	ended := e.ended
	go func() { ended <- a.Run(ctx) }()
}

func (e *env) stop() {
	if e.cancel != nil {
		e.cancel()
		<-e.ended
		e.cancel = nil
	}
}

func (e *env) restart() { e.t.Helper(); e.stop(); e.start() }

func (e *env) http() *http.Client {
	return &http.Client{Transport: &http.Transport{TLSClientConfig: &tls.Config{RootCAs: e.roots, ServerName: "localhost"}, DisableKeepAlives: true}, Timeout: 20 * time.Second}
}

func (e *env) url(path string) string { return "https://" + e.cfg.HTTPAddr + "/api/v1" + path }

func (e *env) raw(method, path string, h map[string]string, body io.Reader) *http.Response {
	e.t.Helper()
	req, err := http.NewRequest(method, e.url(path), body)
	must(e.t, err)
	for k, v := range h {
		req.Header.Set(k, v)
	}
	res, err := e.http().Do(req)
	must(e.t, err)
	return res
}

func (e *env) token(role string) string {
	e.t.Helper()
	if e.tokens[role] == "" {
		res := e.raw("POST", "/auth/token", nil, strings.NewReader(fmt.Sprintf(`{"username":%q,"password":%q}`, role, password)))
		defer res.Body.Close()
		var t struct{ Token string }
		must(e.t, json.NewDecoder(res.Body).Decode(&t))
		if t.Token == "" {
			e.t.Fatalf("no token for %s: %d", role, res.StatusCode)
		}
		e.tokens[role] = t.Token
	}
	return e.tokens[role]
}

type M = map[string]any

// call sends a request as a role and returns the status and the decoded answer.
func (e *env) call(role, method, path string, body any) (int, M) {
	e.t.Helper()
	var r io.Reader
	if body != nil {
		b, err := json.Marshal(body)
		must(e.t, err)
		r = bytes.NewReader(b)
	}
	res := e.raw(method, path, map[string]string{"Authorization": "Bearer " + e.token(role)}, r)
	defer res.Body.Close()
	out := M{}
	raw, err := io.ReadAll(res.Body)
	must(e.t, err)
	if len(raw) > 0 {
		if err := json.Unmarshal(raw, &out); err != nil {
			e.t.Fatalf("%s %s: %d %q", method, path, res.StatusCode, raw)
		}
	}
	return res.StatusCode, out
}

// ok is call for requests that must succeed.
func (e *env) ok(method, path string, body any) M {
	e.t.Helper()
	code, out := e.call("admin", method, path, body)
	if code >= 300 {
		e.t.Fatalf("%s %s: %d %v", method, path, code, out)
	}
	return out
}

func code(m M) string {
	if x, ok := m["error"].(map[string]any); ok {
		return x["code"].(string)
	}
	return ""
}

func (e *env) refused(role, method, path string, body any, status int, want string) {
	e.t.Helper()
	if got, out := e.call(role, method, path, body); got != status || code(out) != want {
		e.t.Fatalf("%s %s: got %d %v, want %d %s", method, path, got, out, status, want)
	}
}

func service(name string, critical bool, deps ...string) M {
	if deps == nil {
		deps = []string{}
	}
	return M{"name": name, "exec": "bin/" + name, "args": []string{}, "depends_on": deps, "critical": critical,
		"health":  M{"interval_ms": 500, "timeout_ms": 1000, "failures": 3, "start_grace_ms": 5000},
		"restart": M{"max_restarts": 5, "window_ms": 60000, "backoff_initial_ms": 250, "backoff_max_ms": 8000}, "limits": M{"memory_mb": 128, "nofile": 256}}
}

func manifestIn(version, notes string) []byte {
	b, _ := json.Marshal(M{"schema": 1, "name": "ultrabot-stack", "version": version, "arch": "x86_64", "profiles": []string{"ultrabot-virtual"},
		"min_agent_version": "0.1.0", "created_at": "2026-01-01T00:00:00Z", "notes": notes,
		"services": []M{service("sensor-sim", true), service("nav-core", true, "sensor-sim"), service("motion-mock", false, "nav-core")}})
	return b
}

// pack builds a signed release of about 200 KiB, which is several chunks.
func (e *env) pack(version, notes string) string {
	e.t.Helper()
	src, out := filepath.Join(e.dir, "src-"+version), filepath.Join(e.dir, "rel-"+version)
	must(e.t, os.MkdirAll(filepath.Join(src, "bin"), 0o755))
	for _, s := range []string{"sensor-sim", "nav-core", "motion-mock"} {
		must(e.t, os.WriteFile(filepath.Join(src, "bin", s), []byte("#!/bin/sh\n# "+version+"\n"), 0o755))
	}
	noise := make([]byte, e.noise)
	rand.Read(noise)
	must(e.t, os.WriteFile(filepath.Join(src, "data"), noise, 0o644))
	_, err := release.Pack(src, manifestIn(version, notes), e.priv, out)
	must(e.t, err)
	return out
}

func (e *env) uploadParts(parts map[string][]byte) (int, M) {
	e.t.Helper()
	var buf bytes.Buffer
	mw := multipart.NewWriter(&buf)
	for _, name := range []string{"key_id", "manifest", "signature", "artifact"} {
		if b, ok := parts[name]; ok {
			w, err := mw.CreateFormFile(name, name)
			must(e.t, err)
			w.Write(b)
		}
	}
	mw.Close()
	res := e.raw("POST", "/releases", map[string]string{"Authorization": "Bearer " + e.token("admin"), "Content-Type": mw.FormDataContentType()}, &buf)
	defer res.Body.Close()
	out := M{}
	must(e.t, json.NewDecoder(res.Body).Decode(&out))
	return res.StatusCode, out
}

func readParts(t *testing.T, dir string) map[string][]byte {
	out := map[string][]byte{}
	for part, file := range map[string]string{"manifest": "manifest.json", "signature": "manifest.sig", "artifact": "artifact.tar.gz"} {
		b, err := os.ReadFile(filepath.Join(dir, file))
		must(t, err)
		out[part] = b
	}
	return out
}

func (e *env) sign(manifest []byte) []byte {
	return []byte(base64.StdEncoding.EncodeToString(ed25519.Sign(e.priv, manifest)))
}

func (e *env) release(version, notes string) {
	e.t.Helper()
	if c, out := e.uploadParts(readParts(e.t, e.pack(version, notes))); c != 201 {
		e.t.Fatalf("upload %s: %d %v", version, c, out)
	}
}

func (e *env) enrollToken(id string, virtual bool, ttl int) string {
	e.t.Helper()
	return e.ok("POST", "/enrollment-tokens", M{"device_id": id, "virtual": virtual, "ttl_s": ttl})["token"].(string)
}

func (e *env) newAgent(id string, virtual bool, version string) *fakeagent.Agent {
	return fakeagent.New(fakeagent.Options{ID: id, EnrollAddr: e.cfg.EnrollAddr, FleetAddr: e.cfg.FleetAddr, Roots: e.roots, Keys: e.keys, Virtual: virtual, Version: version})
}

func (e *env) enroll(id string, virtual bool, version string) *fakeagent.Agent {
	e.t.Helper()
	a := e.newAgent(id, virtual, version)
	must(e.t, a.Enroll(e.ctx, e.enrollToken(id, virtual, 60)))
	return a
}

// device enrolls and starts a healthy device.
func (e *env) device(id, version string) *fakeagent.Agent {
	e.t.Helper()
	a := e.enroll(id, true, version)
	a.Start()
	e.t.Cleanup(a.Stop)
	e.wait(5*time.Second, id+" online and measured", func() bool {
		d := e.ok("GET", "/devices/"+id, nil)
		return d["status"] == "online" && (version == "" || d["health"] == "healthy") && d["rtt_ms"] != nil && len(d["telemetry"].(M)) > 0
	})
	return a
}

func (e *env) fleet(n int, version string) []*fakeagent.Agent {
	e.t.Helper()
	var out []*fakeagent.Agent
	for i := 1; i <= n; i++ {
		out = append(out, e.device(fmt.Sprintf("ubot-%03d", i), version))
	}
	return out
}

func (e *env) wait(limit time.Duration, what string, ok func() bool) {
	e.t.Helper()
	deadline := time.Now().Add(limit)
	for !ok() {
		if time.Now().After(deadline) {
			e.t.Fatalf("timed out waiting for: %s", what)
		}
		time.Sleep(20 * time.Millisecond)
	}
}

func (e *env) state(kind, id string) string {
	e.t.Helper()
	return e.ok("GET", "/"+kind+"/"+id, nil)["state"].(string)
}

func ended(s string) bool {
	return s != "running" && s != "paused" && s != "rolling_back" && s != "scheduled"
}

func (e *env) settled(kind, id string) M {
	e.t.Helper()
	e.wait(20*time.Second, kind+" to end", func() bool { return ended(e.state(kind, id)) })
	return e.ok("GET", "/"+kind+"/"+id, nil)
}

func targets(d M) map[string]M {
	out := map[string]M{}
	for _, t := range d["targets"].([]any) {
		out[t.(M)["device_id"].(string)] = t.(M)
	}
	return out
}

func (e *env) count(sql string, args ...any) int {
	e.t.Helper()
	var n int
	must(e.t, e.app.Store.QueryRow(e.ctx, sql, args...).Scan(&n))
	return n
}
