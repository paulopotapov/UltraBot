// Package deploy runs rollouts. Every decision is a transaction on the deployment row, made from stored state only,
// so the server can stop at any point and continue after a restart.
package deploy

import (
	"context"
	"log/slog"
	"slices"
	"strconv"
	"time"

	"github.com/jackc/pgx/v5"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/bus"
	"ultrabotos/fleet-server/internal/command"
	"ultrabotos/fleet-server/internal/fleet"
	"ultrabotos/fleet-server/internal/metrics"
	"ultrabotos/fleet-server/internal/store"
)

type Config struct {
	Tick          time.Duration
	Pause         time.Duration // without a pass of the engine for longer than this, devices could not report either
	CommandTTL    time.Duration // the least time in which a command may reach its device
	TransferTime  time.Duration // allowance for download and installation, on top of the health checks
	ResultGrace   time.Duration // between the end of a command and the matching deployment update
	ScheduleGrace time.Duration // how long a due deployment may wait for busy devices
}

func DefaultConfig() Config {
	return Config{Tick: 250 * time.Millisecond, Pause: 5 * time.Second, CommandTTL: 30 * time.Second, TransferTime: 2 * time.Minute, ResultGrace: 10 * time.Second, ScheduleGrace: time.Hour}
}

type Engine struct {
	st   *store.Store
	bus  *bus.Bus
	met  *metrics.Metrics
	hub  *fleet.Hub
	cfg  Config
	wake chan struct{}
}

func New(st *store.Store, b *bus.Bus, m *metrics.Metrics, hub *fleet.Hub, cfg Config) *Engine {
	return &Engine{st: st, bus: b, met: m, hub: hub, cfg: cfg, wake: make(chan struct{}, 1)}
}

func (e *Engine) Wake() {
	select {
	case e.wake <- struct{}{}:
	default:
	}
}

func (e *Engine) Run(ctx context.Context) {
	t := time.NewTicker(e.cfg.Tick)
	defer t.Stop()
	var last time.Time // when the database was last seen to answer
	alive := func() bool {
		if time.Since(last) > e.cfg.Pause {
			if err := e.resume(ctx); err != nil {
				if ctx.Err() == nil {
					slog.Error("resume deployments", "error", err)
				}
				return false
			}
		}
		last = time.Now()
		return true
	}
	for {
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		case <-e.wake:
		}
		ids, err := store.OpenDeploymentIDs(ctx, e.st)
		if err != nil {
			if ctx.Err() == nil {
				slog.Error("list open deployments", "error", err)
			}
			continue
		}
		for _, id := range ids {
			if !alive() { // before each step, because each may have waited for the database
				break
			}
			if err := e.Step(ctx, id); err != nil && ctx.Err() == nil {
				slog.Error("deployment step", "deployment", id, "error", err)
			}
		}
		if len(ids) == 0 {
			last = time.Now()
		}
	}
}

// resume gives every device its full time again after a start of the server or an outage of the database. Nothing was
// received in between, and that must not count against a device or a release.
func (e *Engine) resume(ctx context.Context) error {
	_, err := e.st.Exec(ctx, `UPDATE deployment_targets t SET healthy_since=NULL, unhealthy_since=NULL,
			waiting_since = CASE WHEN waiting_since IS NOT NULL THEN clock_timestamp() END,
			deadline_at = CASE WHEN deadline_at IS NOT NULL THEN
				GREATEST(deadline_at, clock_timestamp() + $1::interval + 2 * (d.config->>'health_timeout_ms')::bigint * interval '1 millisecond') END
		FROM deployments d WHERE d.id=t.deployment_id AND t.active AND d.state IN ('running','paused','rolling_back')`, e.cfg.TransferTime)
	return err
}

// change collects what one transaction did, to announce it only once it is committed.
type change struct {
	e        *Engine
	tx       pgx.Tx
	d        *store.Deployment
	now      time.Time
	dirty    bool
	finished bool
	commands []*store.Command
	events   []*store.Event
	versions map[string]string // by device, found out without an update from it
}

