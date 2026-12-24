package app_test

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials"
	"google.golang.org/grpc/status"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/app"
	"ultrabotos/fleet-server/internal/auth"
	"ultrabotos/fleet-server/internal/fakeagent"
	"ultrabotos/fleet-server/internal/store"
)

func dial(t *testing.T, addr string, c *tls.Config) *grpc.ClientConn {
	conn, err := grpc.NewClient(addr, grpc.WithTransportCredentials(credentials.NewTLS(c)))
	must(t, err)
	t.Cleanup(func() { conn.Close() })
	return conn
}

func TestEnrollment(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	client := pb.NewEnrollmentClient(dial(t, e.cfg.EnrollAddr, &tls.Config{RootCAs: e.roots, ServerName: "localhost"}))
	_, good, err := fakeagent.CSR("ubot-001")
	must(t, err)
	_, other, _ := fakeagent.CSR("ubot-002")
	rsaKey, err := rsa.GenerateKey(rand.Reader, 2048)
	must(t, err)
	rsaCSR, err := x509.CreateCertificateRequest(rand.Reader, &x509.CertificateRequest{Subject: pkix.Name{CommonName: "ubot-001"}}, rsaKey)
	must(t, err)
	p384, _ := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	curveCSR, err := x509.CreateCertificateRequest(rand.Reader, &x509.CertificateRequest{Subject: pkix.Name{CommonName: "ubot-001"}}, p384)
	must(t, err)
	broken := bytes.Clone(good)
	broken[len(broken)-1] ^= 1

	token := e.enrollToken("ubot-001", true, 60)
	expired := e.enrollToken("ubot-001", true, 1)
	time.Sleep(1100 * time.Millisecond)
	try := func(name, id, tok string, csr []byte, want codes.Code) {
		t.Helper()
		_, err := client.Enroll(e.ctx, &pb.EnrollRequest{DeviceId: id, EnrollmentToken: tok, CsrDer: csr})
		if status.Code(err) != want {
			t.Errorf("%s: %v, want %v", name, err, want)
		}
	}
	try("unknown token", "ubot-001", "ubet_nope", good, codes.PermissionDenied)
	try("empty token", "ubot-001", "", good, codes.PermissionDenied)
	try("expired token", "ubot-001", expired, good, codes.PermissionDenied)
	try("token of another device", "ubot-002", token, other, codes.PermissionDenied)
	try("request for another name", "ubot-001", token, other, codes.InvalidArgument)
	try("RSA key", "ubot-001", token, rsaCSR, codes.InvalidArgument)
	try("P-384 key", "ubot-001", token, curveCSR, codes.InvalidArgument)
	try("broken signature", "ubot-001", token, broken, codes.InvalidArgument)
	try("no request", "ubot-001", token, nil, codes.InvalidArgument)
	try("bad id", "../etc", token, good, codes.InvalidArgument)
	if n := e.count(`SELECT count(*) FROM devices`); n != 0 {
		t.Fatalf("refused enrollments left %d devices", n)
	}
	// None of the refusals above may have consumed the token.
	try("valid", "ubot-001", token, good, codes.OK)
	try("second use", "ubot-001", token, good, codes.PermissionDenied)
	if n := e.count(`SELECT count(*) FROM enrollment_tokens WHERE position($1::bytea IN token_hash) > 0`, []byte(token)); n != 0 {
		t.Error("token is stored in clear")
	}
	if n := e.count(`SELECT count(*) FROM audit WHERE action='device.enroll' AND outcome='denied'`); n != 11 {
		t.Errorf("%d refusals audited, want 11", n)
	}
	if n := e.count(`SELECT count(*) FROM audit WHERE action='device.enroll' AND outcome='success'`); n != 1 {
		t.Errorf("%d successes audited, want 1", n)
	}
}

