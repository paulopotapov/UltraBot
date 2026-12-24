package api

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"time"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/lab"
	"ultrabotos/fleet-server/internal/report"
	"ultrabotos/fleet-server/internal/store"
)

func (a *API) overview(w http.ResponseWriter, r *request) error {
	ctx := r.Context()
	ds, err := store.ListDevices(ctx, a.Store)
	if err != nil {
		return err
	}
	// Revoked devices have left the fleet; they stay in the registry for its history.
	counts := map[string]int{"total": 0, "revoked": 0, "online": 0, "offline": 0, "never": 0, "healthy": 0, "degraded": 0, "failed": 0, "unknown": 0}
	for _, d := range ds {
		if d.RevokedAt != nil {
			counts["revoked"]++
			continue
		}
		counts["total"]++
		counts[d.Status]++
		counts[d.Health]++
	}
	type version struct {
		Version string `json:"version"`
		Count   int    `json:"count"`
	}
	vs, err := store.Many[version](ctx, a.Store, `SELECT current_version AS version, count(*)::int AS count FROM devices WHERE current_version <> '' AND revoked_at IS NULL GROUP BY 1 ORDER BY 2 DESC, 1`)
	if err != nil {
		return err
	}
	active, err := store.ListDeployments(ctx, a.Store, "active", store.Page{Limit: 50})
	if err != nil {
		return err
	}
	running, err := store.RunningExperiments(ctx, a.Store)
	if err != nil {
		return err
	}
	incidents, err := store.Many[store.Event](ctx, a.Store, `SELECT * FROM events WHERE severity <> 'info' ORDER BY at DESC LIMIT 10`)
	if err != nil {
		return err
	}
	series, err := a.availability(ctx, ds, time.Now().Add(-24*time.Hour), 1)
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, map[string]any{"devices": counts, "versions": vs, "active_deployments": active, "running_experiments": running,
		"recent_incidents": incidents, "alerts_firing": len(a.Alerts.Firing()), "availability_24h_pct": series[0].Pct, "availability_24h_measured_pct": series[0].MeasuredPct})
}

type availabilityPoint struct {
	At  time.Time `json:"at"`
	Pct *float64  `json:"pct"`
	// The share of the bucket in which the state was known. Pct says nothing about the rest.
	MeasuredPct *float64 `json:"measured_pct"`
}

// availability splits the time since from into equal buckets and measures the whole fleet in each.
func (a *API) availability(ctx context.Context, ds []store.Device, from time.Time, buckets int) ([]availabilityPoint, error) {
	critical, err := store.CriticalServices(ctx, a.Store)
	if err != nil {
		return nil, err
	}
	ids := make([]string, 0, len(ds))
	for _, d := range ds {
		if d.RevokedAt == nil && d.CurrentVersion != "" {
			ids = append(ids, d.ID)
		}
	}
	log, err := store.HealthLog(ctx, a.Store, ids, from)
	if err != nil {
		return nil, err
	}
	byDevice := map[string][]store.HealthEntry{}
	for _, e := range log {
		byDevice[e.DeviceID] = append(byDevice[e.DeviceID], e)
	}
	now := time.Now()
	step := now.Sub(from) / time.Duration(buckets)
	out := make([]availabilityPoint, buckets)
	for i := range out {
		lo, hi := from.Add(time.Duration(i)*step), from.Add(time.Duration(i+1)*step)
		var sum store.Availability
		for _, d := range ds {
			if entries := byDevice[d.ID]; len(entries) > 0 {
				sum.Add(store.Measure(entries, critical[d.CurrentVersion], lo, hi))
			}
		}
		out[i] = availabilityPoint{hi.UTC(), sum.Percent(), sum.Measured()}
	}
	return out, nil
}

type quantiles struct {
	Count int      `json:"count"` // runs behind the figures
	P50Ms *float64 `json:"p50_ms"`
	P95Ms *float64 `json:"p95_ms"`
	MaxMs *float64 `json:"max_ms"`
}

