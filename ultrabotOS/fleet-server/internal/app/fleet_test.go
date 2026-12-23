package app_test

import (
	"bufio"
	"encoding/csv"
	"io"
	"net/http"
	"strings"
	"testing"
	"time"

	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/fakeagent"
	"ultrabotos/fleet-server/internal/store"
)

type rawStream struct {
	t  *testing.T
	st pb.Fleet_ConnectClient
}

func (e *env) open(a *fakeagent.Agent) *rawStream {
	st, err := pb.NewFleetClient(dial(e.t, e.cfg.FleetAddr, a.TLS())).Connect(e.ctx)
	must(e.t, err)
	return &rawStream{e.t, st}
}

func (r *rawStream) hello(boot string, seq uint64, started time.Time, inv *pb.Inventory) {
	must(r.t, r.st.Send(&pb.AgentMessage{Seq: seq, Body: &pb.AgentMessage_Hello{Hello: &pb.Hello{Inventory: inv,
		Info: &pb.DeviceInfo{BootId: boot, StartedAtMs: started.UnixMilli(), Virtual: true, Arch: "x86_64", Profile: "ultrabot-virtual"}}}}))
}

// next returns the first message the filter accepts.
func (r *rawStream) next(ok func(m *pb.ServerMessage) bool) *pb.ServerMessage {
	r.t.Helper()
	got := make(chan *pb.ServerMessage, 1)
	fail := make(chan error, 1)
	go func() {
		for {
			m, err := r.st.Recv()
			if err != nil {
				fail <- err
				return
			}
			if ok(m) {
				got <- m
				return
			}
		}
	}()
	select {
	case m := <-got:
		return m
	case err := <-fail:
		r.t.Fatalf("stream ended: %v", err)
	case <-time.After(5 * time.Second):
		r.t.Fatal("no such message")
	}
	return nil
}

func (r *rawStream) end() codes.Code {
	r.t.Helper()
	code := make(chan codes.Code, 1)
	go func() {
		for {
			if _, err := r.st.Recv(); err != nil {
				code <- status.Code(err)
				return
			}
		}
	}()
	select {
	case c := <-code:
		return c
	case <-time.After(5 * time.Second):
		r.t.Error("the server keeps the stream open")
		return codes.OK
	}
}

func isAck(m *pb.ServerMessage) bool     { return m.GetEventAck() != nil }
func isWelcome(m *pb.ServerMessage) bool { return m.GetWelcome() != nil }
func isCommand(m *pb.ServerMessage) bool { return m.GetCommand() != nil }