// connectCode opens a stream with a client configuration, sends hello and returns how the server ends or answers it.
func connectCode(t *testing.T, e *env, c *tls.Config) codes.Code {
	t.Helper()
	st, err := pb.NewFleetClient(dial(t, e.cfg.FleetAddr, c)).Connect(e.ctx)
	if err != nil {
		return status.Code(err)
	}
	st.Send(&pb.AgentMessage{Seq: 1, Body: &pb.AgentMessage_Hello{Hello: &pb.Hello{Info: &pb.DeviceInfo{BootId: store.NewID(), StartedAtMs: time.Now().UnixMilli()}}}})
	_, err = st.Recv()
	return status.Code(err)
}

func TestMutualTLS(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	pair := func(key *ecdsa.PrivateKey, der []byte) *tls.Config {
		return &tls.Config{RootCAs: e.roots, ServerName: "localhost", Certificates: []tls.Certificate{{Certificate: [][]byte{der}, PrivateKey: key}}}
	}
	if c := connectCode(t, e, &tls.Config{RootCAs: e.roots, ServerName: "localhost"}); c != codes.Unavailable {
		t.Errorf("no certificate: %v", c)
	}
	foreign, foreignKey := makeCA(t, "devices")
	if c := connectCode(t, e, pair(signLeaf(t, foreign, foreignKey, "ubot-001", x509.ExtKeyUsageClientAuth))); c != codes.Unavailable {
		t.Errorf("foreign CA: %v", c)
	}
	if c := connectCode(t, e, pair(signLeaf(t, e.caCert, e.caKey, "ubot-001", x509.ExtKeyUsageServerAuth))); c != codes.Unavailable {
		t.Errorf("server certificate used as client: %v", c)
	}
	if c := connectCode(t, e, pair(signLeaf(t, e.caCert, e.caKey, "ubot-999", x509.ExtKeyUsageClientAuth))); c != codes.PermissionDenied {
		t.Errorf("unknown device: %v", c)
	}
	if c := connectCode(t, e, pair(signLeaf(t, e.caCert, e.caKey, "ubot-001", x509.ExtKeyUsageClientAuth))); c != codes.PermissionDenied {
		t.Errorf("certificate that is not the enrolled one: %v", c)
	}
	if c := connectCode(t, e, a.TLS()); c != codes.OK {
		t.Errorf("enrolled device: %v", c)
	}
	// Enrolling again replaces the certificate.
	b := e.enroll("ubot-001", true, "")
	if c := connectCode(t, e, a.TLS()); c != codes.PermissionDenied {
		t.Errorf("replaced certificate: %v", c)
	}
	b.Start()
	defer b.Stop()
	e.wait(3*time.Second, "online", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["status"] == "online" })
	e.ok("POST", "/devices/ubot-001/revoke", nil)
	e.wait(3*time.Second, "revoked device to go offline", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["status"] == "offline" })
	if c := connectCode(t, e, b.TLS()); c != codes.PermissionDenied {
		t.Errorf("revoked device: %v", c)
	}
	st, err := pb.NewFleetClient(dial(t, e.cfg.FleetAddr, b.TLS())).FetchArtifact(e.ctx, &pb.FetchArtifactRequest{DeploymentId: store.NewID()})
	must(t, err)
	if _, err := st.Recv(); status.Code(err) != codes.PermissionDenied {
		t.Errorf("artifact for a revoked device: %v", err)
	}
	e.refused("admin", "POST", "/devices/ubot-001/revoke", nil, 409, "wrong_state")
	o := e.ok("GET", "/overview", nil)
	if c := o["devices"].(M); c["revoked"] != 1.0 || c["offline"] != 0.0 || c["total"].(float64) != c["online"].(float64)+c["never"].(float64) {
		t.Errorf("a revoked device is counted in the fleet: %v", c)
	}
	if n := e.count(`SELECT count(*) FROM audit WHERE action='device.connect' AND outcome='denied'`); n < 4 {
		t.Errorf("%d refused connections audited", n)
	}
}