func (a *API) fleetMetrics(w http.ResponseWriter, r *request) error {
	ctx := r.Context()
	span, label, err := queryRange(r, time.Hour)
	if err != nil {
		return err
	}
	from := time.Now().Add(-span)
	ds, err := store.ListDevices(ctx, a.Store)
	if err != nil {
		return err
	}
	const buckets = 60
	series, err := a.availability(ctx, ds, from, buckets)
	if err != nil {
		return err
	}
	whole, err := a.availability(ctx, ds, from, 1)
	if err != nil {
		return err
	}
	type rttPoint struct {
		At    time.Time `json:"at"`
		P50Ms float64   `json:"p50_ms"`
		P95Ms float64   `json:"p95_ms"`
	}
	rtt, err := store.Many[rttPoint](ctx, a.Store, `SELECT max(at) AS at, percentile_cont(0.5) WITHIN GROUP (ORDER BY rtt_ms) AS p50_ms,
		percentile_cont(0.95) WITHIN GROUP (ORDER BY rtt_ms) AS p95_ms FROM telemetry WHERE at >= $1 AND rtt_ms IS NOT NULL
		GROUP BY date_bin($2::interval, at, 'epoch') ORDER BY 1`, from, span/buckets)
	if err != nil {
		return err
	}
	type latency struct {
		Kind  string   `json:"kind,omitempty"`
		Count int      `json:"count"`
		P50Ms *float64 `json:"p50_ms"`
		P95Ms *float64 `json:"p95_ms"`
	}
	const latencySQL = `count(*)::int AS count, percentile_cont(0.5) WITHIN GROUP (ORDER BY ms) AS p50_ms, percentile_cont(0.95) WITHIN GROUP (ORDER BY ms) AS p95_ms
		FROM (SELECT kind, 1000*extract(epoch FROM finished_at-created_at)::float8 AS ms FROM commands WHERE state='succeeded' AND finished_at >= $1) c`
	total, err := store.One[latency](ctx, a.Store, `SELECT `+latencySQL, from)
	if err != nil {
		return err
	}
	byKind, err := store.Many[latency](ctx, a.Store, `SELECT kind, `+latencySQL+` GROUP BY kind ORDER BY kind`, from)
	if err != nil {
		return err
	}
	type duration struct {
		ID         string    `json:"id"`
		Version    string    `json:"version"`
		State      string    `json:"state"`
		DurationMs int64     `json:"duration_ms"`
		FinishedAt time.Time `json:"finished_at"`
	}
	deployments, err := store.Many[duration](ctx, a.Store, `SELECT id::text AS id, version, state, (1000*extract(epoch FROM finished_at-started_at))::bigint AS duration_ms, finished_at
		FROM deployments WHERE finished_at >= $1 AND started_at IS NOT NULL AND experiment_id IS NULL ORDER BY finished_at DESC LIMIT 200`, from)
	if err != nil {
		return err
	}
	type recovery struct {
		ExperimentID string    `json:"experiment_id"`
		Kind         string    `json:"kind"`
		DeviceID     *string   `json:"device_id"`
		At           time.Time `json:"at"`
		DetectionMs  *int64    `json:"detection_ms"`
		RecoveryMs   *int64    `json:"recovery_ms"`
		State        string    `json:"state"`
	}
	recoveries, err := store.Many[recovery](ctx, a.Store, `SELECT id::text AS experiment_id, kind, device_id, finished_at AS at, detection_ms, recovery_ms, state
		FROM experiments WHERE finished_at >= $1 ORDER BY finished_at DESC LIMIT 500`, from)
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, map[string]any{"range": label, "availability_pct": whole[0].Pct, "availability_measured_pct": whole[0].MeasuredPct,
		"availability": series, "rtt": rtt,
		"command_latency":      map[string]any{"count": total.Count, "p50_ms": total.P50Ms, "p95_ms": total.P95Ms, "by_kind": byKind},
		"deployment_durations": deployments, "recovery_timeline": recoveries})
}

