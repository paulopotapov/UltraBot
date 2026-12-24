package store

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"strings"
	"time"
	"unicode/utf8"
)

// where collects optional filters.
type where struct {
	parts []string
	args  []any
}

func (w *where) add(cond string, arg any) {
	w.args = append(w.args, arg)
	w.parts = append(w.parts, strings.ReplaceAll(cond, "?", fmt.Sprintf("$%d", len(w.args))))
}

func (w *where) opt(cond, arg string) {
	if arg != "" {
		w.add(cond, arg)
	}
}

func (w *where) sql() string {
	if len(w.parts) == 0 {
		return ""
	}
	return " WHERE " + strings.Join(w.parts, " AND ")
}

// Page selects the newest rows, or those that follow the row with this time and id.
type Page struct {
	Limit    int
	Before   *time.Time
	BeforeID string
}

func (w *where) page(col, idType string, p Page) string {
	switch {
	case p.Before != nil && p.BeforeID != "":
		w.args = append(w.args, *p.Before, p.BeforeID)
		w.parts = append(w.parts, fmt.Sprintf("(%s, id) < ($%d, $%d::text::%s)", col, len(w.args)-1, len(w.args), idType))
	case p.Before != nil:
		w.add(col+" < ?", *p.Before)
	}
	w.args = append(w.args, p.Limit)
	return fmt.Sprintf("%s ORDER BY %s DESC, id DESC LIMIT $%d", w.sql(), col, len(w.args))
}

// Devices

func GetDevice(ctx context.Context, q Q, id string) (*Device, error) {
	return one[Device](ctx, q, `SELECT * FROM devices WHERE id=$1`, id)
}

func ListDevices(ctx context.Context, q Q) ([]Device, error) {
	return many[Device](ctx, q, `SELECT * FROM devices ORDER BY id`)
}

// LockDevices serializes every operation that claims devices for a deployment or an experiment.
func LockDevices(ctx context.Context, q Q, ids []string) ([]Device, error) {
	return many[Device](ctx, q, `SELECT * FROM devices WHERE id = ANY($1) ORDER BY id FOR NO KEY UPDATE`, ids)
}

func ListGroups(ctx context.Context, q Q) ([]Group, error) {
	return many[Group](ctx, q, `SELECT g.*, (SELECT count(*) FROM devices d WHERE d.group_name=g.name) AS devices FROM device_groups g ORDER BY name`)
}

func Telemetry(ctx context.Context, q Q, device string, since time.Time, bucket time.Duration) ([]Point, error) {
	return many[Point](ctx, q, `SELECT max(at) AS at, avg(cpu_percent) AS cpu_percent, avg(mem_used_bytes)::bigint AS mem_used_bytes,
		max(mem_limit_bytes) AS mem_limit_bytes, avg(disk_used_bytes)::bigint AS disk_used_bytes, max(disk_total_bytes) AS disk_total_bytes,
		avg(rx_bps) AS rx_bps, avg(tx_bps) AS tx_bps, avg(rtt_ms) AS rtt_ms
		FROM telemetry WHERE device_id=$1 AND at >= $2 GROUP BY date_bin($3::interval, at, 'epoch') ORDER BY 1`, device, since, bucket)
}

// Events

// AddEvent stores an event once and reports whether it was new.
func AddEvent(ctx context.Context, q Q, e *Event) (bool, error) {
	if e.ID == "" {
		e.ID = NewID()
	}
	if e.Attrs == nil {
		e.Attrs = map[string]string{}
	}
	if e.Severity == "" {
		e.Severity = "info"
	}
	if e.ReceivedAt.IsZero() {
		e.ReceivedAt = time.Now().UTC()
	}
	if e.At.IsZero() {
		e.At = e.ReceivedAt
	}
	tag, err := q.Exec(ctx, `INSERT INTO events(id,device_id,at,received_at,kind,severity,service,experiment_id,message,attrs,source)
		VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11) ON CONFLICT DO NOTHING`,
		e.ID, e.DeviceID, e.At, e.ReceivedAt, e.Kind, e.Severity, e.Service, e.ExperimentID, e.Message, e.Attrs, e.Source)
	return err == nil && tag.RowsAffected() == 1, err
}

type EventFilter struct {
	Device, Kind, Severity string
	Page
}

