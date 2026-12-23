package lab

import (
	"fmt"
	"slices"
	"strconv"
	"strings"
	"time"

	"ultrabotos/fleet-server/internal/store"
)

// Finding is what the recorded events prove about an experiment. Nothing in it comes from what was requested.
type Finding struct {
	Injected, Detected, Cleared, Recovered *time.Time
	Evidence                               []string
	Passed, Failed                         bool
	Outcome                                string
	Missing                                []string
	unseen                                 bool // the moment of the fault itself was not observed
}

type trail struct {
	x   *store.Experiment
	evs []store.Event
	f   Finding
}

// find returns the first event at or after a time that satisfies the condition.
func (t *trail) find(after time.Time, ok func(e *store.Event) bool) *store.Event {
	for i := range t.evs {
		if e := &t.evs[i]; !e.At.Before(after) && ok(e) {
			return e
		}
	}
	return nil
}

// note records an event as evidence and stores its time.
func (t *trail) note(at **time.Time, e *store.Event) bool {
	if e == nil {
		return false
	}
	when := e.At
	*at = &when
	t.f.Evidence = append(t.f.Evidence, e.ID)
	return true
}

func (t *trail) mine(kind string) func(e *store.Event) bool {
	return func(e *store.Event) bool { return e.Kind == kind && e.ExperimentID == t.x.ID }
}

func (t *trail) need(at *time.Time, what string) {
	if at == nil {
		t.f.Missing = append(t.f.Missing, what)
	}
}

func (t *trail) fail(format string, args ...any) Finding {
	t.f.Failed, t.f.Outcome = true, fmt.Sprintf(format, args...)
	return t.f
}

func oneOf(kinds ...string) func(e *store.Event) bool {
	return func(e *store.Event) bool {
		for _, k := range kinds {
			if e.Kind == k {
				return true
			}
		}
		return false
	}
}

// The device takes the time of a fault just before or after acting, so its consequence may carry a slightly earlier time.
const clockSlack = 100 * time.Millisecond

// Evaluate reads the events of the device (of the fleet for server_interruption), ordered by time.
func Evaluate(x *store.Experiment, evs []store.Event) Finding {
	t := &trail{x: x, evs: evs}
	switch x.Kind {
	case "corrupted_artifact":
		return t.corruptedArtifact()
	case "failed_startup":
		return t.failedStartup()
	case "server_interruption":
		return t.serverInterruption()
	}
	return t.fault()
}

func (t *trail) fault() Finding {
	x := t.x
	inj := t.find(time.Time{}, t.mine("fault.injected"))
	if !t.note(&t.f.Injected, inj) {
		t.f.Missing = []string{"fault.injected from the device"}
		return t.f
	}
	if ms, err := strconv.ParseInt(inj.Attrs["at_ms"], 10, 64); err == nil {
		if at := time.UnixMilli(ms).UTC(); at.Before(inj.At) && inj.At.Sub(at) < time.Minute {
			t.f.Injected = &at
		}
	}
	start := t.f.Injected.Add(-clockSlack)
	t.note(&t.f.Cleared, t.find(start, t.mine("fault.cleared")))

	service := func(kinds ...string) func(e *store.Event) bool {
		is := oneOf(kinds...)
		return func(e *store.Event) bool { return e.Service == x.Service && is(e) }
	}
	var detect, recovered func(e *store.Event) bool
	var detectName, recoverName string
	untilCleared := true // recovery counts only after the fault itself has ended
	switch x.Kind {
	case "process_kill":
		detect, detectName = service("service.exited"), "service.exited"
		recovered, recoverName, untilCleared = service("service.recovered"), "service.recovered", false
	case "process_hang":
		detect, detectName = service("service.unhealthy", "service.exited"), "service.unhealthy"
		recovered, recoverName, untilCleared = service("service.recovered"), "service.recovered", false
	case "sensor_disconnect":
		detect, detectName = oneOf("sensor.disconnected"), "sensor.disconnected"
		recovered, recoverName, untilCleared = oneOf("sensor.reconnected"), "sensor.reconnected", false
	case "network_loss":
		detect, detectName = oneOf("device.offline"), "device.offline"
		recovered, recoverName, untilCleared = oneOf("device.online"), "device.online", false
	case "network_delay":
		high := t.mine("observed.rtt_high")
		detect, detectName = func(e *store.Event) bool { return high(e) || e.Kind == "device.offline" }, "observed.rtt_high"
		recovered, recoverName = t.mine("observed.rtt_normal"), "observed.rtt_normal"
	case "cpu_stress":
		detect, detectName = t.mine("observed.cpu_high"), "observed.cpu_high"
		recovered, recoverName = t.mine("observed.cpu_normal"), "observed.cpu_normal"
	case "memory_pressure":
		detect, detectName = t.mine("observed.memory_high"), "observed.memory_high"
		recovered, recoverName = t.mine("observed.memory_normal"), "observed.memory_normal"
	default:
		return t.fail("unknown experiment kind %s", x.Kind)
	}
	if t.note(&t.f.Detected, t.find(start, detect)) {
		from := *t.f.Detected
		if untilCleared && t.f.Cleared != nil && t.f.Cleared.After(from) {
			from = *t.f.Cleared
		}
		if !untilCleared && t.f.Cleared != nil && lasting(x.Kind) {
			// What was back for a moment and lost again while the fault lasted has not recovered yet.
			for i := range t.evs {
				if e := &t.evs[i]; e.At.After(from) && !e.At.After(*t.f.Cleared) && detect(e) {
					from = e.At
				}
			}
		}
		if !untilCleared || t.f.Cleared != nil {
			t.note(&t.f.Recovered, t.find(from, recovered))
		}
		if strings.HasPrefix(x.Kind, "process_") && t.f.Recovered == nil {
			if e := t.find(from, service("service.failed")); e != nil {
				t.f.Evidence = append(t.f.Evidence, e.ID)
				return t.fail("the restart budget ran out and the service stayed down")
			}
		}
	}
	t.need(t.f.Detected, detectName)
	if x.Kind != "process_kill" && x.Kind != "process_hang" {
		t.need(t.f.Cleared, "fault.cleared")
	}
	t.need(t.f.Recovered, recoverName)
	return t.done()
}