func TestDuplicateAndDelayedMessages(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	b := e.enroll("ubot-002", true, "")
	boot, started := store.NewID(), time.Now()
	s := e.open(a)
	inv := &pb.Inventory{CurrentVersion: "1.0.0", Services: []*pb.ServiceStatus{{Name: "nav-core", State: pb.ServiceState_SERVICE_HEALTHY}}}
	s.hello(boot, 5, started, inv)
	s.next(isWelcome)

	tel := func(seq uint64, cpu float64) {
		must(t, s.st.Send(&pb.AgentMessage{Seq: seq, Body: &pb.AgentMessage_Telemetry{Telemetry: &pb.Telemetry{CpuPercent: cpu, Services: inv.Services}}}))
	}
	event := func(r *rawStream, seq uint64, id, kind string) {
		must(t, r.st.Send(&pb.AgentMessage{Seq: seq, Body: &pb.AgentMessage_Event{Event: &pb.DeviceEvent{EventId: id, AtMs: time.Now().UnixMilli(), Kind: kind, Message: "a\x00b"}}}))
	}
	tel(6, 11)
	tel(8, 33)
	tel(7, 22) // delayed
	tel(8, 99) // duplicate
	id := store.NewID()
	event(s, 9, id, "service.exited")
	s.next(isAck)
	cpu := e.ok("GET", "/devices/ubot-001", nil)["telemetry"].(M)["cpu_percent"]
	if cpu != 33.0 || e.count(`SELECT count(*) FROM telemetry`) != 2 {
		t.Errorf("cpu %v, %d samples; an old message was applied", cpu, e.count(`SELECT count(*) FROM telemetry`))
	}
	event(s, 10, id, "service.exited") // resent with a new sequence number
	s.next(isAck)
	event(s, 4, id, "service.exited") // resent as it was
	s.next(isAck)
	if n := e.count(`SELECT count(*) FROM events WHERE id=$1`, id); n != 1 {
		t.Errorf("event stored %d times", n)
	}
	// A device cannot write the server's own kinds of events.
	event(s, 11, store.NewID(), "device.online")
	event(s, 12, store.NewID(), "deployment.target")
	s.next(isAck)
	s.next(isAck)
	if n := e.count(`SELECT count(*) FROM events WHERE source='device' AND kind NOT LIKE 'service.%'`); n != 0 {
		t.Error("a device forged a server event")
	}

	// One device cannot answer the command of another.
	cmd := e.ok("POST", "/devices/ubot-001/services/nav-core/restart", nil)["command"].(M)["id"].(string)
	s.next(isCommand)
	other := e.open(b)
	other.hello(store.NewID(), 1, time.Now(), nil)
	other.next(isWelcome)
	must(t, other.st.Send(&pb.AgentMessage{Seq: 2, Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: &pb.CommandUpdate{CommandId: cmd, State: pb.CommandState_COMMAND_SUCCEEDED}}}))
	other.next(func(m *pb.ServerMessage) bool { return m.GetCommandUpdateAck() != nil })
	if st := e.state("commands", cmd); st != "sent" {
		t.Errorf("command is %s after an answer from another device", st)
	}
	// The server repeats it until there is an answer, with the same id; states never go backwards.
	if again := s.next(isCommand); again.GetCommand().CommandId != cmd {
		t.Error("another command was sent")
	}
	update := func(seq uint64, st pb.CommandState) {
		must(t, s.st.Send(&pb.AgentMessage{Seq: seq, Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: &pb.CommandUpdate{CommandId: cmd, State: st, Message: st.String()}}}))
		s.next(func(m *pb.ServerMessage) bool { return m.GetCommandUpdateAck().GetState() == st })
	}
	update(13, pb.CommandState_COMMAND_SUCCEEDED)
	update(14, pb.CommandState_COMMAND_ACCEPTED)
	update(15, pb.CommandState_COMMAND_FAILED)
	if st := e.state("commands", cmd); st != "succeeded" {
		t.Errorf("command went from succeeded to %s", st)
	}

	// Streams: a stale hello is refused, a newer stream replaces the active one, an older process cannot take over.
	stale := e.open(a)
	stale.hello(boot, 3, started, nil)
	if c := stale.end(); c != codes.FailedPrecondition {
		t.Errorf("stale hello: %v", c)
	}
	older := e.open(a)
	older.hello(store.NewID(), 1, started.Add(-time.Hour), nil)
	if c := older.end(); c != codes.FailedPrecondition {
		t.Errorf("older process: %v", c)
	}
	newer := e.open(a)
	newer.hello(boot, 20, started, inv)
	newer.next(isWelcome)
	if c := s.end(); c != codes.Aborted {
		t.Errorf("replaced stream ended with %v", c)
	}
	if st := e.ok("GET", "/devices/ubot-001", nil)["status"]; st != "online" {
		t.Errorf("device is %v after its stream was replaced", st)
	}
	bad := e.open(a)
	must(t, bad.st.Send(&pb.AgentMessage{Seq: 1, Body: &pb.AgentMessage_Heartbeat{Heartbeat: &pb.Heartbeat{}}}))
	if c := bad.end(); c != codes.InvalidArgument {
		t.Errorf("stream without hello: %v", c)
	}
}