func (e *Engine) change(ctx context.Context, id string, fn func(c *change) error) (*store.Deployment, error) {
	c := &change{e: e, now: time.Now().UTC().Truncate(time.Microsecond)}
	err := e.st.Tx(ctx, func(tx pgx.Tx) error {
		d, err := store.LockDeployment(ctx, tx, id)
		if err != nil {
			return err
		}
		if d == nil {
			return apierr.NotFound("deployment")
		}
		c.tx, c.d = tx, d
		if err := fn(c); err != nil {
			return err
		}
		if !c.dirty {
			return nil
		}
		for _, ev := range c.events {
			if _, err := store.AddEvent(ctx, tx, ev); err != nil {
				return err
			}
		}
		return store.SaveDeployment(ctx, tx, d)
	})
	if err != nil {
		return nil, err
	}
	for id, v := range c.versions {
		e.hub.SetVersion(id, v)
	}
	for _, ev := range c.events {
		e.hub.Recorded(ev)
	}
	for _, cmd := range c.commands {
		e.hub.Announce(cmd)
	}
	if c.dirty {
		e.bus.Publish("deployment", c.d)
	}
	if c.finished && c.d.ExperimentID == nil { // a lab deployment fails on purpose
		e.met.Deployment(c.d)
	}
	return c.d, nil
}

func (c *change) system(ctx context.Context, action, detail string) error {
	return store.AddAudit(ctx, c.tx, store.Audit{Actor: "system", Role: "system", Action: action, Target: "deployment/" + c.d.ID, Outcome: "success", Detail: detail})
}

// save stores a target; a state change is also recorded as an event.
func (c *change) save(ctx context.Context, t *store.Target, state, message string) error {
	c.dirty = true
	if t.State != state {
		t.State = state
		if terminal(state) {
			t.FinishedAt = &c.now
		} else {
			t.FinishedAt = nil
		}
		severity := "info"
		switch state {
		case "rejected", "rolled_back", "rolling_back":
			severity = "warning"
		case "failed":
			severity = "critical"
		}
		ev := &store.Event{DeviceID: &t.DeviceID, At: c.now, Kind: "deployment.target", Source: "server", Severity: severity, Message: message,
			Attrs: map[string]string{"deployment_id": c.d.ID, "version": c.d.Version, "from_version": t.FromVersion, "state": state, "attempt": strconv.Itoa(t.Attempts)}}
		if c.d.ExperimentID != nil {
			ev.ExperimentID = *c.d.ExperimentID
		}
		c.events = append(c.events, ev)
	}
	t.Message = message
	return store.SaveTarget(ctx, c.tx, t)
}

func terminal(s string) bool {
	switch s {
	case "succeeded", "rejected", "rolled_back", "failed", "skipped":
		return true
	}
	return false
}

func inflight(s string) bool { return s != "pending" && !terminal(s) }

func bad(s string) bool { return s == "rejected" || s == "rolled_back" || s == "failed" }

func (c *change) finish(ctx context.Context, state, reason string) error {
	c.dirty, c.finished = true, true
	c.d.State, c.d.StateReason, c.d.FinishedAt = state, reason, &c.now
	for i := range c.d.Targets {
		t := &c.d.Targets[i]
		if t.State == "pending" {
			if err := c.save(ctx, t, "skipped", "the deployment ended first"); err != nil {
				return err
			}
		}
		t.Active = false
	}
	_, err := c.tx.Exec(ctx, `UPDATE deployment_targets SET active=false WHERE deployment_id=$1`, c.d.ID)
	return err
}

// reopen continues a finished deployment. Its start is that of the present run; created_at keeps the first one.
func (c *change) reopen(state, reason string) {
	c.dirty = true
	c.d.State, c.d.StateReason, c.d.StartedAt, c.d.FinishedAt = state, reason, &c.now, nil
}

