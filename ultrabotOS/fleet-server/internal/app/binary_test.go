package app_test

import (
	"bytes"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"syscall"
	"testing"
	"time"

	"ultrabotos/fleet-server/internal/fakeagent"
)

func build(t *testing.T, name string) string {
	t.Helper()
	bin := filepath.Join(t.TempDir(), name)
	if out, err := exec.Command("go", "build", "-o", bin, "../../cmd/"+name).CombinedOutput(); err != nil {
		t.Fatalf("build %s: %v\n%s", name, err, out)
	}
	return bin
}

func TestUbosctl(t *testing.T) {
	t.Parallel()
	bin := build(t, "ubosctl")
	e := newEnv(t)
	agents := e.fleet(2, "")
	tokenFile := filepath.Join(e.dir, "cli", "token")
	run := func(want int, args ...string) string {
		t.Helper()
		cmd := exec.Command(bin, append([]string{"--server", "https://" + strings.Replace(e.cfg.HTTPAddr, "127.0.0.1", "localhost", 1),
			"--ca-file", filepath.Join(e.dir, "web-ca.crt"), "--token-file", tokenFile}, args...)...)
		var out, errs bytes.Buffer
		cmd.Stdout, cmd.Stderr = &out, &errs
		cmd.Run()
		if got := cmd.ProcessState.ExitCode(); got != want {
			t.Fatalf("ubosctl %v: exit code %d, want %d\n%s%s", args, got, want, out.String(), errs.String())
		}
		return out.String() + errs.String()
	}
	path := func(p ...string) string { return filepath.Join(append([]string{e.dir}, p...)...) }

	run(1, "devices") // not signed in
	wrong := path("wrong")
	must(t, os.WriteFile(wrong, []byte("not the password"), 0o600))
	run(1, "login", "--username", "admin", "--password-file", wrong)
	run(0, "login", "--username", "admin", "--password-file", path("password"))
	if st, err := os.Stat(tokenFile); err != nil || st.Mode().Perm() != 0o600 {
		t.Errorf("token file: %v %v", st, err)
	}
	if out := run(0, "devices"); !strings.Contains(out, "ubot-002") {
		t.Errorf("devices: %s", out)
	}
	for _, v := range []string{"1.0.0", "1.1.0", "1.2.0"} {
		e.pack(v, "") // prepares the source folders
		must(t, os.WriteFile(path("in-"+v), manifestIn(v, ""), 0o600))
		run(0, "pack", "--dir", path("src-"+v), "--manifest-in", path("in-"+v), "--key", path("keys", "signing.key"), "--out", path("cli-"+v))
		run(0, "verify", "--dir", path("cli-"+v), "--trusted-keys", path("keys"))
		run(0, "release", "upload", "--dir", path("cli-"+v))
	}
	run(1, "release", "upload", "--dir", path("cli-1.0.0")) // exists already
	run(0, "keygen", "--out", path("foreign"))
	run(1, "verify", "--dir", path("cli-1.0.0"), "--trusted-keys", path("foreign"))
	must(t, os.WriteFile(path("cli-1.0.0", "manifest.sig"), []byte("AAAA"), 0o600))
	run(1, "verify", "--dir", path("cli-1.0.0"), "--trusted-keys", path("keys"))

	run(0, "deploy", "1.0.0", "--all", "--soak", "100ms", "--wait")
	for _, a := range agents {
		a.Misbehave(fakeagent.Behaviour{Unhealthy: map[string]bool{"1.2.0": true}})
	}
	run(1, "deploy", "1.2.0", "--all", "--soak", "100ms", "--wait") // ends rolled back
	var d struct{ ID string }
	must(t, json.Unmarshal([]byte(run(0, "--json", "deploy", "1.1.0", "--all", "--soak", "100ms", "--wait")), &d))
	run(0, "rollback", d.ID, "--wait")
	if v := agents[0].Version(); v != "1.0.0" {
		t.Errorf("version %s after the rollback", v)
	}
	run(0, "service", "restart", "ubot-001", "nav-core", "--wait")
	if out := run(0, "service", "logs", "ubot-001", "nav-core"); !strings.Contains(out, "line two") {
		t.Errorf("logs: %s", out)
	}
	run(0, "experiment", "run", "process_kill", "--device", "ubot-001", "--service", "nav-core", "--duration", "300ms", "--wait")
	agents[0].Misbehave(fakeagent.Behaviour{NeverRecover: true})
	run(1, "experiment", "run", "process_kill", "--device", "ubot-001", "--service", "nav-core", "--duration", "300ms", "--wait")
	run(1, "experiment", "run", "process_kill", "--device", "ubot-404", "--service", "nav-core")
	for _, args := range [][]string{{"experiment", "summary"}, {"events", "--limit", "5"}, {"alerts"}, {"release", "list"}, {"deployment", "list"}, {"device", "revoke", "ubot-002"}} {
		run(0, args...)
	}
	run(0, "report", "audit", "--format", "csv", "--out", path("audit.csv"))
	if b, _ := os.ReadFile(path("audit.csv")); !strings.Contains(string(b), "deployment.create") {
		t.Error("the audit report is incomplete")
	}
	run(1, "device", "reserve", "ubot-001")
	run(0, "device", "reserve", "ubot-001", "--reason", "wheel repair")
	if out := run(0, "devices"); !strings.Contains(out, "wheel repair") {
		t.Errorf("devices: %s", out)
	}
	run(1, "deploy", "1.1.0", "--device", "ubot-001")
	run(0, "device", "unreserve", "ubot-001")
	run(0, "token", "create", "--device", "ubot-009", "--out", path("enroll"))
	if b, _ := os.ReadFile(path("enroll")); len(b) < 20 {
		t.Error("no enrollment token")
	}
	// An error that waiting cannot solve ends the wait, and --timeout counts before the command too.
	start := time.Now()
	run(1, "deployment", "wait", d.ID, "--token-file", path("none"))
	run(1, "deployment", "wait", d.ID, "--ca-file", path("keys", "none.crt"))
	run(1, "deployment", "wait", d.ID, "--server", "https://127.0.0.1:1", "--timeout", "1s")
	run(1, "--timeout", "1s", "--server", "https://127.0.0.1:1", "deployment", "wait", d.ID)
	if took := time.Since(start); took > 20*time.Second {
		t.Errorf("waited %s", took)
	}
	run(2, "nonsense")
	run(2)
	run(0, "logout")
	run(1, "devices")
}

