// Package lab runs reliability experiments on virtual devices and judges them by recorded events.
package lab

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"log/slog"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"time"

	"github.com/jackc/pgx/v5"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/bus"
	"ultrabotos/fleet-server/internal/command"
	"ultrabotos/fleet-server/internal/deploy"
	"ultrabotos/fleet-server/internal/fleet"
	"ultrabotos/fleet-server/internal/metrics"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

const FailedStartupNotes = "lab:failed-startup"

type Config struct {
	Tick             time.Duration
	CommandTTL       time.Duration
	RecoveryDeadline time.Duration // after the fault should have ended
	DeployDeadline   time.Duration // for the experiments that deploy a release
	HealthTimeout    time.Duration
	MinSustained     time.Duration // shorter network, CPU and memory faults could end between two measurements
	BaselineWindow   time.Duration
	StateFile        string
	Interrupt        func() // ends the process; the container restarts it
}

func DefaultConfig(dataDir string) Config {
	return Config{Tick: 250 * time.Millisecond, CommandTTL: 15 * time.Second, RecoveryDeadline: time.Minute, DeployDeadline: 2 * time.Minute,
		HealthTimeout: 20 * time.Second, MinSustained: 5 * time.Second, BaselineWindow: 30 * time.Second, StateFile: filepath.Join(dataDir, "interruption.json")}
}

var expectations = map[string]string{
	"process_kill":        "the supervisor sees the exit and restarts the service until it is healthy",
	"process_hang":        "the watchdog finds the service unresponsive, kills it and restarts it until it is healthy",
	"network_loss":        "the server marks the device offline, and the device reconnects by itself",
	"network_delay":       "the measured round trip rises by the injected delay and returns to normal",
	"cpu_stress":          "the measured CPU use rises and returns to normal",
	"memory_pressure":     "the measured memory use rises and returns to normal",
	"sensor_disconnect":   "the sensor loss is reported and the sensor reconnects",
	"corrupted_artifact":  "the device rejects the artifact and its version does not change",
	"failed_startup":      "the device rolls back to the previous version by itself",
	"server_interruption": "every device that was online reconnects after the server returns",
}

func ValidKind(k string) bool { return expectations[k] != "" }

type watch struct {
	id, kind                    string
	base                        store.Baseline
	injected, cleared, settled  bool
	reportedHigh, reportedAfter bool
}

type Lab struct {
	st   *store.Store
	bus  *bus.Bus
	met  *metrics.Metrics
	hub  *fleet.Hub
	dep  *deploy.Engine
	cfg  Config
	wake chan struct{}

	create sync.Mutex // one creation at a time keeps server_interruption exclusive
	mu     sync.Mutex
	watch  map[string]*watch // by device
}

func New(ctx context.Context, st *store.Store, b *bus.Bus, m *metrics.Metrics, hub *fleet.Hub, dep *deploy.Engine, cfg Config) (*Lab, error) {
	l := &Lab{st: st, bus: b, met: m, hub: hub, dep: dep, cfg: cfg, wake: make(chan struct{}, 1), watch: map[string]*watch{}}
	// Devices could not report while the server was away, so give running experiments time to deliver their evidence.
	if _, err := st.Exec(ctx, `UPDATE experiments SET deadline_at = GREATEST(deadline_at, now() + $1::interval) WHERE state='running'`, cfg.RecoveryDeadline/2); err != nil {
		return nil, err
	}
	running, err := store.RunningExperiments(ctx, st)
	if err != nil {
		return nil, err
	}
	for i := range running {
		x := &running[i]
		if x.Kind == "server_interruption" {
			continue
		}
		l.addWatch(x)
		evs, err := store.EventsForExperiment(ctx, st, x.Device(), x.StartedAt)
		if err != nil {
			return nil, err
		}
		for j := range evs {
			l.OnEvent(&evs[j])
		}
	}
	return l, nil
}

func (l *Lab) addWatch(x *store.Experiment) {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.watch[x.Device()] = &watch{id: x.ID, kind: x.Kind, base: x.Baseline}
}