// Step advances one deployment as far as the stored state allows.
func (e *Engine) Step(ctx context.Context, id string) error {
	_, err := e.change(ctx, id, func(c *change) error {
		if c.d.Finished() {
			return nil
		}
		if c.d.State == "scheduled" {
			return c.stepScheduled(ctx)
		}
		env, err := c.load(ctx)
		if err != nil {
			return err
		}
		for i := range c.d.Targets {
			if t := &c.d.Targets[i]; inflight(t.State) {
				if err := c.checkInflight(ctx, env, t); err != nil {
					return err
				}
			}
		}
		if c.d.State == "rolling_back" {
			return c.stepRollback(ctx, env)
		}
		return c.stepRollout(ctx, env)
	})
	return err
}

type environment struct {
	devices  map[string]*store.Device
	commands map[string]*store.Command
}

func (c *change) load(ctx context.Context) (*environment, error) {
	env := &environment{map[string]*store.Device{}, map[string]*store.Command{}}
	var ids, cmds []string
	for _, t := range c.d.Targets {
		ids = append(ids, t.DeviceID)
		for _, p := range []*string{t.CommandID, t.RollbackCommandID} {
			if p != nil {
				cmds = append(cmds, *p)
			}
		}
	}
	ds, err := store.Many[store.Device](ctx, c.tx, `SELECT * FROM devices WHERE id = ANY($1)`, ids)
	if err != nil {
		return nil, err
	}
	for i := range ds {
		env.devices[ds[i].ID] = &ds[i]
	}
	cs, err := store.Many[store.Command](ctx, c.tx, `SELECT * FROM commands WHERE id = ANY($1::uuid[])`, cmds)
	for i := range cs {
		env.commands[cs[i].ID] = &cs[i]
	}
	return env, err
}

// runs records the version a device was told to run and reported to have reached.
func (c *change) runs(ctx context.Context, device, version, previous string) error {
	_, err := c.tx.Exec(ctx, `UPDATE devices SET current_version=$2, previous_version=COALESCE(NULLIF($3,''), previous_version) WHERE id=$1`, device, version, previous)
	return err
}

// confirmed is runs for a device that reported the result of its command, but not the matching deployment update.
func (c *change) confirmed(ctx context.Context, env *environment, t *store.Target, state, version, previous string) error {
	if version != "" {
		if err := c.runs(ctx, t.DeviceID, version, previous); err != nil {
			return err
		}
		if c.versions == nil {
			c.versions = map[string]string{}
		}
		c.versions[t.DeviceID] = version
		env.devices[t.DeviceID].CurrentVersion = version // the rest of this step must see it
	}
	return c.save(ctx, t, state, "confirmed by the result of the command")
}

// undelivered ends an attempt that never began. It says nothing about the release, so it is not a failure.
func (c *change) undelivered(ctx context.Context, t *store.Target, message string) error {
	if c.d.State == "running" && !c.d.CancelRequested && t.Attempts-t.AttemptBase <= c.d.Config.MaxRetries {
		return c.save(ctx, t, "pending", "retrying after: "+message)
	}
	return c.save(ctx, t, "skipped", message)
}