// Every route is tried with every role. The bodies are junk on purpose: a request that passes the role check fails later,
// which is enough to tell the two apart, and nothing destructive happens.
func TestRBACMatrix(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	routes := e.app.API.Routes()
	if len(routes) < 45 {
		t.Fatalf("only %d routes", len(routes))
	}
	denied := 0
	for _, r := range routes {
		path := strings.NewReplacer("{id}", "ubot-404", "{name}", "nothing", "{version}", "9.9.9", "{username}", "nobody").Replace(r.Path)
		if r.Path == "/auth/logout" {
			continue // would end the shared sessions; TestSessions covers it
		}
		for _, role := range []string{"", "viewer", "operator", "admin"} {
			h := map[string]string{}
			if role != "" {
				h["Authorization"] = "Bearer " + e.token(role)
			}
			res := e.raw(r.Method, path, h, strings.NewReader(`{"junk":`))
			body := M{}
			if r.Path != "/stream" || res.StatusCode != 200 {
				json.NewDecoder(res.Body).Decode(&body)
			}
			res.Body.Close()
			got := res.StatusCode
			switch {
			case r.Role == "":
				if got == 403 || got == 401 {
					t.Errorf("%s %s as %q: %d", r.Method, r.Path, role, got)
				}
			case role == "":
				if got != 401 || code(body) != "unauthenticated" {
					t.Errorf("%s %s without a session: %d", r.Method, r.Path, got)
				}
			case !auth.Allows(role, r.Role):
				denied++
				if got != 403 || code(body) != "forbidden" {
					t.Errorf("%s %s as %s: %d, want 403", r.Method, r.Path, role, got)
				}
			default:
				if got == 401 || got == 403 || got >= 500 {
					t.Errorf("%s %s as %s: %d %v", r.Method, r.Path, role, got, body)
				}
			}
		}
	}
	if n := e.count(`SELECT count(*) FROM audit WHERE outcome='denied' AND detail LIKE 'forbidden:%'`); n != denied {
		t.Errorf("%d refusals audited, want %d", n, denied)
	}
	// The required roles themselves, as the contract states them.
	want := map[string]string{"POST /releases": "admin", "POST /enrollment-tokens": "admin", "POST /releases/{version}/quarantine": "admin", "POST /releases/{version}/release": "admin",
		"POST /deployments": "operator", "POST /experiments": "operator", "GET /audit": "operator", "GET /reports/{name}": "operator", "GET /stream": "viewer",
		"PATCH /devices/{id}": "operator", "DELETE /groups/{name}": "operator", "POST /releases/{version}/verify": "viewer", "POST /deployments/{id}/rollback": "operator",
		"POST /devices/{id}/services/{name}/restart": "operator", "GET /devices": "viewer", "GET /overview": "viewer"}
	for _, r := range routes {
		if w, ok := want[r.Method+" "+r.Path]; ok {
			if r.Role != w {
				t.Errorf("%s %s needs %q, want %q", r.Method, r.Path, r.Role, w)
			}
			delete(want, r.Method+" "+r.Path)
		}
	}
	if len(want) > 0 {
		t.Errorf("missing routes: %v", want)
	}
}

