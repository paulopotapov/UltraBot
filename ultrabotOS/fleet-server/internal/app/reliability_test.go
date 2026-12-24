package app_test

import (
	"bytes"
	"encoding/json"
	"fmt"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/app"
	"ultrabotos/fleet-server/internal/fakeagent"
	"ultrabotos/fleet-server/internal/store"
)

// slow is a device that needs a visible time for each step of an update.
func (e *env) slow(id string, step time.Duration) *fakeagent.Agent {
	e.t.Helper()
	a := fakeagent.New(fakeagent.Options{ID: id, EnrollAddr: e.cfg.EnrollAddr, FleetAddr: e.cfg.FleetAddr, Roots: e.roots, Keys: e.keys, Virtual: true,
		Version: "1.0.0", Step: step})
	must(e.t, a.Enroll(e.ctx, e.enrollToken(id, true, 60)))
	a.Start()
	e.t.Cleanup(a.Stop)
	e.wait(5*time.Second, id, func() bool { return e.ok("GET", "/devices/"+id, nil)["health"] == "healthy" })
	return a
}

func (e *env) twoReleases() {
	e.t.Helper()
	e.release("1.0.0", "")
	e.release("1.1.0", "")
}

func (e *env) available(version string) {
	e.t.Helper()
	if r := e.ok("GET", "/releases/"+version, nil); r["status"] != "available" {
		e.t.Errorf("release %s is %v: %v", version, r["status"], r["quarantine_reason"])
	}
}

func TestServerOutagePastTheDeadlineIsNoFailure(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Deploy.TransferTime = 500 * time.Millisecond })
	e.twoReleases()
	a := e.slow("ubot-001", 400*time.Millisecond)
	id := e.deploy("1.1.0", nil)
	e.wait(3*time.Second, "installation", func() bool { return e.target(id, "ubot-001")["state"] == "installing" })
	e.stop()
	time.Sleep(3 * time.Second)
	a.Block(true) // still in its pause between two attempts to connect
	e.start()
	time.Sleep(200 * time.Millisecond)
	a.Block(false)
	if d := e.settled("deployments", id); d["state"] != "succeeded" {
		t.Errorf("deployment: %v %v", d["state"], d["state_reason"])
	}
	e.available("1.1.0")
}

func TestDatabaseOutagePastTheDeadlineIsNoFailure(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) {
		c.Deploy.TransferTime, c.Deploy.Pause = 500*time.Millisecond, 500*time.Millisecond
	})
	e.twoReleases()
	e.slow("ubot-001", 400*time.Millisecond)
	id := e.deploy("1.1.0", nil)
	e.wait(3*time.Second, "installation", func() bool { return e.target(id, "ubot-001")["state"] == "installing" })
	tx, err := e.app.Store.Begin(e.ctx)
	must(t, err)
	_, err = tx.Exec(e.ctx, `LOCK TABLE deployments, devices IN ACCESS EXCLUSIVE MODE`)
	must(t, err)
	time.Sleep(3 * time.Second)
	must(t, tx.Rollback(e.ctx))
	if d := e.settled("deployments", id); d["state"] != "succeeded" {
		t.Errorf("deployment: %v %v", d["state"], d["state_reason"])
	}
	e.available("1.1.0")
}

func TestCanaryThatIsGoneAfterARestartDoesNotCount(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Fleet.Reconnect = 2 * time.Second })
	e.twoReleases()
	a := e.slow("ubot-001", 50*time.Millisecond)
	e.slow("ubot-002", 50*time.Millisecond)
	id := e.deploy("1.1.0", M{"soak_ms": 1000, "offline_wait_ms": 30000})
	e.wait(5*time.Second, "canary", func() bool {
		return e.count(`SELECT count(*) FROM deployment_targets WHERE healthy_since IS NOT NULL`) == 1
	})
	e.stop()
	a.Stop()
	time.Sleep(1200 * time.Millisecond)
	e.start()
	time.Sleep(3500 * time.Millisecond) // the soak would pass well before the device is marked offline
	if n := e.count(`SELECT count(*) FROM commands WHERE kind='deploy' AND deployment_id=$1`, id); n != 1 {
		t.Errorf("%d deploy commands, although the canary was not seen healthy", n)
	}
}