// checkInflight settles a target whose device will not, or did not, report the end by itself.
func (c *change) checkInflight(ctx context.Context, env *environment, t *store.Target) error {
	dev := env.devices[t.DeviceID]
	expired := t.DeadlineAt != nil && c.now.After(*t.DeadlineAt)
	if t.RollbackCommandID != nil && t.State == "rolling_back" {
		switch cmd := env.commands[*t.RollbackCommandID]; {
		case cmd != nil && cmd.State == "succeeded":
			return c.confirmed(ctx, env, t, "rolled_back", t.FromVersion, "")
		case cmd != nil && cmd.Finished():
			return c.save(ctx, t, "failed", "rollback "+cmd.State+": "+cmd.Message)
		case expired:
			return c.save(ctx, t, "failed", "the device did not confirm the rollback in time")
		}
		return nil
	}
	settle := func(message string) error {
		if dev.Status == "online" && dev.CurrentVersion == c.d.Version && dev.Health == "healthy" && t.FromVersion != c.d.Version {
			return c.save(ctx, t, "succeeded", "confirmed from the device inventory")
		}
		return c.save(ctx, t, "failed", message)
	}
	if t.CommandID != nil {
		if cmd := env.commands[*t.CommandID]; cmd != nil && cmd.Finished() {
			switch {
			case cmd.State == "expired" && cmd.SentAt == nil:
				return c.undelivered(ctx, t, "the device went offline before the deployment reached it")
			case cmd.State == "rejected" && t.State == "dispatched" && cmd.Message == command.Expired:
				return c.undelivered(ctx, t, "the device did not get the command in time or its clock is wrong")
			case cmd.State == "rejected" && t.State == "dispatched":
				return c.save(ctx, t, "rejected", cmd.Message)
			case cmd.State == "succeeded" && c.now.Sub(*cmd.FinishedAt) > c.e.cfg.ResultGrace:
				return c.confirmed(ctx, env, t, "succeeded", c.d.Version, t.FromVersion)
			case cmd.State != "expired" && c.now.Sub(*cmd.FinishedAt) > c.e.cfg.ResultGrace:
				return settle("the command ended as " + cmd.State + " without a deployment result: " + cmd.Message)
			}
		}
	}
	if expired {
		if t.State == "dispatched" && t.CommandID != nil && dev.CurrentVersion != c.d.Version {
			if cmd := env.commands[*t.CommandID]; cmd != nil && cmd.State == "expired" && cmd.AcceptedAt == nil {
				return c.undelivered(ctx, t, "the device did not answer the command")
			}
		}
		return settle("no result before the deadline")
	}
	return nil
}

func (c *change) stepRollout(ctx context.Context, env *environment) error {
	d := c.d
	if err := c.checkSoak(ctx, env); err != nil {
		return err
	}
	failures, running := 0, 0
	for i := range d.Targets {
		t := &d.Targets[i]
		if bad(t.State) {
			if t.Attempts-t.AttemptBase <= d.Config.MaxRetries && !d.CancelRequested && t.Attempts > 0 {
				if d.State == "running" {
					if err := c.save(ctx, t, "pending", "retrying after: "+t.Message); err != nil {
						return err
					}
				}
				continue
			}
			failures++
		}
		if inflight(t.State) {
			running++
		}
	}
	if failures > d.Config.MaxFailures {
		return c.stopRollout(ctx, strconv.Itoa(failures)+" failed, more than max_failures "+strconv.Itoa(d.Config.MaxFailures))
	}
	if d.CancelRequested {
		for i := range d.Targets {
			if t := &d.Targets[i]; t.State == "pending" {
				if err := c.save(ctx, t, "skipped", "cancelled before it started"); err != nil {
					return err
				}
			}
		}
		if running == 0 {
			return c.finish(ctx, "cancelled", "cancelled by an operator")
		}
		return nil
	}
	if d.State == "paused" {
		return nil
	}
	if d.ExperimentID == nil && slices.ContainsFunc(d.Targets, func(t store.Target) bool { return t.State == "pending" }) {
		// The release may have been withdrawn since the last wave.
		if _, err := deployable(ctx, c.tx, d.Version, false); err != nil {
			if _, refused := apierr.As(err); !refused {
				return err
			}
			d.State, d.StateReason, c.dirty = "paused", message(err), true
			return c.system(ctx, "deployment.pause", d.StateReason)
		}
	}

	wave, open := -1, false
	for _, t := range d.Targets { // ordered by wave
		if !terminal(t.State) {
			wave, open = t.Wave, true
			break
		}
	}
	if d.Strategy == "canary" && (wave > 0 || !open) && !c.waveSucceeded(0) {
		if !open && c.onlyAlreadyCurrent() {
			return c.finish(ctx, "succeeded", "every device already runs this version")
		}
		return c.finish(ctx, "failed", "no canary device completed the update")
	}
	if !open {
		return c.finishRollout(ctx, failures)
	}
	if wave > 0 && !c.soaked(wave-1) {
		return nil
	}
	for i := range d.Targets {
		t := &d.Targets[i]
		if t.Wave != wave || t.State != "pending" || running >= d.Config.Concurrency {
			continue
		}
		started, err := c.start(ctx, env.devices[t.DeviceID], t)
		if err != nil {
			return err
		}
		if started {
			running++
		}
	}
	return nil
}