func TestPresenceAndReconciliation(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	a := e.device("ubot-001", "1.0.0")
	a.Block(true)
	e.wait(3*time.Second, "offline", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["status"] == "offline" })
	e.wait(3*time.Second, "offline alert", func() bool {
		as := e.ok("GET", "/alerts", nil)["items"].([]any)
		return len(as) == 1 && as[0].(M)["rule"] == "device_offline"
	})
	// Created while offline, delivered after the reconnection.
	cmd := e.ok("POST", "/devices/ubot-001/services/nav-core/restart", nil)["command"].(M)["id"].(string)
	time.Sleep(100 * time.Millisecond)
	if st := e.state("commands", cmd); st != "pending" {
		t.Errorf("command for an offline device is %s", st)
	}
	a.Event("service.exited", "warning", "nav-core", "", nil) // collected while disconnected
	a.Block(false)
	e.wait(3*time.Second, "command done", func() bool { return e.state("commands", cmd) == "succeeded" })
	if a.Executed(cmd) != 1 {
		t.Errorf("executed %d times", a.Executed(cmd))
	}
	if n := e.count(`SELECT count(*) FROM events WHERE kind='service.exited'`); n != 1 {
		t.Errorf("%d events after the reconnection", n)
	}
	for _, k := range []string{"device.offline", "device.online", "device.connected"} {
		if e.count(`SELECT count(*) FROM events WHERE kind=$1`, k) == 0 {
			t.Errorf("no %s event", k)
		}
	}

	// A lost command is sent again and still carried out once.
	a.Misbehave(fakeagent.Behaviour{IgnoreCommands: 2})
	cmd = e.ok("POST", "/devices/ubot-001/services/nav-core/logs", M{"max_lines": 10})["command"].(M)["id"].(string)
	e.wait(5*time.Second, "logs", func() bool { return e.state("commands", cmd) == "succeeded" })
	c := e.ok("GET", "/commands/"+cmd, nil)
	if c["attempts"].(float64) < 3 || len(c["log_lines"].([]any)) != 2 || a.Executed(cmd) != 1 {
		t.Errorf("command after losses: %v", c)
	}
	e.refused("operator", "POST", "/devices/ubot-001/services/none/restart", nil, 404, "not_found")
	e.refused("operator", "POST", "/devices/ubot-001/services/nav-core/logs", M{"max_lines": 501}, 422, "invalid_field")

	// A command that nobody takes expires, and a result that arrives late still counts.
	a.Stop()
	cmd = e.ok("POST", "/devices/ubot-001/services/nav-core/stop", nil)["command"].(M)["id"].(string)
	_, err := e.app.Store.Exec(e.ctx, `UPDATE commands SET expires_at=now()-interval '1 second' WHERE id=$1`, cmd)
	must(t, err)
	e.wait(3*time.Second, "expiry", func() bool { return e.state("commands", cmd) == "expired" })
	s := e.open(a)
	s.hello(store.NewID(), 1, time.Now(), &pb.Inventory{CurrentVersion: "1.0.0", RecentCommands: []*pb.CommandUpdate{{CommandId: cmd, State: pb.CommandState_COMMAND_SUCCEEDED}}})
	s.next(isWelcome)
	e.wait(3*time.Second, "late result", func() bool { return e.state("commands", cmd) == "succeeded" })
	// Hello carries the short form; the log lines that follow must still be stored.
	must(t, s.st.Send(&pb.AgentMessage{Seq: 2, Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: &pb.CommandUpdate{CommandId: cmd,
		State: pb.CommandState_COMMAND_SUCCEEDED, LogLines: []string{"kept"}}}}))
	s.next(func(m *pb.ServerMessage) bool { return m.GetCommandUpdateAck() != nil })
	if got := e.ok("GET", "/commands/"+cmd, nil)["log_lines"].([]any); len(got) != 1 || got[0] != "kept" {
		t.Errorf("log lines after a short result: %v", got)
	}
}

