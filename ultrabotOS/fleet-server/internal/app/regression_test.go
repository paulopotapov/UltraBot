package app_test

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"math"
	"net/http"
	"net/url"
	"os"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/jackc/pgx/v5"
	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials"
	"google.golang.org/grpc/encoding"
	"google.golang.org/grpc/mem"
	"google.golang.org/grpc/status"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/app"
	"ultrabotos/fleet-server/internal/command"
	"ultrabotos/fleet-server/internal/fakeagent"
	"ultrabotos/fleet-server/internal/store"
)

// rawDevice is a device whose every message is written by the test.
type rawDevice struct {
	*rawStream
	mu  sync.Mutex
	seq uint64
}

func healthyOn(version string) *pb.Inventory {
	return &pb.Inventory{CurrentVersion: version, Services: []*pb.ServiceStatus{{Name: "nav-core", State: pb.ServiceState_SERVICE_HEALTHY}}}
}

func (e *env) rawDevice(a *fakeagent.Agent, version string) *rawDevice {
	e.t.Helper()
	d := &rawDevice{rawStream: e.open(a), seq: 1}
	d.hello(store.NewID(), 1, time.Now(), healthyOn(version))
	d.next(isWelcome)
	return d
}

func (d *rawDevice) send(m *pb.AgentMessage) (uint64, error) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.seq++
	m.Seq = d.seq
	return m.Seq, d.st.Send(m)
}

func (d *rawDevice) say(m *pb.AgentMessage) uint64 {
	d.t.Helper()
	seq, err := d.send(m)
	must(d.t, err)
	return seq
}

func (d *rawDevice) heartbeat(rttUs int64) {
	d.t.Helper()
	seq := d.say(&pb.AgentMessage{Body: &pb.AgentMessage_Heartbeat{Heartbeat: &pb.Heartbeat{LastRttUs: rttUs}}})
	d.next(func(m *pb.ServerMessage) bool { return m.GetHeartbeatAck().GetHeartbeatSeq() == seq })
}

func (d *rawDevice) phase(id string, p pb.DeploymentPhase, at time.Time) {
	d.t.Helper()
	d.say(&pb.AgentMessage{Body: &pb.AgentMessage_DeploymentUpdate{DeploymentUpdate: &pb.DeploymentUpdate{DeploymentId: id, Phase: p, AtMs: at.UnixMilli()}}})
	d.heartbeat(0) // its answer proves that the update was handled
}

func (d *rawDevice) answer(cmd string, s pb.CommandState, message string) {
	d.t.Helper()
	d.say(&pb.AgentMessage{Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: &pb.CommandUpdate{CommandId: cmd, State: s, Message: message}}})
	d.next(func(m *pb.ServerMessage) bool { return m.GetCommandUpdateAck() != nil })
}

func (d *rawDevice) deploy() *pb.Command {
	d.t.Helper()
	return d.next(func(m *pb.ServerMessage) bool { return m.GetCommand().GetDeploy() != nil }).GetCommand()
}

// beat keeps the device online until the test ends, as an agent does.
func (d *rawDevice) beat() {
	stop, done := make(chan struct{}), make(chan struct{})
	go func() {
		defer close(done)
		for {
			select {
			case <-stop:
				return
			case <-time.After(80 * time.Millisecond):
				d.send(&pb.AgentMessage{Body: &pb.AgentMessage_Heartbeat{Heartbeat: &pb.Heartbeat{}}})
			}
		}
	}()
	d.t.Cleanup(func() { close(stop); <-done })
}

func (e *env) target(deployment, device string) M {
	e.t.Helper()
	return targets(e.ok("GET", "/deployments/"+deployment, nil))[device]
}

func (e *env) firing(rule string) bool {
	e.t.Helper()
	for _, a := range e.ok("GET", "/alerts", nil)["items"].([]any) {
		if a.(M)["rule"] == rule {
			return true
		}
	}
	return false
}

func (e *env) metrics() string {
	e.t.Helper()
	r, err := e.http().Get("https://" + e.app.MetricsAddr + "/metrics")
	must(e.t, err)
	defer r.Body.Close()
	b, err := io.ReadAll(r.Body)
	must(e.t, err)
	return string(b)
}

func TestReplacedCertificateCannotTakeOverAWaitingStream(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	old := e.enroll("ubot-001", true, "")
	waiting, revoked := e.open(old), e.open(old)
	time.Sleep(300 * time.Millisecond) // both streams passed the first check of their certificate
	e.ok("POST", "/devices/ubot-001/revoke", nil)
	revoked.hello(store.NewID(), 1, time.Now(), nil)
	if c := revoked.end(); c != codes.PermissionDenied {
		t.Errorf("hello after the revocation: %v", c)
	}
	current := e.enroll("ubot-001", true, "")
	waiting.hello(store.NewID(), 1, time.UnixMilli(1<<60), nil)
	if c := waiting.end(); c != codes.PermissionDenied {
		t.Errorf("hello with the replaced certificate: %v", c)
	}
	// A start time in the future must not lock out the next process of the same device.
	first := e.open(current)
	first.hello(store.NewID(), 1, time.UnixMilli(1<<60), nil)
	first.next(isWelcome)
	time.Sleep(5 * time.Millisecond)
	second := e.open(current)
	second.hello(store.NewID(), 1, time.Now(), nil)
	second.next(isWelcome)
}