type rate struct {
	Total       int      `json:"total"`
	Succeeded   int      `json:"succeeded"`
	SuccessRate *float64 `json:"success_rate"`
}

func (a *API) rate(ctx context.Context, sql string) (rate, error) {
	var o rate
	err := a.Store.QueryRow(ctx, sql).Scan(&o.Total, &o.Succeeded)
	if o.Total > 0 {
		v := float64(o.Succeeded) / float64(o.Total)
		o.SuccessRate = &v
	}
	return o, err
}

func (a *API) experimentSummary(w http.ResponseWriter, r *request) error {
	ctx := r.Context()
	type row struct {
		Kind                           string
		Runs, Passed, Failed, Aborted  int
		Detections, Recoveries         int
		DetectP50, DetectP95, DetectMx *float64
		RecP50, RecP95, RecMx, Mttr    *float64
		MttrRuns, Unrecovered          int
	}
	// An aborted run was ended by a person, so its times say nothing about the platform. The row without a kind is the total.
	rows, err := store.Many[row](ctx, a.Store, `WITH x AS (SELECT kind, state, NULL::bigint AS detection, NULL::bigint AS recovery, NULL::float8 AS repair, false AS unrecovered
			FROM experiments WHERE state='aborted'
		UNION ALL SELECT kind, state, detection_ms, recovery_ms,
			CASE WHEN kind = ANY($1) THEN recovery_ms ELSE 1000*extract(epoch FROM recovered_at-injected_at) END::float8, injected_at IS NOT NULL AND recovered_at IS NULL
			FROM experiments WHERE state IN ('passed','failed'))
		SELECT COALESCE(kind,'') AS kind, count(*)::int AS runs, count(*) FILTER (WHERE state='passed')::int AS passed,
		count(*) FILTER (WHERE state='failed')::int AS failed, count(*) FILTER (WHERE state='aborted')::int AS aborted,
		count(detection)::int AS detections, count(recovery)::int AS recoveries,
		percentile_cont(0.5) WITHIN GROUP (ORDER BY detection) AS detect_p50, percentile_cont(0.95) WITHIN GROUP (ORDER BY detection) AS detect_p95,
		max(detection)::float8 AS detect_mx, percentile_cont(0.5) WITHIN GROUP (ORDER BY recovery) AS rec_p50,
		percentile_cont(0.95) WITHIN GROUP (ORDER BY recovery) AS rec_p95, max(recovery)::float8 AS rec_mx,
		avg(repair) AS mttr, count(repair)::int AS mttr_runs, count(*) FILTER (WHERE unrecovered)::int AS unrecovered
		FROM x GROUP BY GROUPING SETS ((kind), ())`, lab.Lasting)
	if err != nil {
		return err
	}
	type kind struct {
		Kind      string    `json:"kind"`
		Runs      int       `json:"runs"`
		Passed    int       `json:"passed"`
		Failed    int       `json:"failed"`
		Aborted   int       `json:"aborted"`
		Detection quantiles `json:"detection"`
		Recovery  quantiles `json:"recovery"`
		MttrMs    *float64  `json:"mttr_ms"`
		MttrRuns  int       `json:"mttr_runs"`
		// Injected runs that never recovered. No average can contain them.
		Unrecovered int `json:"unrecovered"`
	}
	found := map[string]row{}
	for _, x := range rows {
		found[x.Kind] = x
	}
	kinds := []kind{}
	for _, k := range lab.Kinds() {
		x := found[k]
		kinds = append(kinds, kind{k, x.Runs, x.Passed, x.Failed, x.Aborted, quantiles{x.Detections, x.DetectP50, x.DetectP95, x.DetectMx},
			quantiles{x.Recoveries, x.RecP50, x.RecP95, x.RecMx}, x.Mttr, x.MttrRuns, x.Unrecovered})
	}
	total := found[""]
	// Lab deployments and lab commands fail on purpose and would distort these rates.
	deployments, err := a.rate(ctx, `SELECT count(*), count(*) FILTER (WHERE state='succeeded') FROM deployments
		WHERE experiment_id IS NULL AND state IN ('succeeded','failed','rolled_back')`)
	if err != nil {
		return err
	}
	rollbacks, err := a.rate(ctx, `SELECT count(*), count(*) FILTER (WHERE attrs->>'state'='rolled_back') FROM events e WHERE kind='deployment.target' AND source='server'
		AND (attrs->>'state'='rolled_back' OR attrs->>'state'='failed' AND 'rolling_back' = (SELECT b.attrs->>'state' FROM events b WHERE b.kind='deployment.target'
			AND b.source='server' AND b.device_id=e.device_id AND b.attrs->>'deployment_id'=e.attrs->>'deployment_id' AND b.seq < e.seq ORDER BY b.seq DESC LIMIT 1))`)
	if err != nil {
		return err
	}
	commands, err := a.rate(ctx, `SELECT count(*), count(*) FILTER (WHERE state='succeeded') FROM commands
		WHERE experiment_id IS NULL AND state IN ('succeeded','failed','rejected','expired')`)
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, map[string]any{"kinds": kinds, "mttr_ms": total.Mttr, "mttr_runs": total.MttrRuns, "unrecovered": total.Unrecovered,
		"deployments": deployments, "rollbacks": rollbacks, "commands": commands})
}