func (c *change) waveSucceeded(wave int) bool {
	for _, t := range c.d.Targets {
		if t.Wave == wave && (t.State == "succeeded" || t.State == "skipped" && t.Message == alreadyCurrent) {
			return true
		}
	}
	return false
}

func (c *change) onlyAlreadyCurrent() bool {
	for _, t := range c.d.Targets {
		if t.Message != alreadyCurrent {
			return false
		}
	}
	return true
}

func (c *change) finishRollout(ctx context.Context, failures int) error {
	ok, skipped := 0, 0
	for _, t := range c.d.Targets {
		switch t.State {
		case "succeeded":
			ok++
		case "skipped":
			skipped++
		}
	}
	reason := strconv.Itoa(ok) + " updated"
	if failures > 0 {
		reason += ", " + strconv.Itoa(failures) + " failed"
	}
	if skipped > 0 {
		reason += ", " + strconv.Itoa(skipped) + " skipped"
	}
	if ok == 0 && !c.onlyAlreadyCurrent() {
		return c.finish(ctx, "failed", reason)
	}
	return c.finish(ctx, "succeeded", reason)
}

// work is how long a device may take from its first report to the result.
func (c *change) work() time.Duration {
	// The second health check is the device's own rollback.
	return c.e.cfg.TransferTime + 2*time.Duration(c.d.Config.HealthTimeoutMS)*time.Millisecond
}

const alreadyCurrent = "already runs this version"

// start sends the deployment to one device, or waits a bounded time for a device that is offline.
func (c *change) start(ctx context.Context, dev *store.Device, t *store.Target) (bool, error) {
	d := c.d
	if dev.RevokedAt != nil {
		return false, c.save(ctx, t, "skipped", "the device is revoked")
	}
	if dev.ReservedAt != nil { // since the deployment was created
		return false, c.save(ctx, t, "skipped", "the device is reserved: "+dev.ReservedReason)
	}
	if dev.Status != "online" {
		wait := time.Duration(d.Config.OfflineWaitMS) * time.Millisecond
		if t.WaitingSince == nil {
			t.WaitingSince = &c.now
			return false, c.save(ctx, t, "pending", "waiting for the device to connect")
		}
		if c.now.Sub(*t.WaitingSince) >= wait {
			return false, c.save(ctx, t, "skipped", "the device stayed offline")
		}
		return false, nil
	}
	if dev.CurrentVersion == d.Version && !d.Config.Force {
		if t.Attempts == 0 || t.FromVersion == d.Version {
			return false, c.save(ctx, t, "skipped", alreadyCurrent)
		}
		if dev.Health == "healthy" {
			// An earlier attempt did finish, only its report was lost.
			return false, c.save(ctx, t, "succeeded", "confirmed from the device inventory")
		}
	}
	manifest, sig, keyID, err := store.ReleaseBytes(ctx, c.tx, d.Version)
	if err != nil {
		return false, err
	}
	// The time to reach the device comes on top of the time to do the work. ApplyUpdate takes the rest of it back once
	// the device has begun, so waiting for a device is never held against the release.
	delivery := max(c.e.cfg.CommandTTL, time.Duration(d.Config.OfflineWaitMS)*time.Millisecond)
	deadline := c.now.Add(delivery + c.work())
	cmd := command.Deploy(t.DeviceID, d.CreatedBy, d.ID, d.Version, manifest, sig, keyID, d.Config.HealthTimeoutMS, delivery)
	cmd.ExperimentID = d.ExperimentID
	if err := store.AddCommand(ctx, c.tx, cmd); err != nil {
		return false, err
	}
	c.commands = append(c.commands, cmd)
	t.Attempts++
	t.CommandID, t.DeadlineAt, t.StartedAt = &cmd.ID, &deadline, &c.now
	t.BytesDone, t.BytesTotal, t.WaitingSince, t.HealthySince, t.UnhealthySince = 0, 0, nil, nil, nil
	if t.Attempts == 1 {
		t.FromVersion = dev.CurrentVersion
	}
	return true, c.save(ctx, t, "dispatched", "")
}

