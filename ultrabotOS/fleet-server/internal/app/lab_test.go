package app_test

import (
	"errors"
	"io"
	"strings"
	"testing"
	"time"

	"ultrabotos/fleet-server/internal/app"
	"ultrabotos/fleet-server/internal/fakeagent"
)

func stringsReader(s string) io.Reader { return strings.NewReader(s) }

func (e *env) experiment(kind, device string, extra M) string {
	e.t.Helper()
	body := M{"kind": kind, "device_id": device, "duration_ms": 700}
	if strings.HasPrefix(kind, "process_") {
		body["service"] = "nav-core"
	}
	for k, v := range extra {
		body[k] = v
	}
	c, out := e.call("operator", "POST", "/experiments", body)
	if c != 201 {
		e.t.Fatalf("%s: %d %v", kind, c, out)
	}
	return out["id"].(string)
}

func (e *env) labFleet() []*fakeagent.Agent {
	e.release("1.0.0", "")
	e.release("1.1.0", "")
	e.release("1.9.0", "lab:failed-startup")
	return e.fleet(3, "1.0.0")
}

func TestExperimentsPass(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	agents := e.labFleet()
	kinds := []string{"process_kill", "process_hang", "network_loss", "network_delay", "cpu_stress", "memory_pressure", "sensor_disconnect", "corrupted_artifact", "failed_startup"}
	for i := 0; i < len(kinds); i += 3 {
		ids := map[string]string{}
		for j, k := range kinds[i:min(i+3, len(kinds))] {
			ids[k] = e.experiment(k, "ubot-00"+string(rune('1'+j)), nil)
		}
		for k, id := range ids {
			x := e.settled("experiments", id)
			if x["state"] != "passed" {
				t.Errorf("%s: %v", k, x)
				continue
			}
			if x["injected_at"] == nil || x["detection_ms"] == nil || x["recovery_ms"] == nil || x["availability_pct"] == nil || len(x["evidence"].([]any)) < 3 {
				t.Errorf("%s is incomplete: %v", k, x)
			}
			for _, ev := range x["evidence"].([]any) {
				if e.count(`SELECT count(*) FROM events WHERE id=$1`, ev) != 1 {
					t.Errorf("%s: evidence %v is not a stored event", k, ev)
				}
			}
			pct := x["availability_pct"].(float64)
			switch k {
			case "process_kill", "process_hang":
				// Up to its detection the service still counts as up, and that takes longer on a busy computer.
				if pct > 20+100*x["detection_ms"].(float64)/x["recovery_ms"].(float64) {
					t.Errorf("%s: availability %.1f%% while the service was down", k, pct)
				}
			case "cpu_stress", "memory_pressure", "network_delay", "corrupted_artifact":
				if pct != 100 {
					t.Errorf("%s: availability %.1f%% although nothing was down", k, pct)
				}
			}
			t.Logf("%-18s detection %v ms, recovery %v ms, available %.1f%%", k, x["detection_ms"], x["recovery_ms"], pct)
		}
	}
	for i, a := range agents {
		if a.Version() != "1.0.0" {
			t.Errorf("device %d runs %s", i+1, a.Version())
		}
	}
	for _, v := range []string{"1.1.0", "1.9.0"} {
		if s := e.ok("GET", "/releases/"+v, nil)["status"]; s != "available" {
			t.Errorf("a lab deployment left release %s %v", v, s)
		}
	}
	// The corruption was limited to the experiment: the same release installs normally.
	d := e.settled("deployments", e.deploy("1.1.0", M{"soak_ms": 0}))
	if d["state"] != "succeeded" {
		t.Errorf("deployment after the lab: %v", d)
	}
	for _, k := range e.ok("GET", "/experiments/summary", nil)["kinds"].([]any) {
		if k := k.(M); k["kind"] != "server_interruption" && (k["passed"] != 1.0 || k["mttr_ms"] == nil) {
			t.Errorf("summary: %v", k)
		}
	}
}

func TestExperimentsFailWithoutEvidence(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	agents := e.labFleet()
	agents[0].Misbehave(fakeagent.Behaviour{NeverRecover: true})
	agents[1].Misbehave(fakeagent.Behaviour{SilentFaults: true})
	agents[2].Misbehave(fakeagent.Behaviour{SkipChecksum: true})
	noRecovery := e.experiment("process_kill", "ubot-001", nil)
	silent := e.experiment("process_kill", "ubot-002", nil)
	accepted := e.experiment("corrupted_artifact", "ubot-003", nil)

	x := e.settled("experiments", noRecovery)
	if x["state"] != "failed" || x["detected_at"] == nil || x["recovered_at"] != nil || x["recovery_ms"] != nil || !strings.Contains(x["outcome"].(string), "service.recovered") {
		t.Errorf("service that stays down: %v", x)
	}
	if x["availability_pct"].(float64) > 10 {
		t.Errorf("availability %v of a service that stayed down", x["availability_pct"])
	}
	x = e.settled("experiments", silent)
	if x["state"] != "failed" || x["injected_at"] != nil || !strings.Contains(x["outcome"].(string), "fault.injected") {
		t.Errorf("unproven fault: %v", x)
	}
	x = e.settled("experiments", accepted)
	if x["state"] != "failed" || !strings.Contains(x["outcome"].(string), "activated") {
		t.Errorf("device that installs corrupted bytes: %v", x)
	}
	agents[1].Misbehave(fakeagent.Behaviour{RefuseFaults: true})
	x = e.settled("experiments", e.experiment("sensor_disconnect", "ubot-002", nil))
	if x["state"] != "failed" || !strings.Contains(x["outcome"].(string), "did not run the fault") {
		t.Errorf("refused fault: %v", x)
	}
}