// More rows than this are left out, and the answer says so.
const reportRows = 50000

func (a *API) reports(w http.ResponseWriter, r *request) error {
	name, format := r.PathValue("name"), r.URL.Query().Get("format")
	if format == "" {
		format = "json"
	}
	if format != "csv" && format != "json" {
		return apierr.Field("format must be csv or json")
	}
	build := map[string]func(context.Context) (*report.Table, error){"audit": a.auditReport, "deployments": a.deploymentReport,
		"experiments": a.experimentReport, "security": a.securityReport}[name]
	if build == nil {
		return apierr.NotFound("report")
	}
	t, err := build(r.Context())
	if err != nil {
		return err
	}
	if len(t.Rows) > reportRows {
		t.Rows, t.Truncated = t.Rows[:reportRows], true
	}
	r.detail = fmt.Sprintf("%s, %d rows", format, len(t.Rows))
	if t.Truncated {
		r.detail += ", truncated"
		w.Header().Set("X-Report-Truncated", "true")
	}
	w.Header().Set("Content-Disposition", fmt.Sprintf(`attachment; filename="ultrabotos-%s-%s.%s"`, name, time.Now().UTC().Format("20060102T150405Z"), format))
	if format == "csv" {
		w.Header().Set("Content-Type", "text/csv; charset=utf-8")
		return t.CSV(w)
	}
	w.Header().Set("Content-Type", "application/json")
	return t.JSON(w)
}

func (a *API) auditReport(ctx context.Context) (*report.Table, error) {
	as, err := store.ListAudit(ctx, a.Store, "", "", store.Page{Limit: reportRows + 1})
	t := &report.Table{Name: "audit", Columns: []string{"id", "at", "actor", "role", "action", "target", "outcome", "remote_ip", "detail"}}
	for _, x := range as {
		t.Rows = append(t.Rows, []any{x.ID, x.At, x.Actor, x.Role, x.Action, x.Target, x.Outcome, x.RemoteIP, x.Detail})
	}
	return t, err
}