func TestFailedAttachLeavesNoSession(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	sql := func(q string) { t.Helper(); _, err := e.app.Store.Exec(e.ctx, q); must(t, err) }
	sql(`ALTER TABLE events RENAME TO events_away`)
	s := e.open(a)
	s.hello(store.NewID(), 1, time.Now(), nil)
	if c := s.end(); c != codes.Unavailable {
		t.Fatalf("hello without a working database: %v", c)
	}
	sql(`ALTER TABLE events_away RENAME TO events`)
	again := e.open(a)
	again.hello(store.NewID(), 1, time.Now().Add(-time.Hour), nil) // restarted, with a clock that was set back
	again.next(isWelcome)
}

func TestDownloadEndsWithItsPermission(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.noise = 24 << 20 // more than the buffers of the connection hold
	e.release("1.1.0", "")
	begin := func(id string) (*fakeagent.Agent, pb.Fleet_FetchArtifactClient, *pb.FetchArtifactRequest) {
		a := e.enroll(id, true, "")
		d := e.rawDevice(a, "1.0.0")
		d.beat()
		dep := e.deploy("1.1.0", M{"all": nil, "device_ids": []string{id}})
		sha := e.ok("GET", "/releases/1.1.0", nil)["sha256"].(string)
		e.wait(3*time.Second, "dispatch", func() bool { return e.target(dep, id)["state"] == "dispatched" })
		req := &pb.FetchArtifactRequest{DeploymentId: dep, Sha256: sha}
		st, err := pb.NewFleetClient(dial(t, e.cfg.FleetAddr, a.TLS())).FetchArtifact(e.ctx, req)
		must(t, err)
		_, err = st.Recv()
		must(t, err)
		return a, st, req
	}
	rest := func(st pb.Fleet_FetchArtifactClient) codes.Code {
		for {
			if _, err := st.Recv(); err != nil {
				return status.Code(err)
			}
		}
	}
	_, st, _ := begin("ubot-001")
	e.ok("POST", "/devices/ubot-001/revoke", nil)
	time.Sleep(1200 * time.Millisecond) // the server waits for this slow reader
	if c := rest(st); c != codes.PermissionDenied {
		t.Errorf("the download of a revoked device ended with %v", c)
	}
	a, st, req := begin("ubot-002")
	e.ok("POST", "/releases/1.1.0/quarantine", M{"reason": "compromised"})
	time.Sleep(1200 * time.Millisecond)
	if c := rest(st); c != codes.PermissionDenied {
		t.Errorf("the download of a quarantined release ended with %v", c)
	}
	st, err := pb.NewFleetClient(dial(t, e.cfg.FleetAddr, a.TLS())).FetchArtifact(e.ctx, req)
	must(t, err)
	if c := rest(st); c != codes.PermissionDenied {
		t.Errorf("a new download of a quarantined release: %v", c)
	}
	if e.count(`SELECT count(*) FROM audit WHERE action='artifact.fetch' AND outcome='denied' AND remote_ip='127.0.0.1'`) == 0 {
		t.Error("the refusals are not in the audit log with their address")
	}
}

func TestQuarantinePausesARunningRollout(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(3, "1.0.0")
	id := e.deploy("1.1.0", M{"soak_ms": 1000})
	e.wait(5*time.Second, "canary", func() bool { return e.target(id, "ubot-001")["state"] == "succeeded" })
	e.ok("POST", "/releases/1.1.0/quarantine", M{"reason": "compromised"})
	e.wait(3*time.Second, "pause", func() bool { return e.state("deployments", id) == "paused" })
	if r := e.ok("GET", "/deployments/"+id, nil)["state_reason"].(string); !strings.Contains(r, "compromised") {
		t.Errorf("reason: %q", r)
	}
	time.Sleep(1200 * time.Millisecond)
	for _, a := range agents[1:] {
		if a.Version() != "1.0.0" {
			t.Errorf("a device got the quarantined release after the quarantine")
		}
	}
	e.wait(3*time.Second, "alert for the canary", func() bool { return e.firing("quarantined_release") })
	e.refused("operator", "POST", "/deployments/"+id+"/resume", nil, 409, "release_quarantined")
	must(t, store.QuarantineRelease(e.ctx, e.app.Store, "1.1.0", "another reason"))
	if r := e.ok("GET", "/releases/1.1.0", nil)["quarantine_reason"]; r != "compromised" {
		t.Errorf("the reason was replaced by %v", r)
	}

	// A signature that turns out to be invalid stops it in the same way.
	e.ok("POST", "/releases/1.1.0/release", nil)
	var sig []byte
	must(t, e.app.Store.QueryRow(e.ctx, `SELECT signature FROM releases WHERE version='1.1.0'`).Scan(&sig))
	_, err := e.app.Store.Exec(e.ctx, `UPDATE releases SET signature='\x00' WHERE version='1.1.0'`)
	must(t, err)
	if v := e.ok("POST", "/releases/1.1.0/verify", nil); v["signature_valid"] != false {
		t.Fatalf("verify: %v", v)
	}
	e.refused("operator", "POST", "/deployments/"+id+"/resume", nil, 409, "signature_invalid")
	_, err = e.app.Store.Exec(e.ctx, `UPDATE releases SET signature=$1 WHERE version='1.1.0'`, sig)
	must(t, err)
	e.ok("POST", "/releases/1.1.0/verify", nil)
	e.ok("POST", "/deployments/"+id+"/resume", nil)
	if d := e.settled("deployments", id); d["state"] != "succeeded" {
		t.Errorf("after the release was cleared: %v", d)
	}
}