func TestSessions(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	login := func(user, pw string) *http.Response {
		b, _ := json.Marshal(M{"username": user, "password": pw})
		return e.raw("POST", "/auth/login", nil, bytes.NewReader(b))
	}
	res := login("operator", password)
	var me struct {
		Username, Role string
		CSRF           string `json:"csrf_token"`
	}
	must(t, json.NewDecoder(res.Body).Decode(&me))
	if len(res.Cookies()) != 1 {
		t.Fatal("no session cookie")
	}
	ck := res.Cookies()[0]
	if ck.Name != "ubos_session" || !ck.HttpOnly || !ck.Secure || ck.SameSite != http.SameSiteStrictMode || me.CSRF == "" || me.Role != "operator" {
		t.Fatalf("cookie %+v, answer %+v", ck, me)
	}
	cookie := "ubos_session=" + ck.Value
	do := func(method, path, csrf string, body string) int {
		h := map[string]string{"Cookie": cookie}
		if csrf != "" {
			h["X-CSRF-Token"] = csrf
		}
		r := e.raw(method, path, h, strings.NewReader(body))
		r.Body.Close()
		return r.StatusCode
	}
	if c := do("GET", "/auth/me", "", ""); c != 200 {
		t.Errorf("me: %d", c)
	}
	if c := do("POST", "/groups", "", `{"name":"lab"}`); c != 403 {
		t.Errorf("without CSRF token: %d", c)
	}
	if c := do("POST", "/groups", "wrong", `{"name":"lab"}`); c != 403 {
		t.Errorf("wrong CSRF token: %d", c)
	}
	if c := do("POST", "/groups", me.CSRF, `{"name":"lab"}`); c != 201 {
		t.Errorf("with CSRF token: %d", c)
	}
	for name, h := range map[string]map[string]string{"cookie as bearer": {"Authorization": "Bearer " + ck.Value}, "bearer as cookie": {"Cookie": "ubos_session=" + e.token("admin")},
		"basic": {"Authorization": "Basic eDp5"}} {
		r := e.raw("GET", "/devices", h, nil)
		r.Body.Close()
		if r.StatusCode != 401 {
			t.Errorf("%s: %d", name, r.StatusCode)
		}
	}
	if n := e.count(`SELECT count(*) FROM sessions WHERE token_hash=$1`, []byte(ck.Value)); n != 0 {
		t.Error("session token is stored in clear")
	}
	if n := e.count(`SELECT count(*) FROM users WHERE password_hash LIKE '$argon2id$%'`); n != 3 {
		t.Errorf("%d argon2id hashes", n)
	}
	if c := do("POST", "/auth/logout", me.CSRF, ""); c != 204 {
		t.Errorf("logout: %d", c)
	}
	if c := do("GET", "/auth/me", "", ""); c != 401 {
		t.Errorf("after logout: %d", c)
	}

	// Users: creation, a changed role ends sessions, a disabled user cannot sign in.
	e.refused("admin", "POST", "/users", M{"username": "eve", "password": "short", "role": "viewer"}, 422, "invalid_field")
	e.ok("POST", "/users", M{"username": "eve", "password": password, "role": "viewer"})
	e.refused("admin", "POST", "/users", M{"username": "eve", "password": password, "role": "viewer"}, 409, "user_exists")
	e.refused("admin", "PATCH", "/users/admin", M{"role": "viewer"}, 409, "own_account")
	old := login("eve", password)
	e.ok("PATCH", "/users/eve", M{"disabled": true})
	r := e.raw("GET", "/auth/me", map[string]string{"Cookie": "ubos_session=" + old.Cookies()[0].Value}, nil)
	if r.StatusCode != 401 || login("eve", password).StatusCode != 401 {
		t.Error("a disabled user still has access")
	}

	// Throttling counts failures only, and only for this user.
	for i := 0; i < 5; i++ {
		if c := login("viewer", "wrong").StatusCode; c != 401 {
			t.Fatalf("attempt %d: %d", i, c)
		}
	}
	if r := login("viewer", password); r.StatusCode != 429 || r.Header.Get("Retry-After") == "" {
		t.Errorf("after five failures: %d", r.StatusCode)
	}
	if c := login("operator", password).StatusCode; c != 200 {
		t.Errorf("another user: %d", c)
	}
	if n := e.count(`SELECT count(*) FROM audit WHERE action='auth.login' AND outcome='denied' AND actor='viewer'`); n != 6 {
		t.Errorf("%d refused logins audited, want 6", n)
	}
}