func ListEvents(ctx context.Context, q Q, f EventFilter) ([]Event, error) {
	var w where
	w.opt("device_id = ?", f.Device)
	w.opt("kind = ?", f.Kind)
	w.opt("severity = ?", f.Severity)
	tail := w.page("at", "text", f.Page)
	return many[Event](ctx, q, `SELECT * FROM events`+tail, w.args...)
}

// EventsForExperiment returns what was recorded for the device, or for the whole fleet when device is empty.
func EventsForExperiment(ctx context.Context, q Q, device string, since time.Time) ([]Event, error) {
	if device == "" {
		return many[Event](ctx, q, `SELECT * FROM events WHERE at >= $1 AND (kind LIKE 'server.%' OR kind LIKE 'device.%' OR kind='agent.reconnected') ORDER BY at, seq`, since)
	}
	return many[Event](ctx, q, `SELECT * FROM events WHERE device_id=$1 AND at >= $2 ORDER BY at, seq`, device, since)
}

// Commands

func AddCommand(ctx context.Context, q Q, c *Command) error {
	c.State, c.LogLines, c.CreatedAt = "pending", []string{}, time.Now().UTC().Truncate(time.Microsecond)
	_, err := q.Exec(ctx, `INSERT INTO commands(id,device_id,kind,params,payload,created_by,created_at,expires_at,deployment_id,experiment_id)
		VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10)`,
		c.ID, c.DeviceID, c.Kind, c.Params, c.Payload, c.CreatedBy, c.CreatedAt, c.ExpiresAt, c.DeploymentID, c.ExperimentID)
	return err
}

func GetCommand(ctx context.Context, q Q, id string) (*Command, error) {
	return one[Command](ctx, q, `SELECT * FROM commands WHERE id=$1`, id)
}

type CommandFilter struct {
	Device, State string
	Page
}

func ListCommands(ctx context.Context, q Q, f CommandFilter) ([]Command, error) {
	var w where
	w.opt("device_id = ?", f.Device)
	w.opt("state = ?", f.State)
	tail := w.page("created_at", "uuid", f.Page)
	return many[Command](ctx, q, `SELECT * FROM commands`+tail, w.args...)
}

// Releases

func GetRelease(ctx context.Context, q Q, version string) (*Release, error) {
	r, err := one[Release](ctx, q, releaseSQL+` WHERE version=$1`, version)
	if r != nil {
		r.readable()
	}
	return r, err
}

func ListReleases(ctx context.Context, q Q) ([]Release, error) {
	rs, err := many[Release](ctx, q, releaseSQL+` ORDER BY string_to_array(version,'.')::int[] DESC`)
	for i := range rs {
		rs[i].readable()
	}
	return rs, err
}

// readable replaces a damaged manifest, which would otherwise spoil the whole answer it is part of. The stored bytes stay
// as they are, and verifying the release names the damage.
func (r *Release) readable() {
	if !json.Valid(r.Manifest) || !utf8.Valid(r.Manifest) {
		r.Manifest = json.RawMessage(`{"services":[],"profiles":[]}`)
	}
}

const releaseSQL = `SELECT version,name,notes,status,quarantine_reason,manifest,signature,key_id,signature_valid,
	verified_at,sha256,size,uploaded_by,uploaded_at FROM releases`

// ReleaseBytes returns the exact signed manifest and its signature.
func ReleaseBytes(ctx context.Context, q Q, version string) (manifest, sig []byte, keyID string, err error) {
	err = q.QueryRow(ctx, `SELECT manifest, signature, key_id FROM releases WHERE version=$1`, version).Scan(&manifest, &sig, &keyID)
	return
}

// QuarantineRelease keeps the reason of an earlier quarantine.
func QuarantineRelease(ctx context.Context, q Q, version, reason string) error {
	_, err := q.Exec(ctx, `UPDATE releases SET status='quarantined', quarantine_reason=$2 WHERE version=$1 AND status <> 'quarantined'`, version, reason)
	return err
}

// Deployments

func withTargets(ctx context.Context, q Q, ds []Deployment) error {
	if len(ds) == 0 {
		return nil
	}
	ids := make([]string, len(ds))
	at := map[string]int{}
	for i := range ds {
		ids[i], at[ds[i].ID], ds[i].Targets = ds[i].ID, i, []Target{}
	}
	ts, err := many[Target](ctx, q, `SELECT * FROM deployment_targets WHERE deployment_id = ANY($1::uuid[]) ORDER BY wave, device_id`, ids)
	for _, t := range ts {
		d := &ds[at[t.DeploymentID]]
		d.Targets = append(d.Targets, t)
	}
	return err
}