func TestLongWaitForADeviceIsNotHeldAgainstTheRelease(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Deploy.TransferTime = 200 * time.Millisecond })
	e.twoReleases()
	a := e.device("ubot-001", "1.0.0")
	a.Misbehave(fakeagent.Behaviour{IgnoreCommands: 1000}) // sent, but never arrives
	id := e.deploy("1.1.0", M{"offline_wait_ms": 2500, "max_retries": 1, "health_timeout_ms": 1000})
	d := e.settled("deployments", id)
	if s := targets(d)["ubot-001"]; s["state"] != "skipped" || s["attempts"] != 2. {
		t.Errorf("target: %v", s)
	}
	if n := e.count(`SELECT count(*) FROM commands WHERE finished_at IS NULL`); n != 0 {
		t.Errorf("%d commands are still open", n)
	}
	e.available("1.1.0")
}

func TestUnsentCommandIsRetried(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.twoReleases()
	d := e.rawDevice(e.enroll("ubot-001", true, ""), "1.0.0")
	d.beat()
	id := e.deploy("1.1.0", M{"max_retries": 1, "offline_wait_ms": 5000})
	e.wait(3*time.Second, "command", func() bool { return e.count(`SELECT count(*) FROM commands WHERE deployment_id=$1`, id) == 1 })
	_, err := e.app.Store.Exec(e.ctx, `UPDATE commands SET state='expired', sent_at=NULL, finished_at=now()`)
	must(t, err)
	e.wait(3*time.Second, "second attempt", func() bool { return e.count(`SELECT count(*) FROM commands WHERE deployment_id=$1`, id) == 2 })
}

// A rollback is owed to every device, also to one that comes back long after the others are done.
func TestOfflineDeviceIsRolledBackWhenItReturns(t *testing.T) {
	t.Parallel()
	for _, open := range []bool{false, true} {
		t.Run(fmt.Sprintf("open=%t", open), func(t *testing.T) {
			t.Parallel()
			e := newEnv(t, func(c *app.Config) { c.Deploy.CommandTTL = 300 * time.Millisecond })
			e.twoReleases()
			a := e.slow("ubot-001", 50*time.Millisecond)
			id := e.deploy("1.1.0", M{"offline_wait_ms": 300, "health_timeout_ms": 1000})
			if d := e.settled("deployments", id); d["state"] != "succeeded" {
				t.Fatalf("deployment: %v", d)
			}
			a.Block(true)
			e.wait(5*time.Second, "offline", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["status"] == "offline" })
			e.ok("POST", "/deployments/"+id+"/rollback", nil)
			if d := e.settled("deployments", id); d["state"] != "failed" || a.Version() != "1.1.0" {
				t.Fatalf("rollback without the device: %v, it runs %s", d["state"], a.Version())
			}
			if open { // as if another device were still being rolled back
				_, err := e.app.Store.Exec(e.ctx, `UPDATE deployment_targets SET active=true`)
				must(t, err)
				_, err = e.app.Store.Exec(e.ctx, `UPDATE deployments SET state='paused', finished_at=NULL`)
				must(t, err)
				_, err = e.app.Store.Exec(e.ctx, `UPDATE deployments SET state='rolling_back'`)
				must(t, err)
			}
			a.Block(false)
			e.wait(5*time.Second, "return to the previous version", func() bool { return a.Version() == "1.0.0" && e.state("deployments", id) == "rolled_back" })
			a.Block(true)
			time.Sleep(200 * time.Millisecond)
			a.Block(false)
			time.Sleep(500 * time.Millisecond)
			if n := e.count(`SELECT count(*) FROM commands WHERE kind='rollback'`); n != 2 {
				t.Errorf("%d rollback commands", n)
			}
		})
	}
}

func TestFailedRollbackIsNotRepeated(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.twoReleases()
	d := e.rawDevice(e.enroll("ubot-001", true, ""), "1.0.0")
	d.beat()
	id := e.deploy("1.1.0", nil)
	c := d.deploy()
	d.answer(c.CommandId, pb.CommandState_COMMAND_ACCEPTED, "")
	d.phase(id, pb.DeploymentPhase_DEPLOY_SUCCEEDED, time.Now())
	d.answer(c.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "")
	e.wait(3*time.Second, "update", func() bool { return e.target(id, "ubot-001")["state"] == "succeeded" })
	e.ok("POST", "/deployments/"+id+"/rollback", nil)
	r := d.next(isCommand).GetCommand()
	d.answer(r.CommandId, pb.CommandState_COMMAND_FAILED, "no space")
	if x := e.settled("deployments", id); x["state"] != "failed" {
		t.Fatalf("deployment: %v", x)
	}
	d.phase(id, pb.DeploymentPhase_DEPLOY_SUCCEEDED, time.Now().Add(time.Second))
	time.Sleep(500 * time.Millisecond)
	if n := e.count(`SELECT count(*) FROM commands WHERE kind='rollback'`); n != 1 || e.state("deployments", id) != "failed" {
		t.Errorf("%d rollback commands, deployment %s", n, e.state("deployments", id))
	}
}