func (l *Lab) Wake() {
	select {
	case l.wake <- struct{}{}:
	default:
	}
}

// OnEvent follows the phase of a running experiment. It is called with device locks held and must not block.
func (l *Lab) OnEvent(e *store.Event) {
	if e.DeviceID == nil {
		return
	}
	l.mu.Lock()
	defer l.mu.Unlock()
	w := l.watch[*e.DeviceID]
	if w == nil {
		return
	}
	if e.ExperimentID == w.id {
		switch e.Kind {
		case "fault.injected":
			w.injected = true
		case "fault.cleared":
			w.cleared = true
		case "deployment.target":
			w.settled = w.settled || e.Attrs["state"] == "rejected"
		case "observed.rtt_high", "observed.cpu_high", "observed.memory_high":
			w.reportedHigh = true
		case "observed.rtt_normal", "observed.cpu_normal", "observed.memory_normal", "observed.healthy":
			w.reportedAfter = true
		}
	}
	l.Wake()
}

// observe turns a measurement into at most one "high" and one "normal" event for the running experiment.
func (l *Lab) observe(ctx context.Context, device, kind, name, unit string, value float64) {
	l.mu.Lock()
	w := l.watch[device]
	if w == nil || w.kind != kind || !w.injected {
		l.mu.Unlock()
		return
	}
	high := value >= w.base.Threshold
	suffix, severity := "", "info"
	switch {
	case high && !w.reportedHigh && !w.cleared:
		suffix, severity = "_high", "warning"
	case !high && w.cleared && !w.reportedAfter:
		suffix = "_normal"
	}
	id, base := w.id, w.base
	l.mu.Unlock()
	if suffix == "" {
		return
	}
	f := func(v float64) string { return fmt.Sprintf("%.1f", v) }
	err := l.hub.Record(ctx, &store.Event{DeviceID: &device, Kind: "observed." + name + suffix, Severity: severity, ExperimentID: id,
		Message: fmt.Sprintf("measured %.1f %s, threshold %.1f", value, unit, base.Threshold),
		Attrs:   map[string]string{"value": f(value), "threshold": f(base.Threshold), "baseline": f(base.Value), "unit": unit}})
	if err != nil {
		slog.Error("record observation", "device", device, "error", err)
	}
}

func (l *Lab) OnRTT(ctx context.Context, device string, ms float64) {
	l.observe(ctx, device, "network_delay", "rtt", "ms", ms)
}

const mib = 1 << 20

func (l *Lab) OnTelemetry(ctx context.Context, device string, m fleet.Measurement) {
	if m.CPUPercent != nil {
		l.observe(ctx, device, "cpu_stress", "cpu", "percent", *m.CPUPercent)
	}
	l.observe(ctx, device, "memory_pressure", "memory", "MiB", float64(m.MemUsedBytes)/mib)

	l.mu.Lock()
	w := l.watch[device]
	due := w != nil && w.kind == "corrupted_artifact" && w.settled && !w.reportedAfter && m.Health == "healthy"
	id := ""
	if due {
		id = w.id
	}
	l.mu.Unlock()
	if due {
		if err := l.hub.Record(ctx, &store.Event{DeviceID: &device, Kind: "observed.healthy", ExperimentID: id,
			Message: "critical services are healthy on " + m.Version, Attrs: map[string]string{"version": m.Version}}); err != nil {
			slog.Error("record observation", "device", device, "error", err)
		}
	}
}

// CorruptStream answers from the database, because the device can fetch before Create has returned. The end of the
// experiment changes nothing: a device that fetches after an abort must not install the release after all.
func (l *Lab) CorruptStream(ctx context.Context, device, deploymentID string) (string, bool) {
	var id string
	err := l.st.QueryRow(ctx, `SELECT x.id::text FROM deployments d JOIN experiments x ON x.id=d.experiment_id
		WHERE d.id=$1 AND x.device_id=$2 AND x.kind='corrupted_artifact'`, deploymentID, device).Scan(&id)
	return id, err == nil
}

