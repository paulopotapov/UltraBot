package app_test

import (
	"fmt"
	"testing"
	"time"

	"ultrabotos/fleet-server/internal/app"
	"ultrabotos/fleet-server/internal/fakeagent"
)

func (e *env) deploy(version string, extra M) string {
	e.t.Helper()
	body := M{"version": version, "all": true, "soak_ms": 200, "health_timeout_ms": 1000, "offline_wait_ms": 1000}
	for k, v := range extra {
		if v == nil {
			delete(body, k)
		} else {
			body[k] = v
		}
	}
	code, out := e.call("operator", "POST", "/deployments", body)
	if code != 201 {
		e.t.Fatalf("deploy %s: %d %v", version, code, out)
	}
	return out["id"].(string)
}

func at(t *testing.T, v any) time.Time {
	t.Helper()
	s, _ := v.(string)
	x, err := time.Parse(time.RFC3339Nano, s)
	must(t, err)
	return x
}

func TestCanaryThenWaves(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(5, "1.0.0")
	id := e.deploy("1.1.0", M{"concurrency": 2, "soak_ms": 300})
	d := e.settled("deployments", id)
	if d["state"] != "succeeded" {
		t.Fatalf("deployment: %v", d)
	}
	waves := map[int][]M{}
	for _, x := range targets(d) {
		w := int(x["wave"].(float64))
		waves[w] = append(waves[w], x)
		if x["state"] != "succeeded" || x["from_version"] != "1.0.0" {
			t.Errorf("target: %v", x)
		}
	}
	if len(waves[0]) != 1 || len(waves[1]) != 2 || len(waves[2]) != 2 {
		t.Fatalf("waves: %v", waves)
	}
	for w := 1; w <= 2; w++ {
		for _, x := range waves[w] {
			for _, before := range waves[w-1] {
				if gap := at(t, x["started_at"]).Sub(at(t, before["finished_at"])); gap < 300*time.Millisecond {
					t.Errorf("wave %d started %v after the previous one, before the soak time", w, gap)
				}
			}
		}
	}
	for _, a := range agents {
		if a.Version() != "1.1.0" {
			t.Errorf("device runs %s", a.Version())
		}
	}
	e.refused("operator", "POST", "/deployments", M{"version": "1.1.0", "all": true}, 409, "nothing_to_do")

	// Manual rollback returns every device, also after a restart of the server.
	e.ok("POST", "/deployments/"+id+"/rollback", nil)
	e.restart()
	d = e.settled("deployments", id)
	if d["state"] != "rolled_back" {
		t.Fatalf("rollback: %v", d)
	}
	for _, a := range agents {
		if a.Version() != "1.0.0" {
			t.Errorf("device runs %s after the rollback", a.Version())
		}
	}
	e.refused("operator", "POST", "/deployments/"+id+"/rollback", nil, 409, "wrong_state")
}

func TestCanaryFailureStopsTheRollout(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.2.0", "")
	agents := e.fleet(4, "1.0.0")
	for _, a := range agents {
		a.Misbehave(fakeagent.Behaviour{Unhealthy: map[string]bool{"1.2.0": true}})
	}
	id := e.deploy("1.2.0", nil)
	d := e.settled("deployments", id)
	if d["state"] != "rolled_back" {
		t.Fatalf("deployment: %v", d)
	}
	states := map[string]int{}
	for _, x := range targets(d) {
		states[x["state"].(string)]++
	}
	if states["rolled_back"] != 1 || states["skipped"] != 3 {
		t.Errorf("targets: %v", states)
	}
	fetched := 0
	for _, a := range agents {
		fetched += a.Fetches()
		if a.Version() != "1.0.0" {
			t.Errorf("device runs %s", a.Version())
		}
	}
	if fetched != 1 {
		t.Errorf("%d devices downloaded a release that failed on the canary", fetched)
	}
	r := e.ok("GET", "/releases/1.2.0", nil)
	if r["status"] != "quarantined" || r["quarantine_reason"] == "" {
		t.Errorf("release: %v", r)
	}
	e.refused("operator", "POST", "/deployments", M{"version": "1.2.0", "all": true}, 409, "release_quarantined")
	e.refused("operator", "POST", "/deployments/"+id+"/retry", nil, 409, "release_quarantined")
	if e.count(`SELECT count(*) FROM audit WHERE actor='system' AND action IN ('release.quarantine','deployment.auto_rollback')`) != 2 {
		t.Error("the automatic decisions are not in the audit log")
	}
}

func TestLateFailureRollsBackUpdatedDevices(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.2.0", "")
	agents := e.fleet(4, "1.0.0")
	agents[3].Misbehave(fakeagent.Behaviour{Unhealthy: map[string]bool{"1.2.0": true}}) // the last one in the last wave
	id := e.deploy("1.2.0", M{"concurrency": 1})
	d := e.settled("deployments", id)
	if d["state"] != "rolled_back" {
		t.Fatalf("deployment: %v", d)
	}
	for dev, x := range targets(d) {
		if x["state"] != "rolled_back" {
			t.Errorf("%s: %v", dev, x)
		}
	}
	for i, a := range agents {
		if a.Version() != "1.0.0" {
			t.Errorf("device %d runs %s", i+1, a.Version())
		}
	}
}

