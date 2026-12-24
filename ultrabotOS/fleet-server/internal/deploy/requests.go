package deploy

import (
	"context"
	"encoding/json"
	"net/http"
	"slices"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

type Request struct {
	Version         string     `json:"version"`
	DeviceIDs       []string   `json:"device_ids"`
	Group           string     `json:"group"`
	All             bool       `json:"all"`
	Strategy        string     `json:"strategy"`
	CanaryCount     *int       `json:"canary_count"`
	Concurrency     *int       `json:"concurrency"`
	MaxFailures     *int       `json:"max_failures"`
	HealthTimeoutMS *int64     `json:"health_timeout_ms"`
	SoakMS          *int64     `json:"soak_ms"`
	MaxRetries      *int       `json:"max_retries"`
	OfflineWaitMS   *int64     `json:"offline_wait_ms"`
	ScheduledAt     *time.Time `json:"scheduled_at"`
	Force           bool       `json:"force"`

	experimentID *string
}

func pick[T int | int64](name string, v *T, def, lo, hi T, err *error) T {
	if v == nil {
		return def
	}
	if (*v < lo || *v > hi) && *err == nil {
		*err = apierr.Field("%s must be between %d and %d", name, lo, hi)
	}
	return *v
}

func (r *Request) config() (store.DeployConfig, error) {
	var err error
	c := store.DeployConfig{
		CanaryCount:     pick("canary_count", r.CanaryCount, 1, 1, 1000, &err),
		Concurrency:     pick("concurrency", r.Concurrency, 2, 1, 1000, &err),
		MaxFailures:     pick("max_failures", r.MaxFailures, 0, 0, 1000, &err),
		HealthTimeoutMS: pick("health_timeout_ms", r.HealthTimeoutMS, 30000, 1000, 600000, &err),
		SoakMS:          pick("soak_ms", r.SoakMS, 5000, 0, 3600000, &err),
		MaxRetries:      pick("max_retries", r.MaxRetries, 0, 0, 5, &err),
		OfflineWaitMS:   pick("offline_wait_ms", r.OfflineWaitMS, 60000, 0, 3600000, &err),
		Force:           r.Force,
	}
	return c, err
}

// Create validates a request and stores the deployment. It starts at the next step of the engine.
func (e *Engine) Create(ctx context.Context, r Request, actor string) (*store.Deployment, error) {
	if r.Strategy == "" {
		r.Strategy = "canary"
	}
	if r.Strategy != "canary" && r.Strategy != "rolling" {
		return nil, apierr.Field("strategy must be canary or rolling")
	}
	cfg, err := r.config()
	if err != nil {
		return nil, err
	}
	if !release.ValidVersion(r.Version) {
		return nil, apierr.Field("version must be MAJOR.MINOR.PATCH")
	}
	chosen := 0
	for _, set := range []bool{len(r.DeviceIDs) > 0, r.Group != "", r.All} {
		if set {
			chosen++
		}
	}
	if chosen != 1 {
		return nil, apierr.Field("choose exactly one of device_ids, group and all")
	}
	if len(r.DeviceIDs) > 1000 {
		return nil, apierr.Field("at most 1000 devices")
	}
	now := time.Now().UTC().Truncate(time.Microsecond)
	if r.ScheduledAt != nil && (r.ScheduledAt.Before(now.Add(-time.Minute)) || r.ScheduledAt.After(now.AddDate(1, 0, 0))) {
		return nil, apierr.Field("scheduled_at must lie within the next year")
	}
	d := &store.Deployment{ID: store.NewID(), Version: r.Version, Strategy: r.Strategy, State: "running", Config: cfg, CreatedBy: actor,
		CreatedAt: now, StartedAt: &now, ExperimentID: r.experimentID}
	if r.ScheduledAt != nil && r.ScheduledAt.After(now) {
		at := r.ScheduledAt.UTC()
		d.State, d.ScheduledAt, d.StartedAt = "scheduled", &at, nil
	}
	err = e.st.Tx(ctx, func(tx pgx.Tx) error {
		devices, err := chooseDevices(ctx, tx, r)
		if err != nil {
			return err
		}
		m, err := deployable(ctx, tx, r.Version, r.experimentID != nil)
		if err != nil {
			return err
		}
		if !r.Force {
			for _, dev := range devices {
				if dev.Arch != "" && dev.Arch != m.Arch || dev.Profile != "" && !slices.Contains(m.Profiles, dev.Profile) {
					return apierr.Conflict("incompatible_device", "release %s is not made for %s (%s, %s)", r.Version, dev.ID, dev.Arch, dev.Profile)
				}
			}
			if !slices.ContainsFunc(devices, func(dev store.Device) bool { return dev.CurrentVersion != r.Version }) {
				return apierr.Conflict("nothing_to_do", "every chosen device already runs %s", r.Version)
			}
		}
		if d.State == "running" {
			if err := claimable(ctx, tx, devices, d); err != nil {
				return err
			}
		}
		if _, err := tx.Exec(ctx, `INSERT INTO deployments(id,version,strategy,state,config,created_by,created_at,scheduled_at,started_at,experiment_id)
			VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10)`, d.ID, d.Version, d.Strategy, d.State, d.Config, d.CreatedBy, d.CreatedAt, d.ScheduledAt, d.StartedAt, d.ExperimentID); err != nil {
			return err
		}
		d.Targets = plan(d, devices)
		for _, t := range d.Targets {
			if _, err := tx.Exec(ctx, `INSERT INTO deployment_targets(deployment_id,device_id,wave,from_version,active) VALUES ($1,$2,$3,$4,$5)`,
				d.ID, t.DeviceID, t.Wave, t.FromVersion, t.Active); err != nil {
				return err
			}
		}
		return nil
	})
	if store.IsUnique(err) {
		return nil, apierr.Conflict("device_busy", "a chosen device already has an active deployment")
	}
	if err != nil {
		return nil, err
	}
	e.bus.Publish("deployment", d)
	e.Wake()
	return d, nil
}

func chooseDevices(ctx context.Context, tx pgx.Tx, r Request) ([]store.Device, error) {
	ids := slices.Clone(r.DeviceIDs)
	if len(ids) == 0 {
		all, err := store.ListDevices(ctx, tx)
		if err != nil {
			return nil, err
		}
		reserved := 0
		for _, d := range all {
			if d.RevokedAt == nil && d.EnrolledAt != nil && (r.All || d.GroupName != nil && *d.GroupName == r.Group) {
				if d.ReservedAt != nil {
					reserved++
					continue
				}
				ids = append(ids, d.ID)
			}
		}
		if len(ids) == 0 && reserved > 0 {
			return nil, apierr.Conflict("device_reserved", "every matching device is reserved")
		}
		if len(ids) == 0 {
			return nil, apierr.Conflict("no_devices", "no enrolled device matches")
		}
	}
	slices.Sort(ids)
	ids = slices.Compact(ids)
	devices, err := store.LockDevices(ctx, tx, ids)
	if err != nil {
		return nil, err
	}
	if len(devices) != len(ids) {
		for _, id := range ids {
			if !slices.ContainsFunc(devices, func(d store.Device) bool { return d.ID == id }) {
				return nil, apierr.NotFound("device " + store.Clean(id, 64))
			}
		}
	}
	for _, d := range devices {
		if d.RevokedAt != nil {
			return nil, apierr.Conflict("device_revoked", "device %s is revoked", d.ID)
		}
		if d.ReservedAt != nil {
			return nil, apierr.Conflict("device_reserved", "device %s is reserved by %s: %s", d.ID, d.ReservedBy, d.ReservedReason)
		}
	}
	return devices, nil
}

func deployable(ctx context.Context, tx pgx.Tx, version string, lab bool) (*release.Manifest, error) {
	rel, err := store.GetRelease(ctx, tx, version)
	if err != nil {
		return nil, err
	}
	if rel == nil {
		return nil, apierr.NotFound("release " + version)
	}
	if rel.Status != "available" && !lab {
		return nil, apierr.Conflict("release_quarantined", "release %s is quarantined: %s", version, rel.QuarantineReason)
	}
	if !rel.SignatureValid {
		return nil, apierr.Conflict("signature_invalid", "the stored signature of release %s is not valid", version)
	}
	var m release.Manifest
	return &m, json.Unmarshal(rel.Manifest, &m)
}

// claimable needs the device rows locked, which makes the check and the claim one step.
func claimable(ctx context.Context, tx pgx.Tx, devices []store.Device, d *store.Deployment) error {
	ids := make([]string, len(devices))
	for i := range devices {
		ids[i] = devices[i].ID
	}
	var busy *string
	if err := tx.QueryRow(ctx, `SELECT string_agg(device_id, ', ' ORDER BY device_id) FROM deployment_targets WHERE active AND device_id = ANY($1) AND deployment_id <> $2`,
		ids, d.ID).Scan(&busy); err != nil {
		return err
	}
	if busy != nil {
		return apierr.Conflict("device_busy", "already in an active deployment: %s", *busy)
	}
	if d.ExperimentID != nil {
		return nil
	}
	if err := tx.QueryRow(ctx, `SELECT string_agg(device_id, ', ' ORDER BY device_id) FROM experiments WHERE state='running' AND device_id = ANY($1) AND kind <> 'server_interruption'`,
		ids).Scan(&busy); err != nil {
		return err
	}
	if busy != nil {
		return apierr.Conflict("device_busy", "a reliability experiment is running on: %s", *busy)
	}
	return nil
}

// plan orders devices into waves. Connected, healthy devices go first, so the canary gives an answer soon.
func plan(d *store.Deployment, devices []store.Device) []store.Target {
	score := func(x store.Device) int {
		s := 0
		if x.Status != "online" {
			s += 2
		}
		if x.Health != "healthy" {
			s++
		}
		if x.CurrentVersion == d.Version && !d.Config.Force {
			s += 4
		}
		return s
	}
	devices = slices.Clone(devices)
	slices.SortStableFunc(devices, func(a, b store.Device) int {
		if n := score(a) - score(b); n != 0 {
			return n
		}
		return strings.Compare(a.ID, b.ID)
	})
	out := make([]store.Target, len(devices))
	for i, dev := range devices {
		wave := i / d.Config.Concurrency
		if d.Strategy == "canary" {
			wave = 0
			if i >= d.Config.CanaryCount {
				wave = 1 + (i-d.Config.CanaryCount)/d.Config.Concurrency
			}
		}
		out[i] = store.Target{DeploymentID: d.ID, DeviceID: dev.ID, State: "pending", Wave: wave, FromVersion: dev.CurrentVersion, Active: d.State == "running"}
	}
	return out
}

func (c *change) lockTargets(ctx context.Context) ([]store.Device, error) {
	ids := make([]string, len(c.d.Targets))
	for i, t := range c.d.Targets {
		ids[i] = t.DeviceID
	}
	return store.LockDevices(ctx, c.tx, ids)
}

func (c *change) stepScheduled(ctx context.Context) error {
	if c.d.CancelRequested {
		return c.finish(ctx, "cancelled", "cancelled before it started")
	}
	if c.d.ScheduledAt != nil && c.now.Before(*c.d.ScheduledAt) {
		return nil
	}
	if _, err := deployable(ctx, c.tx, c.d.Version, false); err != nil {
		return c.finish(ctx, "failed", message(err))
	}
	devices, err := c.lockTargets(ctx)
	if err != nil {
		return err
	}
	if err := claimable(ctx, c.tx, devices, c.d); err != nil {
		ae, ok := apierr.As(err)
		if !ok {
			return err
		}
		if c.now.Sub(*c.d.ScheduledAt) > c.e.cfg.ScheduleGrace {
			return c.finish(ctx, "failed", "could not start: "+ae.Message)
		}
		if reason := "waiting: " + ae.Message; reason != c.d.StateReason {
			c.d.StateReason, c.dirty = reason, true
		}
		return nil
	}
	c.d.State, c.d.StateReason, c.d.StartedAt, c.dirty = "running", "", &c.now, true
	c.d.Targets = plan(c.d, devices)
	for i := range c.d.Targets {
		if err := store.SaveTarget(ctx, c.tx, &c.d.Targets[i]); err != nil {
			return err
		}
	}
	c.e.Wake()
	return c.system(ctx, "deployment.start", "scheduled time reached")
}

func message(err error) string {
	if ae, ok := apierr.As(err); ok {
		return ae.Message
	}
	return "internal error"
}

func wrongState(d *store.Deployment, action string) error {
	return apierr.New(http.StatusConflict, "wrong_state", "a deployment that is %s cannot be asked to %s", strings.ReplaceAll(d.State, "_", " "), action)
}

func (e *Engine) act(ctx context.Context, id string, fn func(c *change) error) (*store.Deployment, error) {
	d, err := e.change(ctx, id, func(c *change) error { c.dirty = true; return fn(c) })
	if store.IsUnique(err) {
		return nil, apierr.Conflict("device_busy", "a device of this deployment is in another active deployment")
	}
	if err == nil {
		e.Wake()
	}
	return d, err
}

func (e *Engine) Pause(ctx context.Context, id, actor string) (*store.Deployment, error) {
	return e.act(ctx, id, func(c *change) error {
		if c.d.State != "running" || c.d.CancelRequested {
			return wrongState(c.d, "pause")
		}
		c.d.State, c.d.StateReason = "paused", "paused by "+actor
		return nil
	})
}

func (e *Engine) Resume(ctx context.Context, id string) (*store.Deployment, error) {
	return e.act(ctx, id, func(c *change) error {
		if c.d.State != "paused" || c.d.CancelRequested {
			return wrongState(c.d, "resume")
		}
		if _, err := deployable(ctx, c.tx, c.d.Version, c.d.ExperimentID != nil); err != nil {
			return err
		}
		c.d.State, c.d.StateReason = "running", ""
		return nil
	})
}

func (e *Engine) Cancel(ctx context.Context, id, actor string) (*store.Deployment, error) {
	return e.act(ctx, id, func(c *change) error {
		if c.d.State != "scheduled" && c.d.State != "running" && c.d.State != "paused" || c.d.CancelRequested {
			return wrongState(c.d, "cancel")
		}
		c.d.CancelRequested, c.d.StateReason = true, "cancelled by "+actor+"; waiting for devices that already started"
		// Commands that never left the server can still be withdrawn.
		_, err := c.tx.Exec(ctx, `UPDATE commands SET state='expired', message='withdrawn', finished_at=now() WHERE deployment_id=$1 AND state='pending'`, id)
		return err
	})
}

// Rollback returns every updated target to the version it had before this deployment.
func (e *Engine) Rollback(ctx context.Context, id, actor string) (*store.Deployment, error) {
	return e.act(ctx, id, func(c *change) error {
		if c.d.State == "scheduled" || c.d.State == "rolling_back" || c.d.State == "rolled_back" {
			return wrongState(c.d, "roll back")
		}
		devices, err := c.lockTargets(ctx)
		if err != nil {
			return err
		}
		current := map[string]string{}
		for _, dev := range devices {
			current[dev.ID] = dev.CurrentVersion
		}
		possible, noPrevious := false, false
		for _, t := range c.d.Targets {
			if inflight(t.State) || (t.State == "succeeded" || t.State == "failed") && current[t.DeviceID] == c.d.Version && t.FromVersion != c.d.Version {
				possible = possible || t.FromVersion != ""
				noPrevious = noPrevious || t.FromVersion == ""
			}
		}
		if !possible {
			if noPrevious {
				return apierr.Conflict("no_previous_version", "the devices had no version before this deployment")
			}
			return apierr.Conflict("nothing_to_do", "no device still runs the version of this deployment")
		}
		if err := claimable(ctx, c.tx, devices, c.d); err != nil {
			return err
		}
		if c.d.Finished() {
			c.d.AutoRollback = false
			c.reopen("rolling_back", "")
		}
		c.d.State, c.d.StateReason, c.d.CancelRequested = "rolling_back", "rollback requested by "+actor, false
		c.d.Withdrawn = true
		for i := range c.d.Targets {
			t := &c.d.Targets[i]
			t.Active, t.RollbackCommandID = true, nil
			if t.State == "pending" {
				if err := c.save(ctx, t, "skipped", "the deployment was rolled back"); err != nil {
					return err
				}
			}
			if err := store.SaveTarget(ctx, c.tx, t); err != nil {
				return err
			}
		}
		return nil
	})
}

// Retry runs the targets that did not end well again.
func (e *Engine) Retry(ctx context.Context, id string) (*store.Deployment, error) {
	return e.act(ctx, id, func(c *change) error {
		switch c.d.State {
		case "failed", "cancelled", "rolled_back", "paused", "succeeded":
		default:
			return wrongState(c.d, "retry")
		}
		if c.d.ExperimentID != nil {
			return apierr.Conflict("wrong_state", "a lab deployment belongs to its experiment")
		}
		if _, err := deployable(ctx, c.tx, c.d.Version, false); err != nil {
			return err
		}
		devices, err := c.lockTargets(ctx)
		if err != nil {
			return err
		}
		if err := claimable(ctx, c.tx, devices, c.d); err != nil {
			return err
		}
		current := map[string]string{}
		for _, dev := range devices {
			current[dev.ID] = dev.CurrentVersion
		}
		again := 0
		for i := range c.d.Targets {
			t := &c.d.Targets[i]
			t.Active = true
			if bad(t.State) || t.State == "skipped" && t.Message != alreadyCurrent {
				again++
				t.AttemptBase, t.CommandID, t.RollbackCommandID, t.WaitingSince = t.Attempts, nil, nil, nil
				t.HealthySince, t.UnhealthySince, t.DeadlineAt = nil, nil, nil
				if current[t.DeviceID] != c.d.Version {
					t.FromVersion = current[t.DeviceID]
				}
				if err := c.save(ctx, t, "pending", "retry requested"); err != nil {
					return err
				}
			} else if err := store.SaveTarget(ctx, c.tx, t); err != nil {
				return err
			}
		}
		if again == 0 {
			return apierr.Conflict("nothing_to_do", "no target needs a retry")
		}
		if c.d.Finished() {
			c.reopen("running", "retry")
		}
		c.d.State, c.d.StateReason, c.d.CancelRequested, c.d.AutoRollback, c.d.Withdrawn = "running", "retry", false, false, false
		return nil
	})
}

// CreateLab starts the deployment that belongs to an experiment: one device, no retries, no quarantine.
func (e *Engine) CreateLab(ctx context.Context, x *store.Experiment, version string, healthTimeoutMS int64) (*store.Deployment, error) {
	one, zero, none := 1, 0, int64(0)
	wait := int64(5000)
	return e.Create(ctx, Request{Version: version, DeviceIDs: []string{x.Device()}, Strategy: "rolling", Concurrency: &one, MaxFailures: &zero,
		MaxRetries: &zero, SoakMS: &none, HealthTimeoutMS: &healthTimeoutMS, OfflineWaitMS: &wait, experimentID: &x.ID}, x.CreatedBy)
}