func TestParallelWrongPasswordsAreCounted(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.token("admin")
	got := make(chan int, 40)
	for range 40 {
		go func() {
			res := e.raw("POST", "/auth/token", nil, strings.NewReader(`{"username":"viewer","password":"wrong"}`))
			res.Body.Close()
			if res.StatusCode == http.StatusTooManyRequests && res.Header.Get("Retry-After") == "" {
				res.StatusCode = 0
			}
			got <- res.StatusCode
		}()
	}
	n := map[int]int{}
	for range 40 {
		n[<-got]++
	}
	if n[401] != 5 || n[429] != 35 {
		t.Errorf("40 parallel wrong passwords: %v", n)
	}
	e.token("operator") // another user of the same address is not affected
}

func TestRepeatedRefusalsBecomeOneAuditEntry(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Fleet.DenialWindow = 3 * time.Second })
	a := e.enroll("ubot-001", true, "")
	e.ok("POST", "/devices/ubot-001/revoke", nil)
	for range 20 {
		if c := connectCode(t, e, a.TLS()); c != codes.PermissionDenied {
			t.Fatalf("revoked device: %v", c)
		}
	}
	const denied = `SELECT count(*) FROM audit WHERE action='device.connect' AND outcome='denied'`
	if n := e.count(denied); n != 1 {
		t.Errorf("%d audit entries for 20 refusals", n)
	}
	e.wait(6*time.Second, "the count", func() bool { return e.count(denied+` AND detail LIKE '%repeated 19 times%'`) == 1 })
	// What was not written yet is written when the server stops.
	connectCode(t, e, a.TLS())
	connectCode(t, e, a.TLS())
	e.restart()
	if e.count(denied+` AND detail LIKE '%repeated 1 times%'`) != 1 {
		t.Error("the count was lost at shutdown")
	}
}

func TestInterruptionIsRefusedForEveryEnrolledRealDevice(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.fleet(1, "1.0.0")
	e.enroll("real-001", false, "1.0.0") // enrolled, but not connected
	e.refused("operator", "POST", "/experiments", M{"kind": "server_interruption", "duration_ms": 100}, 403, "not_virtual")
}

func TestClockSetBackDuringADeployment(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	d := e.rawDevice(e.enroll("ubot-001", true, ""), "1.0.0")
	d.beat()
	id := e.deploy("1.1.0", M{"soak_ms": 0, "max_retries": 1, "max_failures": 1})
	cmd := d.deploy()
	d.answer(cmd.CommandId, pb.CommandState_COMMAND_ACCEPTED, "")
	fast, now := time.Now().Add(5*time.Minute), time.Now()
	d.phase(id, pb.DeploymentPhase_DEPLOY_DOWNLOADING, fast)
	d.phase(id, pb.DeploymentPhase_DEPLOY_INSTALLING, now)
	if s := e.target(id, "ubot-001")["state"]; s != "installing" {
		t.Errorf("after the clock was set back: %v", s)
	}
	d.phase(id, pb.DeploymentPhase_DEPLOY_VERIFYING, now.Add(-time.Second)) // delayed
	if s := e.target(id, "ubot-001")["state"]; s != "installing" {
		t.Errorf("a delayed update was applied: %v", s)
	}
	d.phase(id, pb.DeploymentPhase_DEPLOY_ROLLED_BACK, fast.Add(time.Second))
	d.answer(cmd.CommandId, pb.CommandState_COMMAND_FAILED, "not healthy")

	// The second attempt starts with a clock behind the first. The end of the first one, which every Hello repeats, is no news.
	cmd = d.deploy()
	d.answer(cmd.CommandId, pb.CommandState_COMMAND_ACCEPTED, "")
	d.phase(id, pb.DeploymentPhase_DEPLOY_ROLLED_BACK, fast.Add(time.Second))
	if s := e.target(id, "ubot-001")["state"]; s != "dispatched" {
		t.Errorf("the end of the first attempt was applied to the second: %v", s)
	}
	d.phase(id, pb.DeploymentPhase_DEPLOY_VERIFYING, now.Add(time.Second))
	d.phase(id, pb.DeploymentPhase_DEPLOY_SUCCEEDED, now.Add(2*time.Second))
	d.answer(cmd.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "")
	if r := e.settled("deployments", id); r["state"] != "succeeded" {
		t.Errorf("deployment: %v", r)
	}
}

func TestCommandResultReplacesALostDeploymentUpdate(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	d := e.rawDevice(e.enroll("ubot-001", true, ""), "1.0.0")
	d.beat()
	id := e.deploy("1.1.0", M{"soak_ms": 0})
	cmd := d.deploy()
	d.answer(cmd.CommandId, pb.CommandState_COMMAND_ACCEPTED, "")
	d.answer(cmd.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "")
	if r := e.settled("deployments", id); r["state"] != "succeeded" {
		t.Errorf("deployment: %v", r)
	}
	if v := e.ok("GET", "/devices/ubot-001", nil)["current_version"]; v != "1.1.0" {
		t.Errorf("the device is listed with %v", v)
	}
	if s := e.ok("GET", "/releases/1.1.0", nil)["status"]; s != "available" {
		t.Errorf("the release is %v", s)
	}
}