func TestExperimentRules(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.fleet(2, "1.0.0")
	real := e.enroll("real-001", false, "1.0.0")
	real.Start()
	defer real.Stop()
	e.wait(3*time.Second, "third device", func() bool { return e.ok("GET", "/devices/real-001", nil)["health"] == "healthy" })
	kill := M{"kind": "process_kill", "device_id": "real-001", "service": "nav-core", "duration_ms": 100}
	e.refused("operator", "POST", "/experiments", kill, 403, "not_virtual")
	e.refused("operator", "POST", "/experiments", M{"kind": "server_interruption", "duration_ms": 100}, 403, "not_virtual")
	e.refused("operator", "POST", "/experiments", M{"kind": "failed_startup", "device_id": "ubot-001"}, 409, "no_release")
	e.refused("operator", "POST", "/experiments", M{"kind": "corrupted_artifact", "device_id": "ubot-001"}, 409, "no_release")
	for name, b := range map[string]M{"kind": {"kind": "motor_stop", "device_id": "ubot-001"}, "too long": {"kind": "sensor_disconnect", "device_id": "ubot-001", "duration_ms": 120001},
		"no service": {"kind": "process_kill", "device_id": "ubot-001"}, "unknown service": {"kind": "process_kill", "device_id": "ubot-001", "service": "sshd"},
		"cpu": {"kind": "cpu_stress", "device_id": "ubot-001", "magnitude": 201}, "memory": {"kind": "memory_pressure", "device_id": "ubot-001", "magnitude": 257},
		"delay": {"kind": "network_delay", "device_id": "ubot-001", "magnitude": 5001}, "no device": {"kind": "cpu_stress"}} {
		if c, out := e.call("operator", "POST", "/experiments", b); c != 422 {
			t.Errorf("%s: %d %v", name, c, out)
		}
	}
	id := e.experiment("sensor_disconnect", "ubot-001", M{"duration_ms": 1500})
	e.refused("operator", "POST", "/experiments", M{"kind": "cpu_stress", "device_id": "ubot-001"}, 409, "device_busy")
	e.release("1.1.0", "")
	e.refused("operator", "POST", "/deployments", M{"version": "1.1.0", "device_ids": []string{"ubot-001"}}, 409, "device_busy")
	e.refused("operator", "POST", "/experiments", M{"kind": "server_interruption", "duration_ms": 100}, 409, "experiment_running")
	x := e.ok("POST", "/experiments/"+id+"/abort", nil)
	if x["state"] != "aborted" || x["outcome"] != "aborted by admin" {
		t.Errorf("abort: %v", x)
	}
	e.refused("operator", "POST", "/experiments/"+id+"/abort", nil, 409, "wrong_state")
	e.wait(3*time.Second, "the fault to be cancelled", func() bool {
		return e.count(`SELECT count(*) FROM commands WHERE kind='cancel_fault' AND state='succeeded'`) == 1
	})
}

func TestExperimentSurvivesRestart(t *testing.T) {
	t.Parallel()
	e := newEnv(t, func(c *app.Config) { c.Lab.RecoveryDeadline = 8 * time.Second })
	e.labFleet()
	cpu := e.experiment("cpu_stress", "ubot-001", M{"duration_ms": 2000})
	loss := e.experiment("network_loss", "ubot-002", M{"duration_ms": 2000})
	start := e.experiment("failed_startup", "ubot-003", nil)
	e.wait(3*time.Second, "detection", func() bool {
		return e.ok("GET", "/experiments/"+cpu, nil)["detected_at"] != nil && e.ok("GET", "/devices/ubot-002", nil)["status"] == "offline"
	})
	e.restart()
	for _, id := range []string{cpu, loss, start} {
		if x := e.settled("experiments", id); x["state"] != "passed" {
			t.Errorf("after the restart: %v", x)
		}
	}
}

func TestServerInterruption(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	agents := e.fleet(3, "1.0.0")
	run := func(want string) M {
		id := e.experiment("server_interruption", "ubot-001", M{"duration_ms": 1200})
		var err error
		select {
		case err = <-e.ended:
		case <-time.After(5 * time.Second):
			t.Fatal("the server did not stop")
		}
		if !errors.Is(err, app.ErrInterrupted) {
			t.Fatalf("the server ended with %v", err)
		}
		e.cancel()
		if want == "failed" {
			agents[2].Stop()
		}
		began := time.Now()
		e.start() // what the container runtime does
		if closed := time.Since(began); closed < 700*time.Millisecond {
			t.Errorf("the server opened again after %v", closed)
		}
		return e.settled("experiments", id)
	}
	x := run("passed")
	if x["state"] != "passed" || x["recovery_ms"] == nil || len(x["evidence"].([]any)) != 5 || x["availability_pct"].(float64) > 60 {
		t.Errorf("interruption: %v", x)
	}
	if gap := at(t, x["cleared_at"]).Sub(at(t, x["injected_at"])); gap < 1200*time.Millisecond {
		t.Errorf("closed for %v", gap)
	}
	x = run("failed")
	if x["state"] != "failed" || !strings.Contains(x["outcome"].(string), "ubot-003") {
		t.Errorf("a device that does not return: %v", x)
	}
}