func GetDeployment(ctx context.Context, q Q, id string) (*Deployment, error) {
	return getDeployment(ctx, q, id, "")
}

// LockDeployment is the entry point of every state change; holding the row makes the change exclusive.
func LockDeployment(ctx context.Context, q Q, id string) (*Deployment, error) {
	return getDeployment(ctx, q, id, " FOR UPDATE")
}

func getDeployment(ctx context.Context, q Q, id, lock string) (*Deployment, error) {
	if !ValidID(id) {
		return nil, nil
	}
	ds, err := many[Deployment](ctx, q, `SELECT * FROM deployments WHERE id=$1`+lock, id)
	if err != nil || len(ds) == 0 {
		return nil, err
	}
	if err := withTargets(ctx, q, ds); err != nil {
		return nil, err
	}
	return &ds[0], nil
}

func ListDeployments(ctx context.Context, q Q, state string, p Page) ([]Deployment, error) {
	var w where
	if state == "active" {
		w.parts = append(w.parts, "state IN ('scheduled','running','paused','rolling_back')")
	} else {
		w.opt("state = ?", state)
	}
	tail := w.page("created_at", "uuid", p)
	ds, err := many[Deployment](ctx, q, `SELECT * FROM deployments`+tail, w.args...)
	if err != nil {
		return nil, err
	}
	return ds, withTargets(ctx, q, ds)
}

func OpenDeploymentIDs(ctx context.Context, q Q) ([]string, error) {
	return ids(ctx, q, `SELECT id::text FROM deployments WHERE state IN ('scheduled','running','paused','rolling_back') ORDER BY created_at`)
}

func ids(ctx context.Context, q Q, sql string, args ...any) ([]string, error) {
	rows, err := q.Query(ctx, sql, args...)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := []string{}
	for rows.Next() {
		var s string
		if err := rows.Scan(&s); err != nil {
			return nil, err
		}
		out = append(out, s)
	}
	return out, rows.Err()
}

func SaveDeployment(ctx context.Context, q Q, d *Deployment) error {
	_, err := q.Exec(ctx, `UPDATE deployments SET state=$2,state_reason=$3,started_at=$4,finished_at=$5,cancel_requested=$6,auto_rollback=$7,withdrawn=$8 WHERE id=$1`,
		d.ID, d.State, d.StateReason, d.StartedAt, d.FinishedAt, d.CancelRequested, d.AutoRollback, d.Withdrawn)
	return err
}

func SaveTarget(ctx context.Context, q Q, t *Target) error {
	_, err := q.Exec(ctx, `UPDATE deployment_targets SET state=$3,wave=$4,from_version=$5,attempts=$6,attempt_base=$7,message=$8,bytes_done=$9,
		bytes_total=$10,command_id=$11,rollback_command_id=$12,last_update_ms=$13,waiting_since=$14,healthy_since=$15,unhealthy_since=$16,
		deadline_at=$17,started_at=$18,finished_at=$19,active=$20 WHERE deployment_id=$1 AND device_id=$2`,
		t.DeploymentID, t.DeviceID, t.State, t.Wave, t.FromVersion, t.Attempts, t.AttemptBase, t.Message, t.BytesDone,
		t.BytesTotal, t.CommandID, t.RollbackCommandID, t.LastUpdateMs, t.WaitingSince, t.HealthySince, t.UnhealthySince,
		t.DeadlineAt, t.StartedAt, t.FinishedAt, t.Active)
	return err
}

// Experiments

func GetExperiment(ctx context.Context, q Q, id string) (*Experiment, error) {
	if !ValidID(id) {
		return nil, nil
	}
	return one[Experiment](ctx, q, `SELECT * FROM experiments WHERE id=$1`, id)
}

func LockExperiment(ctx context.Context, q Q, id string) (*Experiment, error) {
	if !ValidID(id) {
		return nil, nil
	}
	return one[Experiment](ctx, q, `SELECT * FROM experiments WHERE id=$1 FOR UPDATE`, id)
}

func ListExperiments(ctx context.Context, q Q, device, kind string, p Page) ([]Experiment, error) {
	var w where
	w.opt("device_id = ?", device)
	w.opt("kind = ?", kind)
	tail := w.page("started_at", "uuid", p)
	return many[Experiment](ctx, q, `SELECT * FROM experiments`+tail, w.args...)
}