func TestExpiredCommandIsNoFailureOfTheRelease(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	d := e.rawDevice(e.enroll("ubot-001", true, ""), "1.0.0")
	d.beat()
	id := e.deploy("1.1.0", M{"max_retries": 1})
	d.answer(d.deploy().CommandId, pb.CommandState_COMMAND_REJECTED, command.Expired)
	d.answer(d.deploy().CommandId, pb.CommandState_COMMAND_REJECTED, command.Expired) // the retry
	r := e.settled("deployments", id)
	if s := targets(r)["ubot-001"]["state"]; s != "skipped" || r["state"] != "failed" {
		t.Errorf("target %v, deployment %v", s, r)
	}
	if s := e.ok("GET", "/releases/1.1.0", nil)["status"]; s != "available" {
		t.Errorf("a clock that is wrong made the release %v", s)
	}
}

func TestDeviceThatFinishesAfterTheRollbackIsReturned(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Deploy.TransferTime = 500 * time.Millisecond })
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	a := fakeagent.New(fakeagent.Options{ID: "ubot-001", EnrollAddr: e.cfg.EnrollAddr, FleetAddr: e.cfg.FleetAddr, Roots: e.roots, Keys: e.keys, Virtual: true,
		Version: "1.0.0", Step: 400 * time.Millisecond})
	must(t, a.Enroll(e.ctx, e.enrollToken("ubot-001", true, 60)))
	a.Start()
	defer a.Stop()
	e.wait(3*time.Second, "device", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["health"] == "healthy" })
	id := e.deploy("1.1.0", nil)
	e.wait(3*time.Second, "installation", func() bool { return e.target(id, "ubot-001")["state"] == "installing" })
	a.Block(true)
	if d := e.settled("deployments", id); d["state"] != "failed" {
		t.Fatalf("deployment without its device: %v", d)
	}
	e.wait(3*time.Second, "the device to finish alone", func() bool { return a.Version() == "1.1.0" })
	time.Sleep(600 * time.Millisecond) // the health check
	a.Block(false)
	e.wait(5*time.Second, "the return to the previous version", func() bool {
		return a.Version() == "1.0.0" && e.state("deployments", id) == "rolled_back"
	})
	// It happens once: a later Hello repeats the old result.
	a.Block(true)
	time.Sleep(200 * time.Millisecond)
	a.Block(false)
	time.Sleep(500 * time.Millisecond)
	if n := e.count(`SELECT count(*) FROM commands WHERE kind='rollback'`); n != 1 || a.Version() != "1.0.0" {
		t.Errorf("%d rollback commands, device runs %s", n, a.Version())
	}
}

// brokenText is a codec that puts invalid UTF-8 where the test wrote @@, which the Go library refuses to do.
type brokenText struct{ encoding.CodecV2 }

func (c brokenText) Marshal(v any) (mem.BufferSlice, error) {
	b, err := c.CodecV2.Marshal(v)
	if err != nil {
		return nil, err
	}
	return mem.BufferSlice{mem.SliceBuffer(bytes.ReplaceAll(b.Materialize(), []byte("@@"), []byte("\xff\xe2")))}, nil
}

func TestInvalidTextDoesNotEndTheStream(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	conn, err := grpc.NewClient(e.cfg.FleetAddr, grpc.WithTransportCredentials(credentials.NewTLS(a.TLS())),
		grpc.WithDefaultCallOptions(grpc.ForceCodecV2(brokenText{encoding.GetCodecV2("proto")})))
	must(t, err)
	defer conn.Close()
	st, err := pb.NewFleetClient(conn).Connect(e.ctx)
	must(t, err)
	d := &rawDevice{rawStream: &rawStream{t, st}, seq: 1}
	d.hello(store.NewID(), 1, time.Now(), &pb.Inventory{Services: []*pb.ServiceStatus{{Name: "nav-core", Detail: "cut @@"}}})
	d.next(isWelcome)
	id := store.NewID()
	d.say(&pb.AgentMessage{Body: &pb.AgentMessage_Event{Event: &pb.DeviceEvent{EventId: id, Kind: "service.unhealthy", Service: "nav-core",
		Message: "said @@ and more", Attrs: map[string]string{"line": "x@@"}}}})
	d.next(isAck)
	var message, line string
	must(t, e.app.Store.QueryRow(e.ctx, `SELECT message, attrs->>'line' FROM events WHERE id=$1`, id).Scan(&message, &line))
	if message != "said \uFFFD and more" || line != "x\uFFFD" {
		t.Errorf("stored %q and %q", message, line)
	}
}