func TestRollbackSeesAnUpdateFoundInTheSameStep(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.twoReleases()
	d := e.rawDevice(e.enroll("ubot-001", true, ""), "1.0.0")
	d.beat()
	id := e.deploy("1.1.0", M{"soak_ms": 0, "health_timeout_ms": 5000})
	c := d.deploy()
	d.answer(c.CommandId, pb.CommandState_COMMAND_ACCEPTED, "")
	e.ok("POST", "/deployments/"+id+"/rollback", nil)
	d.answer(c.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "") // its deployment update is lost
	e.wait(5*time.Second, "rollback command", func() bool { return e.count(`SELECT count(*) FROM commands WHERE kind='rollback'`) == 1 })
}

func TestDurationOfARollbackStartsWithTheRollback(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.twoReleases()
	e.device("ubot-001", "1.0.0")
	id := e.deploy("1.1.0", nil)
	e.settled("deployments", id)
	_, err := e.app.Store.Exec(e.ctx, `UPDATE deployments SET created_at=created_at-interval '2 days', started_at=started_at-interval '2 days', finished_at=finished_at-interval '2 days'`)
	must(t, err)
	e.ok("POST", "/deployments/"+id+"/rollback", nil)
	e.settled("deployments", id)
	ds := e.ok("GET", "/metrics/fleet?range=1h", nil)["deployment_durations"].([]any)
	if len(ds) != 1 || ds[0].(M)["duration_ms"].(float64) > 60000 {
		t.Errorf("durations: %v", ds)
	}
}

func TestAbortedCorruptionNeverInstallsTheRelease(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	agents := e.labFleet()
	agents[0].Misbehave(fakeagent.Behaviour{IgnoreCommands: 1})
	x := e.experiment("corrupted_artifact", "ubot-001", nil)
	time.Sleep(100 * time.Millisecond)
	e.ok("POST", "/experiments/"+x+"/abort", nil)
	id := e.ok("GET", "/experiments/"+x, nil)["deployment_id"].(string)
	e.settled("deployments", id)
	time.Sleep(time.Second)
	if v := agents[0].Version(); v != "1.0.0" {
		t.Errorf("the device runs %s", v)
	}
}

func TestManyAbortsDoNotBlockTheServer(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.labFleet()
	x := e.experiment("process_hang", "ubot-001", M{"duration_ms": 20000})
	done := make(chan struct{})
	go func() {
		var wg sync.WaitGroup
		for range 64 {
			wg.Go(func() { e.app.Lab.Abort(e.ctx, x, "me") })
		}
		wg.Wait()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(10 * time.Second):
		t.Fatal("the aborts hang")
	}
	e.ok("GET", "/overview", nil)
}

func TestCommandsKeepTheirOrder(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	inv := &pb.Inventory{CurrentVersion: "1.0.0", Services: []*pb.ServiceStatus{{Name: "nav-core", State: pb.ServiceState_SERVICE_HEALTHY}}}
	seq, boot, started := uint64(1), store.NewID(), time.Now()
	for round := range 60 {
		s := e.open(a)
		s.hello(boot, seq, started, inv)
		seq++
		s.next(isWelcome)
		s.st.CloseSend()
		s.end()
		var want, got []string
		for _, op := range []string{"stop", "start", "restart"} {
			want = append(want, e.ok("POST", "/devices/ubot-001/services/nav-core/"+op, nil)["command"].(M)["id"].(string))
		}
		// Rows that moved to other places in the table are what made the order change.
		_, err := e.app.Store.Exec(e.ctx, `VACUUM ANALYZE commands`)
		must(t, err)
		s = e.open(a)
		s.hello(boot, seq, started, inv)
		seq++
		for range want {
			got = append(got, s.next(isCommand).GetCommand().CommandId)
		}
		for _, id := range got {
			must(t, s.st.Send(&pb.AgentMessage{Seq: seq, Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: &pb.CommandUpdate{CommandId: id,
				State: pb.CommandState_COMMAND_SUCCEEDED, LogLines: []string{strings.Repeat("log line ", (round*37)%170)}}}}))
			seq++
			s.next(func(m *pb.ServerMessage) bool { return m.GetCommandUpdateAck() != nil })
		}
		s.st.CloseSend()
		s.end()
		if !slices.Equal(want, got) {
			t.Fatalf("round %d: sent in the order %v, want %v", round, got, want)
		}
	}
}