func TestToleratedFailureAndRetries(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(3, "1.0.0")
	agents[1].Misbehave(fakeagent.Behaviour{Unhealthy: map[string]bool{"1.1.0": true}})
	id := e.deploy("1.1.0", M{"max_failures": 1, "max_retries": 1, "soak_ms": 0})
	d := e.settled("deployments", id)
	bad := targets(d)["ubot-002"]
	if d["state"] != "succeeded" || bad["state"] != "rolled_back" || bad["attempts"] != 2.0 {
		t.Fatalf("deployment: %v", d)
	}
	agents[1].Misbehave(fakeagent.Behaviour{})
	e.ok("POST", "/deployments/"+id+"/retry", nil)
	d = e.settled("deployments", id)
	if d["state"] != "succeeded" || targets(d)["ubot-002"]["state"] != "succeeded" || agents[1].Version() != "1.1.0" {
		t.Errorf("after the retry: %v", d)
	}
	e.refused("operator", "POST", "/deployments/"+id+"/retry", nil, 409, "nothing_to_do")
}

func TestDisconnectDuringDeployment(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Deploy.TransferTime = 15 * time.Second })
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	a := fakeagent.New(fakeagent.Options{ID: "ubot-001", EnrollAddr: e.cfg.EnrollAddr, FleetAddr: e.cfg.FleetAddr, Roots: e.roots, Keys: e.keys, Virtual: true,
		Version: "1.0.0", Step: 400 * time.Millisecond})
	must(t, a.Enroll(e.ctx, e.enrollToken("ubot-001", true, 60)))
	a.Start()
	defer a.Stop()
	gone := e.device("ubot-002", "1.0.0")
	gone.Stop()
	e.wait(3*time.Second, "devices", func() bool {
		return e.ok("GET", "/devices/ubot-001", nil)["health"] == "healthy" && e.ok("GET", "/devices/ubot-002", nil)["status"] == "offline"
	})
	id := e.deploy("1.1.0", M{"soak_ms": 0})
	e.wait(5*time.Second, "work on the device", func() bool {
		s := targets(e.ok("GET", "/deployments/"+id, nil))["ubot-001"]["state"]
		return s != "pending" && s != "dispatched"
	})
	a.Block(true)
	e.wait(3*time.Second, "offline", func() bool { return e.ok("GET", "/devices/ubot-001", nil)["status"] == "offline" })
	if s := e.state("deployments", id); s != "running" {
		t.Errorf("deployment is %s while its device is away", s)
	}
	time.Sleep(time.Second) // the device goes on by itself
	a.Block(false)
	d := e.settled("deployments", id)
	ts := targets(d)
	if d["state"] != "succeeded" || ts["ubot-001"]["state"] != "succeeded" || ts["ubot-002"]["state"] != "skipped" || a.Version() != "1.1.0" {
		t.Errorf("deployment: %v", d)
	}
	if n := e.count(`SELECT count(*) FROM commands WHERE kind='deploy'`); n != 1 {
		t.Errorf("%d deploy commands", n)
	}
}

func TestDeviceThatNeverReturns(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Deploy.TransferTime = 500 * time.Millisecond })
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	a := e.device("ubot-001", "1.0.0")
	a.Misbehave(fakeagent.Behaviour{IgnoreCommands: 1000})
	d := e.settled("deployments", e.deploy("1.1.0", M{"offline_wait_ms": 500}))
	if d["state"] != "failed" || targets(d)["ubot-001"]["state"] != "skipped" {
		t.Errorf("deployment: %v", d)
	}
	if s := e.ok("GET", "/releases/1.1.0", nil)["status"]; s != "available" {
		t.Errorf("a device that never answered made the release %v", s)
	}
}

// The server stops and starts again and again while a rollout runs. Every step must be continued, none repeated.
func TestServerRestartsDuringDeployment(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Deploy.TransferTime = 20 * time.Second })
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(4, "1.0.0")
	id := e.deploy("1.1.0", M{"concurrency": 2, "soak_ms": 100, "offline_wait_ms": 10000, "health_timeout_ms": 5000})
	restarts := 0
	for i := 0; i < 12; i++ {
		time.Sleep(time.Duration(60+i*45) * time.Millisecond) // reaches different moments of the rollout
		if ended(e.state("deployments", id)) {
			break
		}
		e.restart()
		restarts++
	}
	d := e.settled("deployments", id)
	if d["state"] != "succeeded" || restarts < 3 {
		t.Fatalf("after %d restarts: %v", restarts, d)
	}
	for i, a := range agents {
		if a.Version() != "1.1.0" {
			t.Errorf("device %d runs %s", i+1, a.Version())
		}
	}
	if n := e.count(`SELECT count(*) FROM commands WHERE kind='deploy'`); n != 4 {
		t.Errorf("%d deploy commands for 4 devices", n)
	}
	t.Logf("%d restarts", restarts)
}