type Request struct {
	Kind       string `json:"kind"`
	DeviceID   string `json:"device_id"`
	Service    string `json:"service"`
	DurationMs int64  `json:"duration_ms"`
	Magnitude  int    `json:"magnitude"`
}

func (l *Lab) check(r *Request) error {
	if !ValidKind(r.Kind) {
		return apierr.Field("kind is unknown")
	}
	lo, def := int64(1), int64(10000)
	switch r.Kind {
	case "network_loss", "network_delay", "cpu_stress", "memory_pressure":
		lo = l.cfg.MinSustained.Milliseconds()
	case "corrupted_artifact", "failed_startup":
		def = 60000
	}
	if r.DurationMs == 0 {
		r.DurationMs = max(def, lo)
	}
	if r.DurationMs < lo || r.DurationMs > 120000 {
		return apierr.Field("duration_ms for %s must be between %d and 120000", r.Kind, lo)
	}
	limit, usual := 0, 0
	switch r.Kind {
	case "network_delay":
		limit, usual = 5000, 200
	case "cpu_stress":
		limit, usual = 200, 80
	case "memory_pressure":
		limit, usual = 256, 128
	}
	if limit == 0 {
		r.Magnitude = 0
	} else if r.Magnitude == 0 {
		r.Magnitude = usual
	}
	if r.Magnitude < 0 || r.Magnitude > limit {
		return apierr.Field("magnitude for %s must be between 1 and %d", r.Kind, limit)
	}
	process := strings.HasPrefix(r.Kind, "process_")
	if process && r.Service == "" {
		return apierr.Field("service is required for %s", r.Kind)
	}
	if !process {
		r.Service = ""
	}
	if r.DeviceID == "" && r.Kind != "server_interruption" {
		return apierr.Field("device_id is required")
	}
	return nil
}

func (l *Lab) Create(ctx context.Context, r Request, actor string) (*store.Experiment, error) {
	if err := l.check(&r); err != nil {
		return nil, err
	}
	l.create.Lock()
	defer l.create.Unlock()
	now := time.Now().UTC().Truncate(time.Microsecond)
	x := &store.Experiment{ID: store.NewID(), Kind: r.Kind, Service: r.Service, DurationMs: r.DurationMs, Magnitude: r.Magnitude, State: "running",
		Expected: expectations[r.Kind], CreatedBy: actor, StartedAt: now, Evidence: []string{}}
	if r.DeviceID != "" {
		x.DeviceID = &r.DeviceID
	}
	x.DeadlineAt = now.Add(time.Duration(r.DurationMs)*time.Millisecond + l.cfg.CommandTTL + l.cfg.RecoveryDeadline)
	if r.Kind == "corrupted_artifact" || r.Kind == "failed_startup" {
		x.DeadlineAt = now.Add(l.cfg.DeployDeadline)
	}
	var cmd *store.Command
	err := l.st.Tx(ctx, func(tx pgx.Tx) error {
		var dev *store.Device
		if x.DeviceID != nil {
			ds, err := store.LockDevices(ctx, tx, []string{*x.DeviceID})
			if err != nil {
				return err
			}
			if len(ds) == 0 {
				return apierr.NotFound("device")
			}
			dev = &ds[0]
		}
		if err := l.admit(ctx, tx, x, dev); err != nil {
			return err
		}
		if err := l.prepare(ctx, tx, x, dev); err != nil {
			return err
		}
		if err := store.AddExperiment(ctx, tx, x); err != nil {
			return err
		}
		if command.FaultKinds[x.Kind] != 0 {
			cmd = command.InjectFault(x, l.cfg.CommandTTL)
			if err := store.AddCommand(ctx, tx, cmd); err != nil {
				return err
			}
			x.CommandID = &cmd.ID
			return store.SaveExperiment(ctx, tx, x)
		}
		return nil
	})
	if store.IsUnique(err) {
		return nil, apierr.Conflict("device_busy", "an experiment is already running on this device")
	}
	if err != nil {
		return nil, err
	}
	if x.Kind != "server_interruption" {
		l.addWatch(x)
	}
	l.bus.Publish("experiment", x)
	switch {
	case cmd != nil:
		l.hub.Announce(cmd)
	case x.Kind == "server_interruption":
		if err := l.interrupt(ctx, x); err != nil {
			return nil, err
		}
	default:
		if err := l.startDeployment(ctx, x); err != nil {
			return nil, err
		}
	}
	return x, nil
}