// checkSoak watches the updated devices of the last finished wave while they must stay healthy.
func (c *change) checkSoak(ctx context.Context, env *environment) error {
	last := -1
	for _, t := range c.d.Targets {
		if !terminal(t.State) {
			last = t.Wave - 1
			break
		}
	}
	timeout := time.Duration(c.d.Config.HealthTimeoutMS) * time.Millisecond
	for i := range c.d.Targets {
		t := &c.d.Targets[i]
		if t.Wave != last || t.State != "succeeded" {
			continue
		}
		dev := env.devices[t.DeviceID]
		if dev.Status == "online" && !c.e.hub.Heard(dev.ID) {
			continue // stored by an earlier process of the server; the device may be gone
		}
		healthy := dev.Status == "online" && dev.Health == "healthy" && dev.CurrentVersion == c.d.Version
		if dev.Status != "online" {
			timeout = max(timeout, time.Duration(c.d.Config.OfflineWaitMS)*time.Millisecond)
		}
		switch {
		case healthy && t.HealthySince == nil:
			t.HealthySince, t.UnhealthySince = &c.now, nil
		case !healthy && t.UnhealthySince == nil:
			t.HealthySince, t.UnhealthySince = nil, &c.now
		case !healthy && dev.Health == "failed":
			if err := c.save(ctx, t, "failed", "a critical service failed after the update"); err != nil {
				return err
			}
			continue
		case !healthy && c.now.Sub(*t.UnhealthySince) > timeout:
			if err := c.save(ctx, t, "failed", "the device did not stay healthy after the update"); err != nil {
				return err
			}
			continue
		default:
			continue
		}
		if err := store.SaveTarget(ctx, c.tx, t); err != nil {
			return err
		}
	}
	return nil
}

func (c *change) soaked(wave int) bool {
	soak := time.Duration(c.d.Config.SoakMS) * time.Millisecond
	for _, t := range c.d.Targets {
		if t.Wave == wave && t.State == "succeeded" && (t.HealthySince == nil || c.now.Sub(*t.HealthySince) < soak) {
			return false
		}
	}
	return true
}

func (c *change) stopRollout(ctx context.Context, reason string) error {
	c.dirty = true
	c.d.State, c.d.AutoRollback, c.d.Withdrawn, c.d.StateReason = "rolling_back", true, true, "rollout stopped: "+reason
	for i := range c.d.Targets {
		if t := &c.d.Targets[i]; t.State == "pending" {
			if err := c.save(ctx, t, "skipped", "the rollout was stopped"); err != nil {
				return err
			}
		}
	}
	// A lab deployment fails on purpose and must stay repeatable.
	if c.d.ExperimentID == nil {
		c.d.StateReason += "; release quarantined"
		if err := store.QuarantineRelease(ctx, c.tx, c.d.Version, "deployment "+c.d.ID+": "+reason); err != nil {
			return err
		}
		if err := c.system(ctx, "release.quarantine", c.d.Version+": "+reason); err != nil {
			return err
		}
	}
	return c.system(ctx, "deployment.auto_rollback", reason)
}