func (a *API) deploymentReport(ctx context.Context) (*report.Table, error) {
	const most = 5000
	ds, err := store.ListDeployments(ctx, a.Store, "", store.Page{Limit: most + 1})
	t := &report.Table{Name: "deployments", Columns: []string{"deployment_id", "version", "strategy", "state", "state_reason", "created_by", "created_at", "started_at", "finished_at",
		"experiment_id", "device_id", "wave", "target_state", "from_version", "attempts", "message", "target_started_at", "target_finished_at"}}
	if len(ds) > most {
		ds, t.Truncated = ds[:most], true
	}
	for _, d := range ds {
		x := ""
		if d.ExperimentID != nil {
			x = *d.ExperimentID
		}
		for _, g := range d.Targets {
			t.Rows = append(t.Rows, []any{d.ID, d.Version, d.Strategy, d.State, d.StateReason, d.CreatedBy, d.CreatedAt, d.StartedAt, d.FinishedAt, x,
				g.DeviceID, g.Wave, g.State, g.FromVersion, g.Attempts, g.Message, g.StartedAt, g.FinishedAt})
		}
	}
	return t, err
}

func (a *API) experimentReport(ctx context.Context) (*report.Table, error) {
	xs, err := store.ListExperiments(ctx, a.Store, "", "", store.Page{Limit: reportRows + 1})
	t := &report.Table{Name: "experiments", Columns: []string{"id", "kind", "device_id", "service", "duration_ms", "magnitude", "state", "expected", "outcome", "started_at",
		"injected_at", "detected_at", "cleared_at", "recovered_at", "detection_ms", "recovery_ms", "availability_pct", "created_by", "evidence"}}
	for _, x := range xs {
		ev, _ := json.Marshal(x.Evidence)
		t.Rows = append(t.Rows, []any{x.ID, x.Kind, x.Device(), x.Service, x.DurationMs, x.Magnitude, x.State, x.Expected, x.Outcome, x.StartedAt,
			x.InjectedAt, x.DetectedAt, x.ClearedAt, x.RecoveredAt, x.DetectionMs, x.RecoveryMs, x.AvailabilityPct, x.CreatedBy, string(ev)})
	}
	return t, err
}

func (a *API) securityReport(ctx context.Context) (*report.Table, error) {
	t := &report.Table{Name: "security", Columns: []string{"category", "at", "subject", "action", "outcome", "remote_ip", "detail"}}
	rels, err := store.ListReleases(ctx, a.Store)
	if err != nil {
		return nil, err
	}
	for _, r := range rels {
		state := "valid"
		if !r.SignatureValid {
			state = "invalid"
		}
		detail := "key " + r.KeyID + ", " + r.Status
		if r.QuarantineReason != "" {
			detail += ": " + r.QuarantineReason
		}
		t.Rows = append(t.Rows, []any{"release_signature", r.VerifiedAt, "release/" + r.Version, "verify", state, "", detail})
	}
	ds, err := store.ListDevices(ctx, a.Store)
	if err != nil {
		return nil, err
	}
	for _, d := range ds {
		state, at := "active", d.EnrolledAt
		if d.RevokedAt != nil {
			state, at = "revoked", d.RevokedAt
		} else if d.CertNotAfter != nil && d.CertNotAfter.Before(time.Now()) {
			state = "expired"
		}
		detail := "serial " + d.CertSerial
		if d.CertNotAfter != nil {
			detail += ", valid until " + d.CertNotAfter.UTC().Format(time.RFC3339)
		}
		t.Rows = append(t.Rows, []any{"device_certificate", at, "device/" + d.ID, "certificate", state, "", detail})
	}
	as, err := store.Many[store.Audit](ctx, a.Store, `SELECT * FROM audit WHERE outcome <> 'success' OR action LIKE 'auth.%' OR action LIKE 'user%' OR action LIKE 'enrollment_token.%'
		OR action IN ('device.enroll','device.revoke','release.quarantine','release.release','release.upload') ORDER BY at DESC, id DESC LIMIT $1`, reportRows+1)
	if err != nil {
		return nil, err
	}
	for _, x := range as {
		category := "privileged_action"
		if x.Outcome != "success" {
			category = "refused"
		} else if x.Action == "auth.login" || x.Action == "auth.token" || x.Action == "auth.logout" {
			category = "session"
		}
		t.Rows = append(t.Rows, []any{category, x.At, x.Actor, x.Action, x.Outcome, x.RemoteIP, x.Target + " " + x.Detail})
	}
	return t, nil
}