func (l *Lab) admit(ctx context.Context, tx pgx.Tx, x *store.Experiment, dev *store.Device) error {
	if dev != nil {
		switch {
		case !dev.Virtual || !dev.ReportedVirtual:
			return apierr.New(403, "not_virtual", "experiments run only on virtual devices")
		case dev.RevokedAt != nil:
			return apierr.Conflict("device_revoked", "the device is revoked")
		case dev.Status != "online":
			return apierr.Conflict("device_offline", "the device is not online")
		}
	}
	var others, interruptions, leftovers int
	if err := tx.QueryRow(ctx, `SELECT count(*), count(*) FILTER (WHERE kind='server_interruption') FROM experiments WHERE state='running'`).Scan(&others, &interruptions); err != nil {
		return err
	}
	if x.Kind == "server_interruption" {
		if others > 0 {
			return apierr.Conflict("experiment_running", "server_interruption affects every device, so no other experiment may be running")
		}
		var real int
		if err := tx.QueryRow(ctx, `SELECT count(*) FROM devices WHERE enrolled_at IS NOT NULL AND revoked_at IS NULL AND NOT (virtual AND reported_virtual)`).Scan(&real); err != nil {
			return err
		}
		if real > 0 {
			return apierr.New(403, "not_virtual", "a device that is not virtual is enrolled; it could be running without a connection")
		}
		return nil
	}
	if interruptions > 0 {
		return apierr.Conflict("experiment_running", "a server interruption is running")
	}
	if dev.Health != "healthy" {
		return apierr.Conflict("device_not_healthy", "the device is %s; a result would not be attributable to the fault", dev.Health)
	}
	var busy bool
	if err := tx.QueryRow(ctx, `SELECT EXISTS (SELECT 1 FROM deployment_targets WHERE device_id=$1 AND active)`, dev.ID).Scan(&busy); err != nil {
		return err
	}
	if busy {
		return apierr.Conflict("device_busy", "the device has an active deployment")
	}
	if err := tx.QueryRow(ctx, `SELECT count(*) FROM experiments x JOIN commands c ON c.experiment_id=x.id AND c.kind='cancel_fault'
		WHERE x.device_id=$1 AND c.state IN ('pending','sent','accepted') AND now() < x.started_at + (x.duration_ms + 10000) * interval '1 millisecond'`,
		dev.ID).Scan(&leftovers); err != nil {
		return err
	}
	if leftovers > 0 {
		return apierr.Conflict("device_busy", "the fault of an ended experiment has not been cleared yet")
	}
	return nil
}