func (c *change) stepRollback(ctx context.Context, env *environment) error {
	open := false
	for i := range c.d.Targets {
		t := &c.d.Targets[i]
		if inflight(t.State) {
			open = true
			continue
		}
		dev := env.devices[t.DeviceID]
		if t.RollbackCommandID != nil && dev.Status == "online" {
			if cmd := env.commands[*t.RollbackCommandID]; cmd != nil && cmd.State == "expired" && cmd.SentAt == nil {
				t.RollbackCommandID = nil // it never left the server, and the device is back
			}
		}
		updated := t.State == "succeeded" || t.State == "failed" && dev.CurrentVersion == c.d.Version
		if !updated || t.RollbackCommandID != nil || t.FromVersion == c.d.Version {
			continue
		}
		if dev.CurrentVersion != c.d.Version {
			continue // a later deployment already replaced this version
		}
		if t.FromVersion == "" {
			if t.State != "failed" {
				if err := c.save(ctx, t, "failed", "there is no previous version to return to"); err != nil {
					return err
				}
			}
			continue
		}
		wait := time.Duration(c.d.Config.OfflineWaitMS+c.d.Config.HealthTimeoutMS)*time.Millisecond + 2*c.e.cfg.CommandTTL
		cmd := command.Rollback(t.DeviceID, c.d.CreatedBy, c.d.ID, c.d.StateReason, wait)
		cmd.ExperimentID = c.d.ExperimentID
		if err := store.AddCommand(ctx, c.tx, cmd); err != nil {
			return err
		}
		c.commands = append(c.commands, cmd)
		deadline := c.now.Add(wait)
		t.RollbackCommandID, t.DeadlineAt = &cmd.ID, &deadline
		if err := c.save(ctx, t, "rolling_back", "returning to "+t.FromVersion); err != nil {
			return err
		}
		open = true
	}
	if open {
		return nil
	}
	restored, broken := 0, 0
	for _, t := range c.d.Targets {
		switch {
		case t.State == "rolled_back":
			restored++
		case t.State == "failed" && (c.d.AutoRollback || t.RollbackCommandID != nil):
			broken++
		}
	}
	reason := c.d.StateReason
	switch {
	case broken > 0:
		return c.finish(ctx, "failed", reason+"; "+strconv.Itoa(broken)+" not restored")
	case restored == 0:
		return c.finish(ctx, "failed", reason+"; no device had been changed")
	}
	return c.finish(ctx, "rolled_back", reason+"; "+strconv.Itoa(restored)+" back on the previous version")
}

// phases orders the steps that lead to a result. A device never goes back within one attempt.
var phases = map[string]int{"dispatched": 0, "verifying": 1, "downloading": 2, "installing": 3, "switching": 4, "health_check": 5}

// news tells whether an update is newer than what is known. Updates are ordered by the device's own stamp, so repeated
// and delayed ones have no effect. An older stamp also counts when it can only come from a clock that was set back: with a
// later step, or with the result of the only attempt there was.
func news(t *store.Target, u fleet.Update) bool {
	if u.AtMs != t.LastUpdateMs {
		from, open := phases[t.State]
		to, step := phases[u.State]
		return u.AtMs > t.LastUpdateMs || open && (step && to > from || !step && t.Attempts == 1)
	}
	return u.State != t.State && t.State != "dispatched" // else it repeats the end of the attempt before
}