func TestLateResultReplacesTheExpiry(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.device("ubot-001", "1.0.0")
	a.Stop()
	mk := func(sql string) string {
		id := e.ok("POST", "/devices/ubot-001/services/nav-core/stop", nil)["command"].(M)["id"].(string)
		_, err := e.app.Store.Exec(e.ctx, `UPDATE commands SET `+sql+` WHERE id=$1`, id)
		must(t, err)
		return id
	}
	ids := []string{mk(`expires_at=now()-interval '1 second'`), mk(`state='accepted', accepted_at=now(), expires_at=now()-interval '16 minutes'`)}
	e.wait(3*time.Second, "expiry", func() bool {
		return e.state("commands", ids[0]) == "expired" && e.state("commands", ids[1]) == "expired"
	})
	s := e.open(a)
	s.hello(store.NewID(), 1, time.Now(), &pb.Inventory{CurrentVersion: "1.0.0"})
	s.next(isWelcome)
	for i, id := range ids {
		must(t, s.st.Send(&pb.AgentMessage{Seq: uint64(i + 2), Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: &pb.CommandUpdate{CommandId: id,
			State: pb.CommandState_COMMAND_SUCCEEDED, Message: "nav-core is STOPPED"}}}))
		s.next(func(m *pb.ServerMessage) bool { return m.GetCommandUpdateAck() != nil })
		if st := e.state("commands", id); st != "succeeded" {
			t.Errorf("command %d is %s", i, st)
		}
	}
	if m := e.metrics(); !strings.Contains(m, `ubos_commands_total{kind="service",state="expired"} 2`) ||
		strings.Contains(m, `ubos_commands_total{kind="service",state="succeeded"}`) {
		t.Error("a command was counted twice")
	}
}

func TestManifestsThatWouldBreakTheServerAreRefused(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	raw := readParts(t, e.pack("1.1.0", "NOTE"))
	for name, r := range map[string][2]string{
		"not UTF-8": {"NOTE", "caf\xe9"}, "half a character": {"NOTE", `\ud800`}, "NUL": {`"x86_64"`, `"x86\u0000"`},
		"key in capitals": {`"services"`, `"Services"`}, "key twice": {`"notes"`, `"notes":"","notes"`},
	} {
		p := map[string][]byte{"artifact": raw["artifact"], "manifest": bytes.Replace(raw["manifest"], []byte(r[0]), []byte(r[1]), 1)}
		p["signature"] = e.sign(p["manifest"])
		if s, out := e.uploadParts(p); s != 422 || code(out) != "manifest_invalid" {
			t.Errorf("%s: %d %v", name, s, out)
		}
	}
	if n := e.count(`SELECT count(*) FROM releases`); n != 1 {
		t.Errorf("%d releases are stored", n)
	}
	// One that an earlier version of the server let in must not keep this one from working.
	for i, m := range []string{"caf\xe9", `{"services":"x"}`, `{"arch":"\u0000"}`} {
		_, err := e.app.Store.Exec(e.ctx, `INSERT INTO releases(version,name,notes,manifest,signature,key_id,signature_valid,sha256,size,uploaded_by)
			VALUES ($1,'x','',$2,'','k',true,'',1,'admin')`, fmt.Sprintf("9.0.%d", i), []byte(m))
		must(t, err)
	}
	e.restart()
	for _, p := range []string{"/overview", "/metrics/fleet", "/releases/1.0.0"} {
		e.ok("GET", p, nil)
	}
	if n := len(e.ok("GET", "/releases", nil)["items"].([]any)); n != 4 {
		t.Errorf("%d releases are listed", n)
	}
}

func TestSignInDoesNotRememberImpossibleNames(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	try := func(name string) int {
		body, _ := json.Marshal(M{"username": name, "password": "wrong password"})
		res := e.raw("POST", "/auth/token", nil, bytes.NewReader(body))
		res.Body.Close()
		return res.StatusCode
	}
	if c := try("a\x00"); c != 401 {
		t.Errorf("name with NUL: %d", c)
	}
	for range 5 {
		try("viewer")
	}
	// A name that is already blocked takes nothing from the budget of the address.
	for range 60 {
		if c := try("viewer"); c != 429 {
			t.Fatalf("blocked name: %d", c)
		}
	}
	if c := try("operator"); c != 401 {
		t.Errorf("another name of the same address: %d", c)
	}
	for range 60 {
		try(strings.Repeat("x", 1000))
	}
	if c := try("someone"); c != 429 {
		t.Errorf("the address is not limited: %d", c)
	}
}