// prepare records the state before the fault, against which evidence is judged.
func (l *Lab) prepare(ctx context.Context, tx pgx.Tx, x *store.Experiment, dev *store.Device) error {
	b := &x.Baseline
	if x.Kind == "server_interruption" {
		rows, err := tx.Query(ctx, `SELECT id FROM devices WHERE status='online' ORDER BY id`)
		if err != nil {
			return err
		}
		if b.OnlineDevices, err = pgx.CollectRows(rows, pgx.RowTo[string]); err != nil {
			return err
		}
		if len(b.OnlineDevices) == 0 {
			return apierr.Conflict("device_offline", "no device is online")
		}
		return nil
	}
	b.Version = dev.CurrentVersion
	known := false
	for _, s := range dev.Services {
		if s.Critical {
			b.Critical = append(b.Critical, s.Name)
		}
		known = known || s.Name == x.Service
	}
	if x.Service != "" && !known {
		return apierr.Field("the device has no service %q", store.Clean(x.Service, 64))
	}
	var value *float64
	column := map[string]string{"network_delay": "rtt_ms", "cpu_stress": "cpu_percent", "memory_pressure": "mem_used_bytes / 1048576.0"}[x.Kind]
	if column != "" {
		if err := tx.QueryRow(ctx, `SELECT avg(`+column+`)::float8 FROM telemetry WHERE device_id=$1 AND at > now() - $2::interval`, dev.ID, l.cfg.BaselineWindow).Scan(&value); err != nil {
			return err
		}
		if value == nil {
			return apierr.Conflict("no_baseline", "there is no recent measurement to compare with; try again in a few seconds")
		}
		share := 0.5
		if x.Kind == "cpu_stress" {
			share = 0.3 // the device may be limited to less than the requested load
		}
		b.Value, b.Threshold = *value, *value+share*float64(x.Magnitude)
	}
	var err error
	switch x.Kind {
	case "corrupted_artifact":
		// Prefer a release the device does not hold, which it must download, and one that has worked before.
		var rs []store.Release
		rs, err = store.Many[store.Release](ctx, tx, `SELECT r.version, r.manifest FROM releases r WHERE r.status='available' AND r.signature_valid
			AND r.version <> $1 AND r.notes NOT LIKE 'lab:%'
			ORDER BY $2::jsonb ? r.version, (SELECT count(*) FROM deployment_targets t JOIN deployments d ON d.id=t.deployment_id
				WHERE d.version=r.version AND t.state='succeeded') = 0, string_to_array(r.version,'.')::int[] DESC`, dev.CurrentVersion, dev.InstalledVersions)
		if err != nil {
			return err
		}
		err = pgx.ErrNoRows
		for _, r := range rs {
			var m release.Manifest
			if json.Unmarshal(r.Manifest, &m) == nil && m.Arch == dev.Arch && slices.Contains(m.Profiles, dev.Profile) {
				b.Release, err = r.Version, nil
				break
			}
		}
	case "failed_startup":
		err = tx.QueryRow(ctx, `SELECT version FROM releases WHERE notes=$1 AND signature_valid AND version <> $2 ORDER BY string_to_array(version,'.')::int[] DESC LIMIT 1`,
			FailedStartupNotes, dev.CurrentVersion).Scan(&b.Release)
	}
	if errors.Is(err, pgx.ErrNoRows) {
		return apierr.Conflict("no_release", "there is no suitable release for %s", x.Kind)
	}
	return err
}

// startDeployment is repeatable: after a restart the deployment may or may not exist already.
func (l *Lab) startDeployment(ctx context.Context, x *store.Experiment) error {
	var id string
	err := l.st.QueryRow(ctx, `SELECT id::text FROM deployments WHERE experiment_id=$1`, x.ID).Scan(&id)
	if errors.Is(err, pgx.ErrNoRows) {
		var d *store.Deployment
		if d, err = l.dep.CreateLab(ctx, x, x.Baseline.Release, l.cfg.HealthTimeout.Milliseconds()); err == nil {
			id = d.ID
		} else if ae, ok := apierr.As(err); ok {
			_, ferr := l.end(ctx, x.ID, "failed", "the deployment could not start: "+ae.Message, "")
			return errors.Join(ae, ferr)
		}
	}
	if err != nil {
		return err
	}
	x.DeploymentID = &id
	_, err = l.st.Exec(ctx, `UPDATE experiments SET deployment_id=$2 WHERE id=$1`, x.ID, id)
	return err
}

type interruption struct {
	ExperimentID string    `json:"experiment_id"`
	Until        time.Time `json:"until"`
}

func (l *Lab) interrupt(ctx context.Context, x *store.Experiment) error {
	if err := l.hub.Record(ctx, &store.Event{Kind: "server.interrupted", Severity: "warning", ExperimentID: x.ID,
		Message: fmt.Sprintf("the server stops for %d ms", x.DurationMs)}); err != nil {
		return err
	}
	raw, err := json.Marshal(interruption{x.ID, time.Now().Add(time.Duration(x.DurationMs) * time.Millisecond)})
	if err != nil {
		return err
	}
	tmp := l.cfg.StateFile + ".tmp"
	if err := os.WriteFile(tmp, raw, 0o600); err != nil {
		return err
	}
	if err := os.Rename(tmp, l.cfg.StateFile); err != nil {
		return err
	}
	// Leaves time for the reply to reach the caller.
	time.AfterFunc(300*time.Millisecond, l.cfg.Interrupt)
	return nil
}