func TestValuesThatWereNotMeasuredAreNull(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	d := e.rawDevice(a, "")
	sample := func(d *rawDevice, cpu float64, rx uint64) {
		t.Helper()
		d.say(&pb.AgentMessage{Body: &pb.AgentMessage_Telemetry{Telemetry: &pb.Telemetry{CpuPercent: cpu, MemUsedBytes: 5, MemLimitBytes: 10, NetRxBytes: rx, NetTxBytes: rx}}})
		time.Sleep(60 * time.Millisecond) // rates need some time between two samples
		d.heartbeat(0)
	}
	last := func() (cpu, rx, rtt *float64) {
		t.Helper()
		must(t, e.app.Store.QueryRow(e.ctx, `SELECT cpu_percent, rx_bps, rtt_ms FROM telemetry ORDER BY at DESC LIMIT 1`).Scan(&cpu, &rx, &rtt))
		return
	}
	d.heartbeat(3000)
	if v := e.ok("GET", "/devices/ubot-001", nil)["rtt_ms"]; v != nil {
		t.Errorf("a round trip from before this stream was taken: %v", v)
	}
	sample(d, math.NaN(), 1000)
	if cpu, rx, rtt := last(); cpu != nil || rx != nil || rtt != nil {
		t.Errorf("first sample: cpu %v, rx %v, rtt %v", cpu, rx, rtt)
	}
	if v, ok := e.ok("GET", "/devices/ubot-001", nil)["telemetry"].(M)["cpu_percent"]; !ok || v != nil {
		t.Errorf("cpu of the device: %v", v)
	}
	if strings.Contains(e.metrics(), `ubos_device_cpu_percent{device="ubot-001"}`) {
		t.Error("a gauge for a value that was not measured")
	}
	d.heartbeat(4000)
	sample(d, 12, 2000)
	if cpu, rx, rtt := last(); cpu == nil || *cpu != 12 || rx == nil || *rx <= 0 || rtt == nil || *rtt != 4 {
		t.Errorf("second sample: cpu %v, rx %v, rtt %v", cpu, rx, rtt)
	}
	sample(d, 12, 3000) // no round trip since the last row
	if _, rx, rtt := last(); rx == nil || rtt != nil {
		t.Errorf("third sample: rx %v, rtt %v", rx, rtt)
	}
	// Points are averages over a short time, so the first row needs some distance from the others.
	_, err := e.app.Store.Exec(e.ctx, `UPDATE telemetry SET at=at-interval '20 seconds' WHERE cpu_percent IS NULL`)
	must(t, err)
	p := e.ok("GET", "/devices/ubot-001/telemetry?range=5m", nil)["points"].([]any)[0].(M)
	if v, ok := p["cpu_percent"]; !ok || v != nil || p["rx_bps"] != nil {
		t.Errorf("point: %v", p)
	}
}

func TestGaugesEndWithTheConnection(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	agents := e.fleet(2, "1.0.0")
	names := []string{"cpu_percent", "memory_used_bytes", "memory_limit_bytes", "rtt_milliseconds"}
	text := e.metrics()
	for _, n := range names {
		if !strings.Contains(text, "ubos_device_"+n+`{device="ubot-001"}`) {
			t.Fatalf("no %s of a connected device", n)
		}
	}
	agents[0].Block(true)
	e.ok("POST", "/devices/ubot-002/revoke", nil)
	e.wait(3*time.Second, "one offline and the revoked one gone", func() bool {
		return e.metric(`ubos_device_online{device="ubot-001"} 0`) && e.count(`SELECT count(*) FROM devices WHERE status='offline'`) == 2
	})
	if strings.Contains(e.metrics(), `device="ubot-002"`) {
		t.Error("a revoked device still counts as missing")
	}
	text = e.metrics()
	for _, n := range names {
		if strings.Contains(text, "ubos_device_"+n+"{") {
			t.Errorf("%s is still reported", n)
		}
	}
}

func TestServerDowntimeIsNotDeviceDowntime(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Fleet.Reconnect = 700 * time.Millisecond })
	e.release("1.0.0", "")
	agents := e.fleet(2, "1.0.0")
	e.stop()
	agents[0].Block(true)
	agents[1].Block(true)
	time.Sleep(1500 * time.Millisecond)
	began := time.Now()
	e.start()
	time.Sleep(600 * time.Millisecond) // longer than the grace after a stream, shorter than the longest pause of an agent
	agents[1].Block(false)
	e.wait(5*time.Second, "the absent device to be offline", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["status"] == "offline" })
	if n := e.count(`SELECT count(*) FROM events WHERE kind='device.offline' AND device_id='ubot-002'`); n != 0 {
		t.Errorf("%d offline events for a device that came back as fast as it could", n)
	}
	var down time.Time
	must(t, e.app.Store.QueryRow(e.ctx, `SELECT min(at) FROM health_log WHERE subject='' AND up=false`).Scan(&down))
	if down.Before(began) {
		t.Errorf("offline since %v before the server started", began.Sub(down))
	}
	if n := e.count(`SELECT count(*) FROM health_log WHERE subject='' AND up IS NULL`); n != 2 {
		t.Errorf("%d devices with an unknown time", n)
	}
	o := e.ok("GET", "/overview", nil)
	if m, ok := o["availability_24h_measured_pct"].(float64); !ok || m >= 100 || m <= 0 {
		t.Errorf("measured share: %v", o["availability_24h_measured_pct"])
	}
	m := e.ok("GET", "/metrics/fleet?range=1h", nil)
	if v, ok := m["availability_measured_pct"].(float64); !ok || v >= 100 || m["availability"].([]any)[0].(M)["measured_pct"] != 0.0 {
		t.Errorf("fleet metrics: %v, %v", m["availability_measured_pct"], m["availability"].([]any)[0])
	}
}

func TestLabRunsStayOutOfTheOperationalFigures(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.labFleet()
	a, b := e.experiment("corrupted_artifact", "ubot-001", nil), e.experiment("failed_startup", "ubot-002", nil)
	for _, id := range []string{a, b} {
		if x := e.settled("experiments", id); x["state"] != "passed" {
			t.Fatalf("experiment: %v", x)
		}
	}
	e.wait(3*time.Second, "lab deployments to end", func() bool {
		return e.count(`SELECT count(*) FROM deployments WHERE finished_at IS NOT NULL`) == 2
	})
	text := e.metrics()
	if strings.Contains(text, "ubos_deployments_total{") || strings.Contains(text, "ubos_commands_total{") {
		t.Error("Prometheus counts what the lab breaks on purpose")
	}
	if c := e.ok("GET", "/experiments/summary", nil)["commands"].(M); c["total"] != 0.0 {
		t.Errorf("command rate: %v", c)
	}
}