func TestNoSessionFromAnOldPassword(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	for i := range 8 {
		u := fmt.Sprintf("user%d", i)
		e.ok("POST", "/users", M{"username": u, "password": password, "role": "admin"})
		var wg sync.WaitGroup
		tokens := make(chan string, 4)
		for j := range 4 {
			wg.Go(func() {
				time.Sleep(time.Duration(j*15) * time.Millisecond)
				res := e.raw("POST", "/auth/token", nil, strings.NewReader(fmt.Sprintf(`{"username":%q,"password":%q}`, u, password)))
				defer res.Body.Close()
				var o struct{ Token string }
				json.NewDecoder(res.Body).Decode(&o)
				tokens <- o.Token
			})
		}
		e.ok("PATCH", "/users/"+u, M{"password": "a brand new password"})
		wg.Wait()
		close(tokens)
		for k := range tokens {
			if k == "" {
				continue
			}
			res := e.raw("GET", "/users", map[string]string{"Authorization": "Bearer " + k}, nil)
			res.Body.Close()
			if res.StatusCode != 401 {
				t.Errorf("%s: a session from the old password still works", u)
			}
		}
	}
}

// Whoever has a revoked device may also have a token that was made for it before.
func TestOldTokenDoesNotUndoARevocation(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	a := e.enroll("ubot-001", true, "")
	old := e.enrollToken("ubot-001", true, 60)
	e.ok("POST", "/devices/ubot-001/revoke", nil)
	if err := a.Enroll(e.ctx, old); err == nil {
		t.Fatal("a token from before the revocation was accepted")
	}
	if n := e.count(`SELECT count(*) FROM devices WHERE revoked_at IS NOT NULL`); n != 1 {
		t.Fatal("the device is admitted again")
	}
	if n := e.count(`SELECT count(*) FROM audit WHERE action='device.enroll' AND outcome='denied' AND detail LIKE '%older than the revocation%'`); n != 1 {
		t.Errorf("%d audit entries name the reason", n)
	}
	must(t, a.Enroll(e.ctx, e.enrollToken("ubot-001", true, 60)))
	a.Start()
	t.Cleanup(a.Stop)
	e.wait(3*time.Second, "the device to return", func() bool { return e.metric(`ubos_device_online{device="ubot-001"} 1`) })
	e.restart()
	e.wait(5*time.Second, "the device after a restart", func() bool { return e.metric(`ubos_device_online{device="ubot-001"} 1`) })
}

func TestCrashLoopWithAWrongDeviceClock(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	for _, id := range []string{"slow-clock", "was-away", "mixed"} {
		e.device(id, "1.0.0")
	}
	exits := func(device, times string) {
		if _, err := e.app.Store.Exec(e.ctx, `INSERT INTO events(id,device_id,at,kind,severity,service,source)
			SELECT gen_random_uuid()::text, $1, x, 'service.exited', 'warning', 'motion-mock', 'device' FROM `+times+` x`, device); err != nil {
			t.Fatal(err)
		}
	}
	exits("slow-clock", `generate_series(now() - interval '1 day', now() - interval '1 day' + interval '20 s', interval '10 s')`)
	exits("was-away", `generate_series(now() - interval '3 hours', now(), interval '30 min')`)
	exits("mixed", `generate_series(now() - interval '3 hours', now() - interval '1 hour', interval '30 min')`)
	exits("mixed", `generate_series(now() - interval '20 s', now(), interval '10 s')`)
	loops := func() (out []string) {
		for _, x := range e.ok("GET", "/alerts", nil)["items"].([]any) {
			if a := x.(M); a["rule"] == "crash_loop" {
				out = append(out, a["device_id"].(string))
			}
		}
		slices.Sort(out)
		return
	}
	e.wait(3*time.Second, "two loops", func() bool { return len(loops()) >= 2 })
	time.Sleep(500 * time.Millisecond)
	if got := loops(); !slices.Equal(got, []string{"mixed", "slow-clock"}) {
		t.Errorf("crash loops of %v", got)
	}
}