// StayClosed blocks at start-up until an interruption ordered by an experiment is over. It returns the experiment id.
func StayClosed(ctx context.Context, stateFile string) (string, error) {
	raw, err := os.ReadFile(stateFile)
	if errors.Is(err, os.ErrNotExist) {
		return "", nil
	}
	if err != nil {
		return "", err
	}
	var in interruption
	if err := json.Unmarshal(raw, &in); err != nil {
		slog.Error("interruption state is damaged, starting now", "error", err)
		return "", os.Remove(stateFile)
	}
	// The bound protects against a damaged clock or file.
	if wait := min(time.Until(in.Until), 2*time.Minute); wait > 0 {
		slog.Info("staying closed for a reliability experiment", "experiment", in.ExperimentID, "wait", wait.String())
		select {
		case <-ctx.Done():
			return "", ctx.Err()
		case <-time.After(wait):
		}
	}
	return in.ExperimentID, os.Remove(stateFile)
}

func (l *Lab) Run(ctx context.Context) {
	t := time.NewTicker(l.cfg.Tick)
	defer t.Stop()
	for {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		case <-l.wake:
		}
		running, err := store.RunningExperiments(ctx, l.st)
		if err != nil {
			if ctx.Err() == nil {
				slog.Error("list experiments", "error", err)
			}
			continue
		}
		for i := range running {
			if err := l.step(ctx, &running[i]); err != nil && ctx.Err() == nil {
				slog.Error("experiment step", "experiment", running[i].ID, "error", err)
			}
		}
	}
}

func (l *Lab) step(ctx context.Context, x *store.Experiment) error {
	if (x.Kind == "corrupted_artifact" || x.Kind == "failed_startup") && x.DeploymentID == nil {
		// Create holds this lock while it starts the deployment itself.
		if !l.create.TryLock() {
			return nil
		}
		defer l.create.Unlock()
		if err := l.startDeployment(ctx, x); err != nil {
			return err
		}
	}
	f, err := evaluate(ctx, l.st, x)
	if err != nil {
		return err
	}
	state, outcome := "", f.Outcome
	switch {
	case f.Passed:
		state = "passed"
	case f.Failed:
		state = "failed"
	case time.Now().After(x.DeadlineAt):
		state, outcome = "failed", "no evidence before the deadline of: "+strings.Join(f.Missing, ", ")
	case x.CommandID != nil && f.Injected == nil:
		cmd, err := store.GetCommand(ctx, l.st, *x.CommandID)
		if err != nil {
			return err
		}
		// An unanswered command may still have worked: a network fault hides its own answer.
		if cmd != nil && (cmd.State == "rejected" || cmd.State == "failed" || cmd.State == "expired" && cmd.SentAt == nil) {
			state, outcome = "failed", "the device did not run the fault: "+cmd.Message
		}
	}
	if state != "" {
		_, err := l.end(ctx, x.ID, state, outcome, "")
		return err
	}
	if !same(x.InjectedAt, f.Injected) || !same(x.DetectedAt, f.Detected) || !same(x.ClearedAt, f.Cleared) || !same(x.RecoveredAt, f.Recovered) {
		return l.progress(ctx, x.ID, f)
	}
	return nil
}

func same(a, b *time.Time) bool { return a == nil && b == nil || a != nil && b != nil && a.Equal(*b) }

func evaluate(ctx context.Context, q store.Q, x *store.Experiment) (Finding, error) {
	device := x.Device()
	if x.Kind == "server_interruption" {
		device = ""
	}
	evs, err := store.EventsForExperiment(ctx, q, device, x.StartedAt)
	if err != nil {
		return Finding{}, err
	}
	return Evaluate(x, evs), nil
}