func (t *trail) done() Finding {
	if len(t.f.Missing) > 0 {
		return t.f
	}
	t.f.Passed = true
	if t.f.Outcome == "" {
		t.f.Outcome = "fault observed, detected and recovered"
	}
	return t.f
}

func (t *trail) target(states ...string) func(e *store.Event) bool {
	return func(e *store.Event) bool {
		if e.Kind != "deployment.target" || e.Source != "server" || t.x.DeploymentID == nil || e.Attrs["deployment_id"] != *t.x.DeploymentID {
			return false
		}
		for _, s := range states {
			if e.Attrs["state"] == s {
				return true
			}
		}
		return false
	}
}

func (t *trail) corruptedArtifact() Finding {
	corrupted := t.find(time.Time{}, func(e *store.Event) bool {
		return e.Kind == "experiment.artifact_corrupted" && e.Source == "server" && e.ExperimentID == t.x.ID
	})
	if e := t.find(time.Time{}, t.target("switching", "health_check", "succeeded", "rolling_back", "rolled_back")); e != nil {
		t.note(&t.f.Injected, corrupted)
		t.f.Evidence = append(t.f.Evidence, e.ID)
		return t.fail("the device activated the release instead of rejecting it")
	}
	if e := t.find(time.Time{}, t.target("failed", "skipped")); e != nil {
		t.f.Evidence = append(t.f.Evidence, e.ID)
		return t.fail("the deployment ended as %s: %s", e.Attrs["state"], e.Message)
	}
	rejected := t.find(time.Time{}, t.target("rejected"))
	if !t.note(&t.f.Injected, corrupted) {
		if rejected != nil {
			t.f.Evidence = append(t.f.Evidence, rejected.ID)
			return t.fail("the device rejected the release before any corrupted byte was sent: %s", rejected.Message)
		}
		t.f.Missing = []string{"experiment.artifact_corrupted"}
		return t.f
	}
	if t.note(&t.f.Detected, rejected) {
		t.note(&t.f.Recovered, t.find(*t.f.Detected, func(e *store.Event) bool {
			return t.mine("observed.healthy")(e) && e.Attrs["version"] == t.x.Baseline.Version
		}))
	}
	t.need(t.f.Detected, "rejection by the device")
	t.need(t.f.Recovered, "healthy telemetry on the unchanged version "+t.x.Baseline.Version)
	t.f.Outcome = "the device rejected the corrupted artifact and still runs " + t.x.Baseline.Version
	return t.done()
}