func TestRequestHardening(t *testing.T) {
	t.Parallel()
	static := t.TempDir()
	must(t, os.MkdirAll(filepath.Join(static, "assets"), 0o755))
	must(t, os.WriteFile(filepath.Join(static, "index.html"), []byte("<!doctype html><title>x</title>"), 0o644))
	must(t, os.WriteFile(filepath.Join(static, "assets", "app-1a2b.js"), []byte("1"), 0o644))
	must(t, os.Symlink("/etc/passwd", filepath.Join(static, "leak.txt")))
	e := newEnv(t, func(c *app.Config) { c.StaticDir = static })
	get := func(path string) (*http.Response, string) {
		res, err := e.http().Get("https://" + e.cfg.HTTPAddr + path)
		must(t, err)
		defer res.Body.Close()
		b, _ := io.ReadAll(res.Body)
		return res, string(b)
	}
	res, body := get("/")
	csp := res.Header.Get("Content-Security-Policy")
	if res.StatusCode != 200 || !strings.Contains(body, "<title>") || !strings.Contains(csp, "script-src 'self';") || !strings.Contains(csp, "frame-ancestors 'none'") {
		t.Errorf("index: %d %q %q", res.StatusCode, body, csp)
	}
	for _, h := range []string{"Strict-Transport-Security", "X-Content-Type-Options", "X-Frame-Options", "Referrer-Policy", "Permissions-Policy"} {
		if res.Header.Get(h) == "" {
			t.Errorf("header %s is missing", h)
		}
	}
	for _, page := range []string{"/deployments/123", "/releases/1.0.0"} {
		if r, b := get(page); r.StatusCode != 200 || !strings.Contains(b, "<title>") {
			t.Errorf("no SPA fallback for %s", page)
		}
	}
	if r, _ := get("/assets/app-1a2b.js"); r.StatusCode != 200 || !strings.Contains(r.Header.Get("Cache-Control"), "immutable") {
		t.Error("asset is not cached")
	}
	for _, p := range []string{"/assets/none.js", "/leak.txt", "/api/v1/nothing"} {
		if r, b := get(p); r.StatusCode != 404 || strings.Contains(b, "root:") {
			t.Errorf("%s: %d", p, r.StatusCode)
		}
	}
	// Without an extension this is a page of the application, but never a file outside the folder.
	if _, b := get("/..%2f..%2f..%2f..%2f..%2fetc%2fpasswd"); strings.Contains(b, "root:") {
		t.Error("path traversal")
	}
	if r, b := get("/healthz"); r.StatusCode != 200 || b != "ok\n" {
		t.Errorf("healthz: %d %q", r.StatusCode, b)
	}
	auth := map[string]string{"Authorization": "Bearer " + e.token("admin")}
	for name, c := range map[string]struct {
		body string
		want int
	}{"too large": {`{"name":"` + strings.Repeat("a", 70<<10) + `"}`, 413}, "unknown field": {`{"name":"a","x":1}`, 400}, "trailing data": {`{"name":"a"}{}`, 400},
		"not JSON": {`name=a`, 400}, "empty": {``, 400}, "bad name": {`{"name":"../x"}`, 422}, "injection": {`{"name":"a'; DROP TABLE users;--"}`, 422}} {
		r := e.raw("POST", "/groups", auth, strings.NewReader(c.body))
		r.Body.Close()
		if r.StatusCode != c.want {
			t.Errorf("%s: %d, want %d", name, r.StatusCode, c.want)
		}
	}
	for _, q := range []string{"/events?limit=0", "/events?limit=501", "/events?before=yesterday", "/events?severity=bad", "/metrics/fleet?range=99d", "/metrics/fleet?range=-1h",
		"/events?device=%00", "/releases/compare?a=1&b=2"} {
		e.refused("viewer", "GET", q, nil, 422, "invalid_field")
	}
	for _, q := range []string{"/devices/nope", "/devices/..%2f", "/commands/1", "/deployments/x", "/experiments/x", "/releases/1.2", "/reports/none"} {
		if c, _ := e.call("operator", "GET", q, nil); c != 404 {
			t.Errorf("%s: %d", q, c)
		}
	}
	// The metrics listener speaks TLS as well.
	r, err := e.http().Get("https://" + e.cfg.MetricsAddr + "/metrics")
	must(t, err)
	b, _ := io.ReadAll(r.Body)
	r.Body.Close()
	if !strings.Contains(string(b), "ubos_http_requests_total{") {
		t.Error("metrics are missing")
	}
	if _, err := e.app.Store.Exec(e.ctx, `DELETE FROM audit`); err == nil {
		t.Error("the audit log can be deleted")
	}
	if _, err := e.app.Store.Exec(e.ctx, `UPDATE audit SET actor='x'`); err == nil {
		t.Error("the audit log can be changed")
	}
}