func TestStreamReportsAndViews(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	req, _ := http.NewRequest("GET", e.url("/stream"), nil)
	req.Header.Set("Authorization", "Bearer "+e.token("viewer"))
	c := e.http()
	c.Timeout = 0
	res, err := c.Do(req)
	must(t, err)
	defer res.Body.Close()
	if res.Header.Get("Content-Type") != "text/event-stream" {
		t.Fatal(res.Header)
	}
	seen := make(chan string, 1000)
	go func() {
		sc := bufio.NewScanner(res.Body)
		sc.Buffer(nil, 1<<20)
		for sc.Scan() {
			if k, ok := strings.CutPrefix(sc.Text(), "event: "); ok {
				seen <- k
			}
		}
		close(seen)
	}()
	a := e.device("ubot-001", "1.0.0")
	restart := e.ok("POST", "/devices/ubot-001/services/nav-core/restart", nil)["command"].(M)["id"].(string)
	e.wait(3*time.Second, "restart", func() bool { return e.state("commands", restart) == "succeeded" })
	a.FailService("nav-core")
	want := map[string]bool{"device": true, "event": true, "command": true, "alert": true}
	limit := time.After(5 * time.Second)
	for len(want) > 0 {
		select {
		case k := <-seen:
			delete(want, k)
		case <-limit:
			t.Fatalf("not on the stream: %v", want)
		}
	}
	var d M
	e.wait(3*time.Second, "failed health", func() bool {
		d = e.ok("GET", "/devices/ubot-001", nil)
		return d["health"] == "failed"
	})
	if d["simulated"].([]any)[0].(M)["name"] != "battery" {
		t.Errorf("device: %v", d)
	}

	e.ok("POST", "/groups", M{"name": "lab"})
	e.ok("PATCH", "/devices/ubot-001", M{"display_name": "=cmd|' /C calc'!A0", "group": "lab"})
	e.refused("operator", "PATCH", "/devices/ubot-001", M{"group": "none"}, 422, "invalid_field")
	if g := e.ok("GET", "/groups", nil)["items"].([]any)[0].(M); g["devices"] != 1.0 {
		t.Errorf("group: %v", g)
	}
	pts := e.ok("GET", "/devices/ubot-001/telemetry?range=5m", nil)["points"].([]any)
	if len(pts) == 0 || pts[0].(M)["mem_limit_bytes"] != float64(512<<20) {
		t.Errorf("telemetry: %v", pts)
	}
	o := e.ok("GET", "/overview", nil)
	if o["devices"].(M)["online"] != 1.0 || o["availability_24h_pct"] == nil || len(o["recent_incidents"].([]any)) == 0 {
		t.Errorf("overview: %v", o)
	}
	m := e.ok("GET", "/metrics/fleet?range=1h", nil)
	if m["availability_pct"] == nil || len(m["rtt"].([]any)) == 0 || m["command_latency"].(M)["count"] != 1.0 {
		t.Errorf("metrics: %v", m)
	}
	if k := e.ok("GET", "/experiments/summary", nil)["kinds"].([]any); len(k) != 10 {
		t.Errorf("%d experiment kinds", len(k))
	}
	// A name chosen by a client must not become a formula in a spreadsheet.
	e.refused("operator", "POST", "/enrollment-tokens", M{"device_id": "x"}, 403, "forbidden")
	for _, name := range []string{"audit", "deployments", "experiments", "security"} {
		r := e.raw("GET", "/reports/"+name+"?format=csv", map[string]string{"Authorization": "Bearer " + e.token("operator")}, nil)
		rows, err := csv.NewReader(r.Body).ReadAll()
		r.Body.Close()
		must(t, err)
		if r.StatusCode != 200 || len(rows) < 1 || !strings.Contains(r.Header.Get("Content-Disposition"), "attachment") {
			t.Errorf("%s: %d, %d rows", name, r.StatusCode, len(rows))
		}
		for _, row := range rows {
			for _, cell := range row {
				if strings.HasPrefix(cell, "=") || strings.HasPrefix(cell, "@") || strings.HasPrefix(cell, "+") {
					t.Errorf("%s holds a formula: %q", name, cell)
				}
			}
		}
		if j := e.ok("GET", "/reports/"+name+"?format=json", nil); j["report"] != name {
			t.Errorf("%s as JSON: %v", name, j)
		}
	}
	e.refused("operator", "GET", "/reports/audit?format=xml", nil, 422, "invalid_field")

	// Retention removes old rows and keeps the last known health state.
	before := e.count(`SELECT count(DISTINCT subject) FROM health_log`)
	must(t, e.app.Prune(e.ctx, time.Now().AddDate(1, 0, 0)))
	if e.count(`SELECT count(*) FROM telemetry WHERE at < now() - interval '2 seconds'`) != 0 || e.count(`SELECT count(DISTINCT subject) FROM health_log`) != before {
		t.Error("retention kept or removed the wrong rows")
	}
}

func TestAlertRules(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	a := e.device("ubot-001", "1.0.0")
	firing := func() map[string]bool {
		out := map[string]bool{}
		for _, x := range e.ok("GET", "/alerts", nil)["items"].([]any) {
			out[x.(M)["rule"].(string)] = true
		}
		return out
	}
	if f := firing(); len(f) != 0 {
		t.Fatalf("alerts on a healthy fleet: %v", f)
	}
	a.Measure(480<<20, 400)
	a.FailService("nav-core")
	for i := 0; i < 3; i++ {
		a.Event("service.exited", "warning", "motion-mock", "", nil)
	}
	e.wait(3*time.Second, "four alerts", func() bool {
		f := firing()
		return f["high_memory"] && f["high_rtt"] && f["service_failed"] && f["crash_loop"]
	})
	a.Measure(100<<20, 2)
	e.wait(3*time.Second, "alerts to end", func() bool { f := firing(); return !f["high_memory"] && !f["high_rtt"] && f["service_failed"] })
	res, err := e.http().Get("https://" + e.cfg.MetricsAddr + "/metrics")
	must(t, err)
	defer res.Body.Close()
	b, err := io.ReadAll(res.Body)
	must(t, err)
	if !strings.Contains(string(b), `rule="service_failed"} 1`) || !strings.Contains(string(b), `rule="high_memory"} 0`) {
		t.Error("the alert metric does not match")
	}
}