func RunningExperiments(ctx context.Context, q Q) ([]Experiment, error) {
	return many[Experiment](ctx, q, `SELECT * FROM experiments WHERE state='running' ORDER BY started_at`)
}

func AddExperiment(ctx context.Context, q Q, x *Experiment) error {
	_, err := q.Exec(ctx, `INSERT INTO experiments(id,kind,device_id,service,duration_ms,magnitude,state,expected,baseline,created_by,started_at,deadline_at)
		VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10,$11,$12)`,
		x.ID, x.Kind, x.DeviceID, x.Service, x.DurationMs, x.Magnitude, x.State, x.Expected, x.Baseline, x.CreatedBy, x.StartedAt, x.DeadlineAt)
	return err
}

func SaveExperiment(ctx context.Context, q Q, x *Experiment) error {
	if x.Evidence == nil {
		x.Evidence = []string{}
	}
	_, err := q.Exec(ctx, `UPDATE experiments SET state=$2,deadline_at=$3,injected_at=$4,detected_at=$5,cleared_at=$6,recovered_at=$7,finished_at=$8,
		detection_ms=$9,recovery_ms=$10,availability_pct=$11,outcome=$12,evidence=$13,command_id=$14,deployment_id=$15 WHERE id=$1`,
		x.ID, x.State, x.DeadlineAt, x.InjectedAt, x.DetectedAt, x.ClearedAt, x.RecoveredAt, x.FinishedAt,
		x.DetectionMs, x.RecoveryMs, x.AvailabilityPct, x.Outcome, x.Evidence, x.CommandID, x.DeploymentID)
	return err
}

// Health log

func LogHealth(ctx context.Context, q Q, device, subject string, at time.Time, up *bool) error {
	_, err := q.Exec(ctx, `INSERT INTO health_log(device_id,subject,at,up) VALUES ($1,$2,$3,$4)
		ON CONFLICT (device_id,subject,at) DO UPDATE SET up=EXCLUDED.up`, device, subject, at, up)
	return err
}

// HealthLog returns the transitions since a time, plus the last one before it for each subject.
func HealthLog(ctx context.Context, q Q, devices []string, since time.Time) ([]HealthEntry, error) {
	return many[HealthEntry](ctx, q, `
		SELECT device_id,subject,at,up FROM health_log WHERE device_id = ANY($1) AND at >= $2
		UNION ALL
		(SELECT DISTINCT ON (device_id,subject) device_id,subject,at,up FROM health_log
		 WHERE device_id = ANY($1) AND at < $2 ORDER BY device_id,subject,at DESC)
		ORDER BY device_id,subject,at`, devices, since)
}

// CriticalServices maps each release to its critical services. A release that cannot be read is left out: it must not keep
// the server from starting, and every service of an unknown release counts as critical.
func CriticalServices(ctx context.Context, q Q) (map[string][]string, error) {
	rows, err := q.Query(ctx, `SELECT version, manifest FROM releases`)
	if err != nil {
		return nil, err
	}
	defer rows.Close()
	out := map[string][]string{}
	for rows.Next() {
		var v string
		var raw []byte
		if err := rows.Scan(&v, &raw); err != nil {
			return nil, err
		}
		var m struct {
			Services []struct {
				Name     string
				Critical bool
			}
		}
		if err := json.Unmarshal(raw, &m); err != nil {
			slog.Error("the stored manifest of a release is damaged", "version", v, "error", err)
			continue
		}
		out[v] = []string{}
		for _, s := range m.Services {
			if s.Critical {
				out[v] = append(out[v], s.Name)
			}
		}
	}
	return out, rows.Err()
}

// Audit

func AddAudit(ctx context.Context, q Q, a Audit) error {
	_, err := q.Exec(ctx, `INSERT INTO audit(actor,role,action,target,outcome,remote_ip,detail) VALUES ($1,$2,$3,$4,$5,$6,$7)`,
		Clean(a.Actor, 128), a.Role, a.Action, Clean(a.Target, 256), a.Outcome, a.RemoteIP, Clean(a.Detail, 1024))
	return err
}

func ListAudit(ctx context.Context, q Q, actor, action string, p Page) ([]Audit, error) {
	var w where
	w.opt("actor = ?", actor)
	w.opt("action = ?", action)
	tail := w.page("at", "bigint", p)
	return many[Audit](ctx, q, `SELECT * FROM audit`+tail, w.args...)
}