func TestDeploymentControls(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	agents := e.fleet(3, "1.0.0")
	first := M{"device_ids": []string{"ubot-001", "ubot-002"}, "all": nil, "soak_ms": 60000}

	id := e.deploy("1.1.0", first)
	e.refused("operator", "POST", "/deployments", M{"version": "1.1.0", "device_ids": []string{"ubot-002", "ubot-003"}}, 409, "device_busy")
	e.refused("operator", "POST", "/experiments", M{"kind": "process_kill", "device_id": "ubot-002", "service": "nav-core"}, 409, "device_busy")
	e.wait(5*time.Second, "canary", func() bool { return targets(e.ok("GET", "/deployments/"+id, nil))["ubot-001"]["state"] == "succeeded" })
	e.ok("POST", "/deployments/"+id+"/pause", nil)
	e.refused("operator", "POST", "/deployments/"+id+"/pause", nil, 409, "wrong_state")
	e.wait(3*time.Second, "paused alert", func() bool {
		for _, a := range e.ok("GET", "/alerts", nil)["items"].([]any) {
			if a.(M)["rule"] == "deployment_paused" {
				return true
			}
		}
		return false
	})
	e.ok("POST", "/deployments/"+id+"/resume", nil)
	e.ok("POST", "/deployments/"+id+"/cancel", nil)
	d := e.settled("deployments", id)
	if d["state"] != "cancelled" || targets(d)["ubot-002"]["state"] != "skipped" || agents[1].Version() != "1.0.0" {
		t.Errorf("cancelled: %v", d)
	}
	// Rolling back a cancelled deployment touches only what it had changed.
	e.ok("POST", "/deployments/"+id+"/rollback", nil)
	if d = e.settled("deployments", id); d["state"] != "rolled_back" || agents[0].Version() != "1.0.0" {
		t.Errorf("rollback: %v", d)
	}

	// Scheduled: no device is reserved before the time, and it waits for a busy one.
	later := e.deploy("1.1.0", M{"scheduled_at": time.Now().Add(1200 * time.Millisecond).Format(time.RFC3339Nano), "soak_ms": 0})
	if s := e.state("deployments", later); s != "scheduled" {
		t.Errorf("state %s", s)
	}
	blocker := e.deploy("1.1.0", first)
	e.wait(5*time.Second, "waiting for the busy device", func() bool {
		r, _ := e.ok("GET", "/deployments/"+later, nil)["state_reason"].(string)
		return r != ""
	})
	e.ok("POST", "/deployments/"+blocker+"/cancel", nil)
	if d = e.settled("deployments", later); d["state"] != "succeeded" {
		t.Errorf("scheduled: %v", d)
	}
	for _, a := range agents {
		if a.Version() != "1.1.0" {
			t.Errorf("device runs %s", a.Version())
		}
	}

	for name, body := range map[string]M{"no target": {"version": "1.0.0"}, "two targets": {"version": "1.0.0", "all": true, "group": "x"}, "strategy": {"version": "1.0.0", "all": true, "strategy": "yolo"},
		"concurrency": {"version": "1.0.0", "all": true, "concurrency": 0}, "version": {"version": "latest", "all": true}, "past": {"version": "1.0.0", "all": true, "scheduled_at": "2020-01-01T00:00:00Z"}} {
		if c, out := e.call("operator", "POST", "/deployments", body); c != 422 {
			t.Errorf("%s: %d %v", name, c, out)
		}
	}
	e.refused("operator", "POST", "/deployments", M{"version": "7.0.0", "all": true}, 404, "not_found")
	e.refused("operator", "POST", "/deployments", M{"version": "1.0.0", "device_ids": []string{"ubot-404"}}, 404, "not_found")
}

func TestConcurrentDeploymentsNeverShareADevice(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	e.fleet(2, "1.0.0")
	token := e.token("operator")
	codes := make(chan int, 10)
	for i := 0; i < 10; i++ {
		go func() {
			req := fmt.Sprintf(`{"version":"1.1.0","device_ids":["ubot-00%d","ubot-00%d"],"soak_ms":3000}`, 1+i%2, 2-i%2)
			res := e.raw("POST", "/deployments", map[string]string{"Authorization": "Bearer " + token}, stringsReader(req))
			res.Body.Close()
			codes <- res.StatusCode
		}()
	}
	created := 0
	for i := 0; i < 10; i++ {
		switch c := <-codes; c {
		case 201:
			created++
		case 409:
		default:
			t.Errorf("status %d", c)
		}
	}
	if created != 1 {
		t.Errorf("%d deployments were created for the same devices", created)
	}
}