func (t *trail) failedStartup() Finding {
	if e := t.find(time.Time{}, t.target("succeeded", "rejected", "failed", "skipped")); e != nil {
		t.f.Evidence = append(t.f.Evidence, e.ID)
		return t.fail("the deployment ended as %s instead of rolled_back: %s", e.Attrs["state"], e.Message)
	}
	active := t.find(time.Time{}, t.target("switching", "health_check", "rolling_back", "rolled_back"))
	if !t.note(&t.f.Injected, active) {
		t.f.Missing = []string{"activation of the faulty release"}
		return t.f
	}
	exited := oneOf("service.exited", "service.failed")
	rolling := t.target("rolling_back")
	// The server stamps the activation when it hears of it, a moment after the device acted. If it was away and heard only of
	// the end, the events kept by the device still prove the failure, but not how fast it was found.
	from := active.At.Add(-time.Second)
	if t.f.unseen = active.Attrs["state"] == "rolled_back"; t.f.unseen {
		from = time.Time{}
	}
	if t.note(&t.f.Detected, t.find(from, func(e *store.Event) bool { return exited(e) || rolling(e) })) {
		if t.f.Detected.Before(*t.f.Injected) {
			t.f.Injected = t.f.Detected
		}
		t.note(&t.f.Recovered, t.find(*t.f.Detected, func(e *store.Event) bool {
			return t.target("rolled_back")(e) && e.Attrs["from_version"] == t.x.Baseline.Version
		}))
	}
	t.need(t.f.Detected, "failure of the release")
	t.need(t.f.Recovered, "rollback to "+t.x.Baseline.Version)
	t.f.Outcome = "the device rolled back to " + t.x.Baseline.Version
	return t.done()
}

func (t *trail) serverInterruption() Finding {
	if !t.note(&t.f.Injected, t.find(time.Time{}, t.mine("server.interrupted"))) {
		t.f.Missing = []string{"server.interrupted"}
		return t.f
	}
	if !t.note(&t.f.Cleared, t.find(*t.f.Injected, func(e *store.Event) bool { return e.Kind == "server.started" })) {
		t.f.Missing = []string{"server.started"}
		return t.f
	}
	if closed := t.f.Cleared.Sub(*t.f.Injected); closed < time.Duration(t.x.DurationMs)*time.Millisecond {
		return t.fail("the server was closed for only %d ms", closed.Milliseconds())
	}
	var last *time.Time
	for _, id := range t.x.Baseline.OnlineDevices {
		e := t.find(*t.f.Cleared, func(e *store.Event) bool {
			return e.Kind == "device.connected" && e.DeviceID != nil && *e.DeviceID == id
		})
		if e == nil {
			t.f.Missing = append(t.f.Missing, "reconnection of "+id)
			continue
		}
		t.f.Evidence = append(t.f.Evidence, e.ID)
		if at := e.At; last == nil || at.After(*last) {
			last = &at
		}
	}
	if len(t.f.Missing) == 0 {
		t.f.Recovered = last
		t.f.Outcome = fmt.Sprintf("all %d devices reconnected", len(t.x.Baseline.OnlineDevices))
	}
	return t.done()
}

// apply copies the finding and derives the durations.
func (f Finding) apply(x *store.Experiment) {
	x.InjectedAt, x.DetectedAt, x.ClearedAt, x.RecoveredAt, x.Evidence = f.Injected, f.Detected, f.Cleared, f.Recovered, f.Evidence
	x.DetectionMs, x.RecoveryMs = between(f.Injected, f.Detected), between(f.Detected, f.Recovered)
	if f.unseen {
		x.DetectionMs = nil
	}
	if lasting(x.Kind) {
		x.RecoveryMs = nil
		// Something that came back before the end of the fault did recover, but there is no time to state for it.
		if f.Cleared != nil && f.Recovered != nil && !f.Recovered.Before(*f.Cleared) {
			x.RecoveryMs = between(f.Cleared, f.Recovered)
		}
	}
}

// Lasting lists the faults that go on until a timer ends them. Nothing can recover for good before that, so recovery is
// measured from the end of the fault. Otherwise it would mostly show the duration that was asked for.
var Lasting = []string{"network_loss", "network_delay", "cpu_stress", "memory_pressure", "sensor_disconnect", "server_interruption"}

func lasting(kind string) bool { return slices.Contains(Lasting, kind) }

func between(a, b *time.Time) *int64 {
	if a == nil || b == nil {
		return nil
	}
	ms := max(b.Sub(*a).Milliseconds(), 0)
	return &ms
}