func (l *Lab) progress(ctx context.Context, id string, f Finding) error {
	var out *store.Experiment
	err := l.st.Tx(ctx, func(tx pgx.Tx) error {
		x, err := store.LockExperiment(ctx, tx, id)
		if err != nil || x == nil || x.State != "running" {
			return err
		}
		f.apply(x)
		out = x
		return store.SaveExperiment(ctx, tx, x)
	})
	if err == nil && out != nil {
		l.bus.Publish("experiment", out)
	}
	return err
}

// end closes an experiment with the evidence recorded so far and makes sure that no fault is left behind.
func (l *Lab) end(ctx context.Context, id, state, outcome, actor string) (*store.Experiment, error) {
	var x *store.Experiment
	var cancel *store.Command
	err := l.st.Tx(ctx, func(tx pgx.Tx) error {
		var err error
		if x, err = store.LockExperiment(ctx, tx, id); err != nil {
			return err
		}
		if x == nil {
			return apierr.NotFound("experiment")
		}
		if x.State != "running" {
			return apierr.Conflict("wrong_state", "the experiment has already ended: %s", x.State)
		}
		// Everything here uses the connection of the transaction. Asking the pool for a second one while many wait for the
		// same row would leave none for the one that holds it.
		f, err := evaluate(ctx, tx, x)
		if err != nil {
			return err
		}
		f.apply(x)
		now := time.Now().UTC().Truncate(time.Microsecond)
		x.State, x.Outcome, x.FinishedAt = state, outcome, &now
		if x.InjectedAt != nil {
			until := now
			if x.RecoveredAt != nil {
				until = *x.RecoveredAt
			}
			if x.AvailabilityPct, err = availability(ctx, tx, x, *x.InjectedAt, until); err != nil {
				return err
			}
		}
		if state != "passed" && x.CommandID != nil && x.ClearedAt == nil {
			if actor == "" {
				actor = x.CreatedBy
			}
			cancel = command.CancelFault(x, actor, time.Duration(x.DurationMs)*time.Millisecond+l.cfg.CommandTTL)
			if err := store.AddCommand(ctx, tx, cancel); err != nil {
				return err
			}
		}
		return store.SaveExperiment(ctx, tx, x)
	})
	if err != nil {
		return nil, err
	}
	l.mu.Lock()
	if w := l.watch[x.Device()]; w != nil && w.id == x.ID {
		delete(l.watch, x.Device())
	}
	l.mu.Unlock()
	if cancel != nil {
		l.hub.Announce(cancel)
	}
	if state != "passed" && x.DeploymentID != nil {
		if _, err := l.dep.Cancel(ctx, *x.DeploymentID, "the end of its experiment"); err != nil {
			if _, expected := apierr.As(err); !expected {
				slog.Error("cancel lab deployment", "deployment", *x.DeploymentID, "error", err)
			}
		}
	}
	l.met.Experiment(x.Kind, x.State)
	l.bus.Publish("experiment", x)
	return x, nil
}

// availability is the measured share of the window in which the device was connected and its critical services healthy.
// Time without a measurement counts as unavailable, because the window is about what the fleet could rely on.
func availability(ctx context.Context, q store.Q, x *store.Experiment, from, to time.Time) (*float64, error) {
	devices := []string{x.Device()}
	critical := x.Baseline.Critical
	if x.Kind == "server_interruption" {
		devices = x.Baseline.OnlineDevices
	}
	log, err := store.HealthLog(ctx, q, devices, from)
	if err != nil {
		return nil, err
	}
	var sum store.Availability
	for _, id := range devices {
		var mine []store.HealthEntry
		for _, e := range log {
			if e.DeviceID == id {
				mine = append(mine, e)
			}
		}
		sum.Add(store.Measure(mine, critical, from, to))
	}
	sum.Down += sum.Unknown
	return sum.Percent(), nil
}

func (l *Lab) Abort(ctx context.Context, id, actor string) (*store.Experiment, error) {
	return l.end(ctx, id, "aborted", "aborted by "+actor, actor)
}

// Kinds lists every experiment kind in a stable order.
func Kinds() []string {
	out := make([]string, 0, len(expectations))
	for k := range expectations {
		out = append(out, k)
	}
	slices.Sort(out)
	return out
}