func TestSummaryCountsRunsThatNeverRecovered(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	run := func(kind, state string, detected, cleared, recovered any, recovery any) {
		t.Helper()
		_, err := e.app.Store.Exec(e.ctx, `INSERT INTO experiments(id,kind,duration_ms,state,expected,created_by,started_at,deadline_at,finished_at,injected_at,detected_at,cleared_at,recovered_at,detection_ms,recovery_ms)
			SELECT gen_random_uuid(),$1,1000,$2,'','x',t,t,t,t,t+$3::float8*i,t+$4::float8*i,t+$5::float8*i,1000*$3::float8,$6::bigint FROM (SELECT now() AS t, interval '1 second' AS i) x`,
			kind, state, detected, cleared, recovered, recovery)
		must(t, err)
	}
	run("process_kill", "passed", 1.0, 0.0, 3.0, 2000)
	run("process_kill", "failed", 1.0, 0.0, nil, nil)
	run("process_kill", "aborted", 1.0, 0.0, 99.0, 98000)
	run("cpu_stress", "passed", 1.0, 15.0, 16.0, 1000)
	run("sensor_disconnect", "passed", 1.0, 5.0, 4.0, nil) // back before the end: recovered, but without a duration
	s := e.ok("GET", "/experiments/summary", nil)
	if s["mttr_ms"] != 2000.0 || s["mttr_runs"] != 2.0 || s["unrecovered"] != 1.0 {
		t.Errorf("total: %v %v %v", s["mttr_ms"], s["mttr_runs"], s["unrecovered"])
	}
	for _, k := range s["kinds"].([]any) {
		switch k := k.(M); k["kind"] {
		case "process_kill":
			if k["runs"] != 3.0 || k["aborted"] != 1.0 || k["mttr_ms"] != 3000.0 || k["mttr_runs"] != 1.0 || k["unrecovered"] != 1.0 ||
				k["detection"].(M)["count"] != 2.0 || k["recovery"].(M)["count"] != 1.0 || k["recovery"].(M)["max_ms"] != 2000.0 {
				t.Errorf("%v", k)
			}
		case "cpu_stress":
			if k["mttr_ms"] != 1000.0 {
				t.Errorf("the duration of the fault is in the time to recover: %v", k)
			}
		case "sensor_disconnect":
			if k["mttr_ms"] != nil || k["mttr_runs"] != 0.0 || k["unrecovered"] != 0.0 {
				t.Errorf("%v", k)
			}
		}
	}
}

func TestRetentionCoversCommandsAndHistory(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.labFleet()
	e.settled("experiments", e.experiment("corrupted_artifact", "ubot-001", nil))
	e.settled("deployments", e.deploy("1.1.0", M{"soak_ms": 0, "all": nil, "device_ids": []string{"ubot-002"}}))
	open := e.deploy("1.1.0", M{"soak_ms": 600000, "all": nil, "device_ids": []string{"ubot-001", "ubot-003"}})
	e.wait(5*time.Second, "canary", func() bool {
		return e.count(`SELECT count(*) FROM commands WHERE deployment_id=$1 AND finished_at IS NOT NULL`, open) == 1
	})
	must(t, e.app.Prune(e.ctx, time.Now().AddDate(0, 6, 0)))
	if n := e.count(`SELECT count(*) FROM commands WHERE deployment_id IS DISTINCT FROM $1`, open); n != 0 {
		t.Errorf("%d old commands are left", n)
	}
	if n := e.count(`SELECT count(*) FROM commands WHERE deployment_id=$1`, open); n != 1 {
		t.Errorf("%d commands of the open deployment", n)
	}
	if e.count(`SELECT count(*) FROM deployments`) != 3 || e.count(`SELECT count(*) FROM experiments`) != 1 {
		t.Error("history was removed too early")
	}
	must(t, e.app.Prune(e.ctx, time.Now().AddDate(2, 0, 0)))
	if e.count(`SELECT count(*) FROM deployments`) != 1 || e.count(`SELECT count(*) FROM experiments`) != 0 || e.count(`SELECT count(*) FROM deployment_targets`) != 2 {
		t.Error("history was kept too long, or the open deployment was removed")
	}
}

// The second migration must work on a database that was filled by the first version.
func TestMigrationOfStoredRuns(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	u, err := url.Parse(e.cfg.DBURL)
	must(t, err)
	name := "ubt_" + strings.ReplaceAll(store.NewID(), "-", "")
	_, err = e.app.Store.Exec(e.ctx, "CREATE DATABASE "+name)
	must(t, err)
	u.Path = "/" + name
	old, err := pgx.Connect(e.ctx, u.String())
	must(t, err)
	first, err := os.ReadFile("../store/migrations/0001_init.sql")
	must(t, err)
	_, err = old.Exec(e.ctx, `CREATE TABLE schema_migrations (name text PRIMARY KEY, applied_at timestamptz NOT NULL DEFAULT now());
		INSERT INTO schema_migrations(name) VALUES ('0001_init.sql');`+string(first)+`;
		INSERT INTO experiments(id,kind,duration_ms,state,expected,created_by,deadline_at,detected_at,cleared_at,recovered_at,recovery_ms)
		SELECT gen_random_uuid(),k,15000,'passed','','x',t,t,t+c*i,t+16*i,16000 FROM (SELECT now() AS t, interval '1 second' AS i) x,
		(VALUES ('cpu_stress',15),('sensor_disconnect',17),('network_loss',NULL),('process_kill',0)) v(k,c)`)
	must(t, err)
	must(t, old.Close(e.ctx))
	st, err := store.Open(e.ctx, u.String())
	must(t, err)
	defer st.Close()
	for kind, want := range map[string]int64{"cpu_stress": 1000, "sensor_disconnect": -1, "network_loss": -1, "process_kill": 16000} {
		var got int64
		must(t, st.QueryRow(e.ctx, `SELECT COALESCE(recovery_ms,-1) FROM experiments WHERE kind=$1`, kind).Scan(&got))
		if got != want {
			t.Errorf("%s: %d, want %d", kind, got, want)
		}
	}
}