// The real program is killed without warning, twice, while it rolls a release out.
func TestServerProcessKilledDuringDeployment(t *testing.T) {
	t.Parallel()
	bin := build(t, "ubos-server")
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(3, "1.0.0")
	e.stop()
	log, err := os.OpenFile(filepath.Join(e.dir, "server.log"), os.O_CREATE|os.O_RDWR|os.O_APPEND, 0o600)
	must(t, err)
	defer log.Close()
	logged := func() string {
		b, err := os.ReadFile(log.Name())
		must(t, err)
		return string(b)
	}
	launch := func() *exec.Cmd {
		c := exec.Command(bin)
		c.Env = append(os.Environ(), "UBOS_DB_URL="+e.cfg.DBURL, "UBOS_DEVICE_CA_CERT="+e.cfg.DeviceCACert, "UBOS_DEVICE_CA_KEY="+e.cfg.DeviceCAKey,
			"UBOS_TLS_CERT="+e.cfg.TLSCert, "UBOS_TLS_KEY="+e.cfg.TLSKey, "UBOS_TRUSTED_KEYS_DIR="+e.cfg.TrustedKeysDir, "UBOS_DATA_DIR="+e.cfg.DataDir,
			"UBOS_HTTP_ADDR="+e.cfg.HTTPAddr, "UBOS_ENROLL_ADDR="+e.cfg.EnrollAddr, "UBOS_FLEET_ADDR="+e.cfg.FleetAddr, "UBOS_METRICS_ADDR="+e.cfg.MetricsAddr)
		c.Stdout, c.Stderr = log, log
		must(t, c.Start())
		e.wait(10*time.Second, "the server", func() bool {
			res, err := e.http().Get("https://" + e.cfg.HTTPAddr + "/healthz")
			if err != nil {
				return false
			}
			res.Body.Close()
			return res.StatusCode == 200
		})
		return c
	}
	kill := func(c *exec.Cmd) {
		c.Process.Signal(syscall.SIGKILL)
		c.Wait()
	}
	c := launch()
	defer func() { kill(c) }() // harmless after an orderly stop
	online := func() bool {
		for _, d := range e.ok("GET", "/devices", nil)["items"].([]any) {
			if d.(M)["health"] != "healthy" || d.(M)["status"] != "online" {
				return false
			}
		}
		return true
	}
	e.wait(10*time.Second, "all devices", online)
	id := e.deploy("1.1.0", M{"concurrency": 1, "soak_ms": 1000, "health_timeout_ms": 10000, "offline_wait_ms": 20000})
	for i := 1; i <= 2; i++ {
		want := i
		e.wait(20*time.Second, "progress", func() bool {
			n := 0
			for _, x := range targets(e.ok("GET", "/deployments/"+id, nil)) {
				if x["state"] == "succeeded" {
					n++
				}
			}
			return n >= want
		})
		kill(c)
		c = launch()
	}
	e.wait(40*time.Second, "the end", func() bool { return ended(e.state("deployments", id)) })
	d := e.ok("GET", "/deployments/"+id, nil)
	if d["state"] != "succeeded" {
		t.Fatalf("deployment: %v\n%s", d, logged())
	}
	for i, a := range agents {
		if a.Version() != "1.1.0" {
			t.Errorf("device %d runs %s", i+1, a.Version())
		}
	}
	c.Process.Signal(syscall.SIGTERM)
	if err := c.Wait(); err != nil {
		t.Errorf("orderly stop: %v", err)
	}
	if logged() == "" {
		t.Error("the server wrote no log")
	}
	if strings.Contains(logged(), password) || strings.Contains(logged(), "ubt-test") {
		t.Error("the log holds a password")
	}
}
