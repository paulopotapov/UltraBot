package lab

import (
	"strings"
	"testing"
	"time"

	"ultrabotos/fleet-server/internal/store"
)

var t0 = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)

const dep = "11111111-1111-1111-1111-111111111111"

func ev(ms int, kind string, set ...func(*store.Event)) store.Event {
	dev := "ubot-001"
	e := store.Event{ID: kind, DeviceID: &dev, At: t0.Add(time.Duration(ms) * time.Millisecond), Kind: kind, Attrs: map[string]string{}, Source: "device"}
	for _, f := range set {
		f(&e)
	}
	return e
}
func mine(e *store.Event)                 { e.ExperimentID = "x" }
func server(e *store.Event)               { e.Source = "server" }
func svc(n string) func(*store.Event)     { return func(e *store.Event) { e.Service = n } }
func attr(k, v string) func(*store.Event) { return func(e *store.Event) { e.Attrs[k] = v } }
func on(id string) func(*store.Event)     { return func(e *store.Event) { e.DeviceID = &id } }
func target(state string) func(e *store.Event) {
	return func(e *store.Event) {
		e.Source = "server"
		e.Attrs["deployment_id"] = dep
		e.Attrs["state"] = state
		e.Attrs["from_version"] = "1.0.0"
	}
}

func TestEvaluate(t *testing.T) {
	inj, clr := ev(0, "fault.injected", mine), ev(1000, "fault.cleared", mine)
	nav := svc("nav-core")
	tests := []struct {
		name, kind, want, outcome string
		evs                       []store.Event
		detect, recover           int64
	}{
		{"kill", "process_kill", "passed", "", []store.Event{inj, ev(10, "service.exited", nav), ev(400, "service.recovered", nav)}, 10, 390},
		{"kill, exit stamped first", "process_kill", "passed", "", []store.Event{ev(-5, "service.exited", nav), inj, ev(400, "service.recovered", nav)}, 0, 405},
		{"kill, older crash is no evidence", "process_kill", "", "service.exited", []store.Event{ev(-5000, "service.exited", nav), ev(-4000, "service.recovered", nav), inj}, -1, -1},
		{"kill, other service", "process_kill", "", "service.exited", []store.Event{inj, ev(10, "service.exited", svc("motion-mock")), ev(400, "service.recovered", svc("motion-mock"))}, -1, -1},
		{"kill, not injected", "process_kill", "", "fault.injected", []store.Event{ev(10, "service.exited", nav), ev(400, "service.recovered", nav)}, -1, -1},
		{"kill, fault of another experiment", "process_kill", "", "fault.injected", []store.Event{ev(0, "fault.injected"), ev(10, "service.exited", nav), ev(400, "service.recovered", nav)}, -1, -1},
		{"kill, no recovery yet", "process_kill", "", "service.recovered", []store.Event{inj, ev(10, "service.exited", nav)}, 10, -1},
		{"kill, gave up", "process_kill", "failed", "stayed down", []store.Event{inj, ev(10, "service.exited", nav), ev(900, "service.failed", nav)}, 10, -1},
		{"hang, replaced while the fault lasts", "process_hang", "passed", "", []store.Event{inj, ev(300, "service.unhealthy", nav), ev(800, "service.recovered", nav), clr}, 300, 500},
		{"hang", "process_hang", "passed", "", []store.Event{inj, ev(1500, "service.unhealthy", nav), ev(2500, "service.recovered", nav)}, 1500, 1000},
		{"loss", "network_loss", "passed", "", []store.Event{inj, ev(1000, "fault.cleared", mine), ev(3200, "device.offline", server), ev(4000, "device.online", server)}, 3200, 3000},
		{"loss, back for a moment", "network_loss", "passed", "", []store.Event{inj, ev(3200, "device.offline", server), ev(4000, "device.online", server), ev(7500, "device.offline", server), ev(9000, "fault.cleared", mine), ev(9500, "device.online", server)}, 3200, 500},
		{"loss, never offline", "network_loss", "", "device.offline", []store.Event{inj, clr}, -1, -1},
		{"loss, end not proven", "network_loss", "", "fault.cleared", []store.Event{inj, ev(3200, "device.offline", server), ev(4000, "device.online", server)}, 3200, -1},
		{"cpu", "cpu_stress", "passed", "", []store.Event{inj, ev(500, "observed.cpu_high", mine, server), clr, ev(1500, "observed.cpu_normal", mine, server)}, 500, 500},
		{"cpu, normal before the end", "cpu_stress", "", "observed.cpu_normal", []store.Event{inj, ev(500, "observed.cpu_high", mine, server), ev(900, "observed.cpu_normal", mine, server), clr}, 500, -1},
		{"cpu, no rise", "cpu_stress", "", "observed.cpu_high", []store.Event{inj, clr, ev(1500, "observed.cpu_normal", mine, server)}, -1, -1},
		{"delay", "network_delay", "passed", "", []store.Event{inj, ev(300, "observed.rtt_high", mine, server), clr, ev(1200, "observed.rtt_normal", mine, server)}, 300, 200},
		{"memory", "memory_pressure", "passed", "", []store.Event{inj, ev(300, "observed.memory_high", mine, server), clr, ev(1200, "observed.memory_normal", mine, server)}, 300, 200},
		{"sensor", "sensor_disconnect", "passed", "", []store.Event{inj, ev(20, "sensor.disconnected"), clr, ev(1020, "sensor.reconnected")}, 20, 20},
		{"sensor, back before the end was reported", "sensor_disconnect", "passed", "", []store.Event{inj, ev(20, "sensor.disconnected"), ev(990, "sensor.reconnected"), clr}, 20, -1},
		{"corrupted", "corrupted_artifact", "passed", "", []store.Event{ev(0, "experiment.artifact_corrupted", mine, server), ev(50, "deployment.target", target("rejected")), ev(80, "observed.healthy", mine, server, attr("version", "1.0.0"))}, 50, 30},
		{"corrupted, version changed", "corrupted_artifact", "", "unchanged version", []store.Event{ev(0, "experiment.artifact_corrupted", mine, server), ev(50, "deployment.target", target("rejected")), ev(80, "observed.healthy", mine, server, attr("version", "1.1.0"))}, 50, -1},
		{"corrupted, activated", "corrupted_artifact", "failed", "activated", []store.Event{ev(0, "experiment.artifact_corrupted", mine, server), ev(50, "deployment.target", target("switching"))}, -1, -1},
		{"corrupted, rejected for another reason", "corrupted_artifact", "failed", "before any corrupted byte", []store.Event{ev(50, "deployment.target", target("rejected"))}, -1, -1},
		{"corrupted, claimed by the device", "corrupted_artifact", "", "artifact_corrupted", []store.Event{ev(0, "experiment.artifact_corrupted", mine)}, -1, -1},
		{"startup", "failed_startup", "passed", "", []store.Event{ev(0, "deployment.target", target("switching")), ev(30, "service.exited", nav), ev(60, "deployment.target", target("rolling_back")), ev(900, "deployment.target", target("rolled_back"))}, 30, 870},
		{"startup, only the end was heard", "failed_startup", "passed", "", []store.Event{ev(30, "service.exited", nav), ev(5000, "deployment.target", target("rolled_back"))}, -1, 4970},
		{"startup, no proof of the failure", "failed_startup", "", "failure of the release", []store.Event{ev(5000, "deployment.target", target("rolled_back"))}, -1, -1},
		{"startup, accepted", "failed_startup", "failed", "succeeded", []store.Event{ev(0, "deployment.target", target("switching")), ev(900, "deployment.target", target("succeeded"))}, -1, -1},
	}
	for _, c := range tests {
		t.Run(c.name, func(t *testing.T) {
			id := dep
			x := &store.Experiment{ID: "x", Kind: c.kind, Service: "nav-core", DurationMs: 1000, DeploymentID: &id, Baseline: store.Baseline{Version: "1.0.0"}}
			f := Evaluate(x, c.evs)
			got := ""
			if f.Passed {
				got = "passed"
			} else if f.Failed {
				got = "failed"
			}
			if got != c.want || !strings.Contains(f.Outcome+" "+strings.Join(f.Missing, " "), c.outcome) {
				t.Fatalf("got %q, outcome %q, missing %v", got, f.Outcome, f.Missing)
			}
			f.apply(x)
			for name, p := range map[string]struct {
				got  *int64
				want int64
			}{"detection": {x.DetectionMs, c.detect}, "recovery": {x.RecoveryMs, c.recover}} {
				if p.want < 0 && p.got != nil || p.want >= 0 && (p.got == nil || *p.got != p.want) {
					t.Errorf("%s: got %v, want %d", name, p.got, p.want)
				}
			}
		})
	}
}

func TestEvaluateServerInterruption(t *testing.T) {
	x := &store.Experiment{ID: "x", Kind: "server_interruption", DurationMs: 1000, Baseline: store.Baseline{OnlineDevices: []string{"a", "b"}}}
	evs := []store.Event{ev(-100, "device.connected", on("a")), ev(0, "server.interrupted", mine, server), ev(1100, "server.started", server), ev(1300, "device.connected", on("a"))}
	if f := Evaluate(x, evs); f.Passed || f.Failed || strings.Join(f.Missing, "") != "reconnection of b" {
		t.Errorf("one device away: %+v", f)
	}
	f := Evaluate(x, append(evs, ev(1900, "device.connected", on("b"))))
	f.apply(x)
	if !f.Passed || *x.RecoveryMs != 800 || x.DetectionMs != nil {
		t.Errorf("all back: %+v", f)
	}
	evs[2] = ev(500, "server.started", server)
	if f := Evaluate(x, evs); !f.Failed {
		t.Errorf("opened too early: %+v", f)
	}
}