func TestPagesKeepRowsWithEqualTimes(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	at := time.Now().UTC().Add(-time.Hour).Truncate(time.Microsecond)
	for range 5 {
		_, err := store.AddEvent(e.ctx, e.app.Store, &store.Event{Kind: "test.page", At: at, Source: "server"})
		must(t, err)
	}
	_, err := e.app.Store.Exec(e.ctx, `INSERT INTO audit(at,actor,role,action,target,outcome,remote_ip,detail) SELECT $1,'x','-','test.page',n::text,'success','','' FROM generate_series(1,12) n`, at)
	must(t, err)
	for path, want := range map[string]int{"/events?kind=test.page&limit=2": 5, "/audit?action=test.page&limit=5": 12} {
		seen, next := map[string]bool{}, path
		for range 10 {
			items := e.ok("GET", next, nil)["items"].([]any)
			if len(items) == 0 {
				break
			}
			for _, x := range items {
				seen[fmt.Sprint(x.(M)["id"])] = true
			}
			last := items[len(items)-1].(M)
			next = path + "&before=" + last["at"].(string) + "&before_id=" + fmt.Sprint(last["id"])
		}
		if len(seen) != want {
			t.Errorf("%s: %d rows, want %d", path, len(seen), want)
		}
	}
	for _, q := range []string{"/audit?before_id=1", "/audit?before=2026-01-01T00:00:00Z&before_id=x", "/commands?before=2026-01-01T00:00:00Z&before_id=1"} {
		e.refused("operator", "GET", q, nil, 422, "invalid_field")
	}
}

func TestCutReportSaysSo(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	get := func() (*http.Response, M) {
		res := e.raw("GET", "/reports/audit?format=json", map[string]string{"Authorization": "Bearer " + e.token("operator")}, nil)
		defer res.Body.Close()
		out := M{}
		must(t, json.NewDecoder(res.Body).Decode(&out))
		return res, out
	}
	if res, out := get(); out["truncated"] != false || res.Header.Get("X-Report-Truncated") != "" {
		t.Errorf("a complete report: %v", out["truncated"])
	}
	_, err := e.app.Store.Exec(e.ctx, `INSERT INTO audit(actor,role,action,target,outcome,remote_ip,detail) SELECT 'x','-','y','','success','','' FROM generate_series(1,50000)`)
	must(t, err)
	res, out := get()
	if n := len(out["items"].([]any)); n != 50000 || out["truncated"] != true || res.Header.Get("X-Report-Truncated") != "true" {
		t.Errorf("a cut report: %d rows, truncated %v", n, out["truncated"])
	}
}

func TestParallelDeviceChangesAreAllKept(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.enroll("ubot-001", true, "")
	e.ok("POST", "/groups", M{"name": "lab"})
	e.ok("POST", "/groups", M{"name": "other"})
	for i := range 30 {
		name, group := fmt.Sprint("name ", i), []string{"lab", "other"}[i%2]
		var wg sync.WaitGroup
		for _, body := range []M{{"display_name": name}, {"group": group}} {
			wg.Go(func() { e.call("operator", "PATCH", "/devices/ubot-001", body) })
		}
		wg.Wait()
		if d := e.ok("GET", "/devices/ubot-001", nil); d["display_name"] != name || d["group"] != group {
			t.Fatalf("round %d: %v %v", i, d["display_name"], d["group"])
		}
	}
	if d := e.ok("PATCH", "/devices/ubot-001", M{"group": ""}); d["group"] != nil {
		t.Errorf("group %v", d["group"])
	}
}

func TestDamagedRequestsAreTheClientsFault(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	for path, body := range map[string]M{
		"/auth/token":        {"username": "a\x00b", "password": "x"},
		"/enrollment-tokens": {"device_id": "ubot-001", "virtual": true, "group": "a\x00"},
		"/deployments":       {"version": "1.0.0", "device_ids": []string{"a\x00"}},
		"/experiments":       {"kind": "process_kill", "device_id": "a\x00", "service": "\x00"},
	} {
		if c, out := e.call("admin", "POST", path, body); c < 400 || c >= 500 {
			t.Errorf("%s: %d %v", path, c, out)
		}
	}
	h := map[string]string{"Authorization": "Bearer " + e.token("admin"), "Content-Type": "multipart/form-data; boundary=b"}
	for _, part := range []string{"manifest", "artifact"} {
		res := e.raw("POST", "/releases", h, strings.NewReader("--b\r\nContent-Disposition: form-data; name=\""+part+"\"\r\n\r\ncut"))
		res.Body.Close()
		if res.StatusCode != 400 {
			t.Errorf("cut %s: %d", part, res.StatusCode)
		}
	}
}