// cameBack returns a device that was away while its deployment was rolled back and now reports the withdrawn version. The
// deployment is opened again if needed, and the rollback sends the command that the other devices got. A device that
// answered that command is not asked again.
func (c *change) cameBack(ctx context.Context, t *store.Target, u fleet.Update) error {
	if !c.d.Withdrawn || u.State != "succeeded" || t.CommandID == nil || t.State != "failed" && t.State != "skipped" {
		return nil
	}
	if t.RollbackCommandID != nil {
		if cmd, err := store.GetCommand(ctx, c.tx, *t.RollbackCommandID); err != nil || cmd == nil || cmd.State != "expired" {
			return err
		}
	}
	var elsewhere, running bool
	if err := c.tx.QueryRow(ctx, `SELECT EXISTS (SELECT 1 FROM deployment_targets t JOIN deployments d ON d.id=t.deployment_id
			WHERE t.device_id=$1 AND d.id <> $2 AND (t.active OR t.started_at > $3)),
		(SELECT current_version=$4 FROM devices WHERE id=$1)`, t.DeviceID, c.d.ID, c.d.FinishedAt, c.d.Version).Scan(&elsewhere, &running); err != nil {
		return err
	}
	if elsewhere || u.Replayed && !running {
		return nil
	}
	if c.d.Finished() {
		c.reopen("rolling_back", t.DeviceID+" returned with the withdrawn version")
	}
	t.Active, t.RollbackCommandID, t.LastUpdateMs = true, nil, u.AtMs
	return c.save(ctx, t, "succeeded", "returned with the withdrawn version")
}

// ApplyUpdate records progress reported by a device.
func (e *Engine) ApplyUpdate(ctx context.Context, device string, u fleet.Update) (string, error) {
	version := ""
	_, err := e.change(ctx, u.DeploymentID, func(c *change) error {
		var t *store.Target
		for i := range c.d.Targets {
			if c.d.Targets[i].DeviceID == device {
				t = &c.d.Targets[i]
			}
		}
		if t == nil || t.State == "pending" || !news(t, u) {
			return nil
		}
		if c.d.Finished() || c.d.State == "rolling_back" && t.State == "failed" && t.RollbackCommandID != nil {
			if err := c.cameBack(ctx, t, u); err != nil || t.State != "succeeded" {
				return err
			}
			version = c.d.Version
			return c.runs(ctx, device, version, t.FromVersion)
		}
		if !t.Active {
			return nil
		}
		if terminal(t.State) && !(t.State == "succeeded" && (u.State == "rolling_back" || u.State == "rolled_back" || u.State == "failed")) &&
			!((t.State == "failed" || t.State == "skipped" && t.CommandID != nil) && t.RollbackCommandID == nil && (u.State == "succeeded" || u.State == "rolled_back")) {
			return nil
		}
		if t.State == "dispatched" && t.Attempts > 1 {
			// The first word after a retry must belong to the new command, not to the attempt before it.
			cmd, err := store.GetCommand(ctx, c.tx, *t.CommandID)
			if err != nil {
				return err
			}
			if terminal(u.State) && cmd.AcceptedAt == nil && cmd.State != "rejected" {
				return nil
			}
		}
		if t.RollbackCommandID != nil && u.State != "rolling_back" && u.State != "rolled_back" && u.State != "failed" {
			return nil // left over from before the rollback was ordered
		}
		if t.State == "dispatched" && inflight(u.State) {
			if deadline := c.now.Add(c.work()); t.DeadlineAt != nil && deadline.Before(*t.DeadlineAt) {
				t.DeadlineAt = &deadline
			}
		}
		t.LastUpdateMs = u.AtMs
		if u.BytesTotal > 0 {
			t.BytesDone, t.BytesTotal = u.BytesDone, u.BytesTotal
		}
		switch u.State {
		case "succeeded":
			version = c.d.Version
			if err := c.runs(ctx, device, version, t.FromVersion); err != nil {
				return err
			}
		case "rolled_back":
			if version = t.FromVersion; version != "" {
				if err := c.runs(ctx, device, version, ""); err != nil {
					return err
				}
			}
		}
		return c.save(ctx, t, u.State, u.Message)
	})
	if ae, ok := apierr.As(err); ok && ae.Code == "not_found" {
		return "", nil
	}
	if err == nil {
		e.Wake()
	}
	return version, err
}