func gzTar(t *testing.T, hs ...tar.Header) []byte {
	var buf bytes.Buffer
	gz := gzip.NewWriter(&buf)
	tw := tar.NewWriter(gz)
	for _, n := range []string{"bin/sensor-sim", "bin/nav-core", "bin/motion-mock"} {
		must(t, tw.WriteHeader(&tar.Header{Name: n, Mode: 0o755, Size: 1, Typeflag: tar.TypeReg}))
		tw.Write([]byte("x"))
	}
	for _, h := range hs {
		must(t, tw.WriteHeader(&h))
	}
	must(t, tw.Close())
	must(t, gz.Close())
	return buf.Bytes()
}

func TestReleaseTampering(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	good := readParts(t, e.pack("1.0.0", ""))
	with := func(name string, b []byte) map[string][]byte {
		m := map[string][]byte{}
		for k, v := range good {
			m[k] = v
		}
		m[name] = b
		return m
	}
	flip := func(b []byte, i int) []byte { c := bytes.Clone(b); c[i] ^= 1; return c }
	_, foreign, err := ed25519.GenerateKey(rand.Reader)
	must(t, err)
	resigned := func(change func(M), artifact []byte) map[string][]byte {
		m := M{}
		must(t, json.Unmarshal(good["manifest"], &m))
		if artifact != nil {
			sum := sha256.Sum256(artifact)
			m["artifact"] = M{"sha256": hex.EncodeToString(sum[:]), "size": len(artifact)}
		}
		if change != nil {
			change(m)
		}
		raw, _ := json.Marshal(m)
		out := map[string][]byte{"manifest": raw, "signature": e.sign(raw), "artifact": good["artifact"]}
		if artifact != nil {
			out["artifact"] = artifact
		}
		return out
	}
	unknown := with("key_id", []byte("0123456789abcdef"))
	cases := map[string]struct {
		parts map[string][]byte
		code  string
	}{
		"manifest changed":      {with("manifest", bytes.Replace(good["manifest"], []byte(`"notes":""`), []byte(`"notes":"x"`), 1)), "signature_invalid"},
		"signature of a foe":    {with("signature", []byte(base64.StdEncoding.EncodeToString(ed25519.Sign(foreign, good["manifest"])))), "signature_invalid"},
		"signature not base64":  {with("signature", []byte("%%%")), "signature_invalid"},
		"key is not trusted":    {unknown, "unknown_key"},
		"artifact changed":      {with("artifact", flip(good["artifact"], len(good["artifact"])/2)), "checksum_mismatch"},
		"artifact cut":          {with("artifact", good["artifact"][:1000]), "checksum_mismatch"},
		"signed bad version":    {resigned(func(m M) { m["version"] = "1.0" }, nil), "manifest_invalid"},
		"signed unknown field":  {resigned(func(m M) { m["shell"] = "rm" }, nil), "manifest_invalid"},
		"signed escaping exec":  {resigned(func(m M) { m["services"].([]any)[0].(M)["exec"] = "../../bin/sh" }, nil), "manifest_invalid"},
		"signed cycle":          {resigned(func(m M) { m["services"].([]any)[0].(M)["depends_on"] = []string{"nav-core"} }, nil), "manifest_invalid"},
		"signed symlink":        {resigned(nil, gzTar(t, tar.Header{Name: "x", Typeflag: tar.TypeSymlink, Linkname: "/etc/passwd"})), "artifact_invalid"},
		"signed hard link":      {resigned(nil, gzTar(t, tar.Header{Name: "x", Typeflag: tar.TypeLink, Linkname: "bin/nav-core"})), "artifact_invalid"},
		"signed device":         {resigned(nil, gzTar(t, tar.Header{Name: "x", Typeflag: tar.TypeChar})), "artifact_invalid"},
		"signed traversal":      {resigned(nil, gzTar(t, tar.Header{Name: "../x", Typeflag: tar.TypeReg})), "artifact_invalid"},
		"signed absolute path":  {resigned(nil, gzTar(t, tar.Header{Name: "/x", Typeflag: tar.TypeReg})), "artifact_invalid"},
		"signed not an archive": {resigned(nil, []byte("hello")), "artifact_invalid"},
	}
	for name, c := range cases {
		if s, out := e.uploadParts(c.parts); s != 422 || code(out) != c.code {
			t.Errorf("%s: %d %v, want %s", name, s, out, c.code)
		}
	}
	if s, _ := e.uploadParts(map[string][]byte{"manifest": good["manifest"]}); s != 400 {
		t.Errorf("missing parts: %d", s)
	}
	if n := e.count(`SELECT count(*) FROM releases`); n != 0 {
		t.Fatalf("%d releases stored", n)
	}
	files, _ := os.ReadDir(filepath.Join(e.cfg.DataDir, "artifacts"))
	if len(files) != 0 {
		t.Errorf("refused uploads left %d files", len(files))
	}
	if s, out := e.uploadParts(good); s != 201 || out["signature_valid"] != true || out["manifest"].(M)["version"] != "1.0.0" {
		t.Fatalf("good upload: %d %v", s, out)
	}
	if s, out := e.uploadParts(good); s != 409 || code(out) != "version_exists" {
		t.Errorf("second upload: %d %v", s, out)
	}
	if v := e.ok("POST", "/releases/1.0.0/verify", nil); v["signature_valid"] != true || v["checksum_valid"] != true {
		t.Errorf("verify: %v", v)
	}
	// Changes to the stored bytes are found, and an invalid signature blocks deployment.
	sum := sha256.Sum256(good["artifact"])
	file := filepath.Join(e.cfg.DataDir, "artifacts", hex.EncodeToString(sum[:])+".tar.gz")
	must(t, os.WriteFile(file, flip(good["artifact"], 50), 0o600))
	if v := e.ok("POST", "/releases/1.0.0/verify", nil); v["signature_valid"] != true || v["checksum_valid"] != false {
		t.Errorf("verify a changed artifact: %v", v)
	}
	_, err = e.app.Store.Exec(e.ctx, `UPDATE releases SET manifest = convert_to(replace(convert_from(manifest,'UTF8'),'ultrabot-stack','ultrabot-hack'),'UTF8')`)
	must(t, err)
	if v := e.ok("POST", "/releases/1.0.0/verify", nil); v["signature_valid"] != false {
		t.Errorf("verify a changed manifest: %v", v)
	}
	e.device("ubot-001", "")
	e.refused("operator", "POST", "/deployments", M{"version": "1.0.0", "all": true}, 409, "signature_invalid")

	e.release("1.1.0", "newer")
	cmp := e.ok("GET", "/releases/compare?a=1.0.0&b=1.1.0", nil)
	if cmp["same_artifact"] != false || len(cmp["fields"].([]any)) < 2 {
		t.Errorf("compare: %v", cmp)
	}
	e.refused("operator", "POST", "/releases/1.1.0/quarantine", nil, 403, "forbidden")
	e.ok("POST", "/releases/1.1.0/quarantine", M{"reason": "test"})
	e.refused("operator", "POST", "/deployments", M{"version": "1.1.0", "all": true, "force": true}, 409, "release_quarantined")
	if r := e.ok("POST", "/releases/1.1.0/release", nil); r["status"] != "available" {
		t.Errorf("release: %v", r)
	}
}