// A rollout that fails again after an earlier rollback did not fail to roll back.
func TestRollbackRateCountsOnlyRollbacks(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.enroll("ubot-001", true, "")
	id := store.NewID()
	device := "ubot-001"
	for _, s := range []string{"rolling_back", "rolled_back", "pending", "downloading", "failed", "pending", "rolling_back", "failed"} {
		_, err := store.AddEvent(e.ctx, e.app.Store, &store.Event{Kind: "deployment.target", DeviceID: &device, Source: "server", Attrs: map[string]string{"deployment_id": id, "state": s}})
		must(t, err)
	}
	if r := e.ok("GET", "/experiments/summary", nil)["rollbacks"].(M); r["total"] != 2.0 || r["succeeded"] != 1.0 {
		t.Errorf("rollbacks: %v", r)
	}
}

func TestReservedDeviceTakesNoRelease(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(3, "1.0.0")
	e.refused("viewer", "PATCH", "/devices/ubot-002", M{"reserved_reason": "x"}, 403, "forbidden")
	e.refused("operator", "PATCH", "/devices/ubot-002", M{"reserved_reason": strings.Repeat("x", 201)}, 422, "invalid_field")
	d := e.ok("PATCH", "/devices/ubot-002", M{"reserved_reason": " wheel repair "})
	since := d["reserved_at"]
	if d["reserved_reason"] != "wheel repair" || d["reserved_by"] != "admin" || since == nil {
		t.Fatalf("device: %v", d)
	}
	if d = e.ok("PATCH", "/devices/ubot-002", M{"display_name": "two"}); d["reserved_at"] != since {
		t.Errorf("another change ended the reservation: %v", d["reserved_at"])
	}
	e.refused("operator", "POST", "/deployments", M{"version": "1.1.0", "device_ids": []string{"ubot-001", "ubot-002"}}, 409, "device_reserved")

	quick := func(m M) M {
		m["version"], m["soak_ms"], m["strategy"], m["concurrency"] = "1.1.0", 0, "rolling", 1
		return m
	}
	x := e.settled("deployments", e.ok("POST", "/deployments", quick(M{"all": true}))["id"].(string))
	if _, ok := targets(x)["ubot-002"]; ok || len(targets(x)) != 2 || x["state"] != "succeeded" {
		t.Errorf("deployment to all: %v", x)
	}
	if v := agents[1].Version(); v != "1.0.0" {
		t.Errorf("the reserved device runs %s", v)
	}

	// Reserved after the deployment was created, before its turn.
	e.ok("PATCH", "/devices/ubot-002", M{"reserved_reason": ""})
	id := e.ok("POST", "/deployments", quick(M{"device_ids": []string{"ubot-002"}, "scheduled_at": time.Now().Add(700 * time.Millisecond).UTC().Format(time.RFC3339Nano)}))["id"].(string)
	e.ok("PATCH", "/devices/ubot-002", M{"reserved_reason": "in use"})
	if g := targets(e.settled("deployments", id))["ubot-002"]; g["state"] != "skipped" || !strings.Contains(g["message"].(string), "in use") {
		t.Errorf("target: %v", g)
	}
	for _, n := range []string{"ubot-001", "ubot-003"} {
		e.ok("PATCH", "/devices/"+n, M{"reserved_reason": "all"})
	}
	e.refused("operator", "POST", "/deployments", M{"version": "1.0.0", "all": true}, 409, "device_reserved")
	if d = e.ok("PATCH", "/devices/ubot-002", M{"reserved_reason": ""}); d["reserved_at"] != nil || d["reserved_by"] != "" {
		t.Errorf("released device: %v", d)
	}
}

func TestCertificatesThatEndSoonRaiseAlerts(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.enroll("ubot-001", true, "")
	e.enroll("ubot-002", true, "")
	e.enroll("ubot-003", true, "")
	set := func(id string, left time.Duration) {
		_, err := e.app.Store.Exec(e.ctx, `UPDATE devices SET cert_not_after=$2 WHERE id=$1`, id, time.Now().Add(left))
		must(t, err)
	}
	set("ubot-001", 29*24*time.Hour)
	set("ubot-002", 31*24*time.Hour)
	set("ubot-003", -time.Hour)
	found := func() map[string]string {
		out := map[string]string{}
		for _, a := range e.ok("GET", "/alerts", nil)["items"].([]any) {
			if a := a.(M); a["rule"] == "certificate_expiry" {
				out[a["id"].(string)] = a["severity"].(string) + " " + a["message"].(string)
			}
		}
		return out
	}
	e.wait(3*time.Second, "two alerts", func() bool { return len(found()) == 2 })
	if f := found(); !strings.HasPrefix(f["certificate_expiry:ubot-001"], "warning ") || !strings.HasPrefix(f["certificate_expiry:ubot-003"], "critical ") || !strings.Contains(f["certificate_expiry:ubot-003"], "ended") {
		t.Errorf("alerts: %v", f)
	}
	set("ubot-001", 300*24*time.Hour)
	e.ok("POST", "/devices/ubot-003/revoke", nil)
	e.wait(3*time.Second, "the alerts to end", func() bool { return len(found()) == 0 })

	// The certificates of the server itself, here made to look short.
	e.stop()
	e.cfg.Alerts.CertWarning, e.cfg.Alerts.CertCritical = 100*24*time.Hour, 95*24*time.Hour
	e.start()
	e.wait(3*time.Second, "alerts for the server and the device CA", func() bool {
		f := found()
		return strings.HasPrefix(f["certificate_expiry:/the server"], "critical ") && strings.HasPrefix(f["certificate_expiry:/the device CA"], "critical ")
	})
}
