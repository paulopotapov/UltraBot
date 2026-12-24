// Package alerts evaluates the server-side alert rules.
package alerts

import (
	"context"
	"encoding/json"
	"fmt"
	"log/slog"
	"sort"
	"sync"
	"time"

	"ultrabotos/fleet-server/internal/bus"
	"ultrabotos/fleet-server/internal/metrics"
	"ultrabotos/fleet-server/internal/store"
)

type Alert struct {
	ID           string    `json:"id"`
	Rule         string    `json:"rule"`
	Severity     string    `json:"severity"`
	DeviceID     string    `json:"device_id"`
	Service      string    `json:"service"`
	DeploymentID string    `json:"deployment_id"`
	Message      string    `json:"message"`
	Since        time.Time `json:"since"`
}

type change struct {
	Alert
	Firing bool `json:"firing"`
}

type Config struct {
	Tick         time.Duration
	MemoryShare  float64
	RTTMs        float64
	CrashCount   int
	CrashSeconds int
	// A certificate that ends within CertWarning raises an alert, one that ends within CertCritical a critical one.
	CertWarning, CertCritical time.Duration
	Certificates              []Certificate // of the server itself
}

type Certificate struct {
	Name     string
	NotAfter time.Time
}

func DefaultConfig() Config {
	return Config{Tick: 2 * time.Second, MemoryShare: 0.9, RTTMs: 250, CrashCount: 3, CrashSeconds: 60, CertWarning: 30 * 24 * time.Hour, CertCritical: 7 * 24 * time.Hour}
}

var rules = []string{"device_offline", "service_failed", "crash_loop", "deployment_paused", "high_memory", "high_rtt", "quarantined_release", "certificate_expiry"}

type Engine struct {
	st     *store.Store
	bus    *bus.Bus
	met    *metrics.Metrics
	cfg    Config
	mu     sync.Mutex
	firing map[string]Alert
}

func New(st *store.Store, b *bus.Bus, m *metrics.Metrics, cfg Config) *Engine {
	return &Engine{st: st, bus: b, met: m, cfg: cfg, firing: map[string]Alert{}}
}

func (e *Engine) Firing() []Alert {
	e.mu.Lock()
	defer e.mu.Unlock()
	out := make([]Alert, 0, len(e.firing))
	for _, a := range e.firing {
		out = append(out, a)
	}
	sort.Slice(out, func(i, j int) bool {
		if !out[i].Since.Equal(out[j].Since) {
			return out[i].Since.After(out[j].Since)
		}
		return out[i].ID < out[j].ID
	})
	return out
}

func (e *Engine) Run(ctx context.Context) {
	t := time.NewTicker(e.cfg.Tick)
	defer t.Stop()
	for {
		if err := e.Evaluate(ctx); err != nil && ctx.Err() == nil {
			slog.Error("evaluate alerts", "error", err)
		}
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
	}
}

func (e *Engine) Evaluate(ctx context.Context) error {
	now := time.Now().UTC()
	next := map[string]Alert{}
	add := func(a Alert, subject string) {
		a.ID = a.Rule + ":" + subject
		if a.Since.IsZero() {
			a.Since = now
		}
		next[a.ID] = a
	}
	certificate := func(name, device, subject string, end time.Time) {
		if end.Sub(now) >= e.cfg.CertWarning {
			return
		}
		a := Alert{Rule: "certificate_expiry", Severity: "warning", DeviceID: device, Message: fmt.Sprintf("the certificate of %s ends on %s", name, end.UTC().Format(time.DateOnly))}
		if end.Sub(now) < e.cfg.CertCritical {
			a.Severity = "critical"
		}
		if !end.After(now) {
			a.Message = fmt.Sprintf("the certificate of %s ended on %s", name, end.UTC().Format(time.DateOnly))
		}
		add(a, subject)
	}
	for _, c := range e.cfg.Certificates {
		certificate(c.Name, "", "/"+c.Name, c.NotAfter) // no device has such an id
	}
	devices, err := store.ListDevices(ctx, e.st)
	if err != nil {
		return err
	}
	for _, d := range devices {
		if d.RevokedAt != nil {
			continue
		}
		if d.CertNotAfter != nil {
			certificate(d.ID, d.ID, d.ID, *d.CertNotAfter)
		}
		if d.Status == "offline" {
			a := Alert{Rule: "device_offline", Severity: "critical", DeviceID: d.ID, Message: d.ID + " is offline"}
			if d.LastSeenAt != nil {
				a.Since = *d.LastSeenAt
			}
			add(a, d.ID)
		}
		if d.Status != "online" {
			continue // the values below are old
		}
		for _, s := range d.Services {
			if s.State == "failed" {
				severity := "warning"
				if s.Critical {
					severity = "critical"
				}
				add(Alert{Rule: "service_failed", Severity: severity, DeviceID: d.ID, Service: s.Name, Since: s.Since,
					Message: fmt.Sprintf("%s on %s used up its restarts", s.Name, d.ID)}, d.ID+":"+s.Name)
			}
		}
		var t store.Sample
		if err := json.Unmarshal(d.Telemetry, &t); err == nil && t.MemLimitBytes > 0 {
			if share := float64(t.MemUsedBytes) / float64(t.MemLimitBytes); share > e.cfg.MemoryShare {
				add(Alert{Rule: "high_memory", Severity: "warning", DeviceID: d.ID, Message: fmt.Sprintf("%s uses %.0f%% of its memory", d.ID, share*100)}, d.ID)
			}
		}
		if d.RttMs != nil && *d.RttMs > e.cfg.RTTMs {
			add(Alert{Rule: "high_rtt", Severity: "warning", DeviceID: d.ID, Message: fmt.Sprintf("round trip to %s is %.0f ms", d.ID, *d.RttMs)}, d.ID)
		}
	}
	type loop struct {
		DeviceID, Service string
		Count             int
		Since             time.Time
	}
	// What counts as now is judged by the time of arrival, because the clock of a device may be wrong. Its own times still
	// have to be close together: a device that was away reports the exits of hours at once.
	loops, err := store.Many[loop](ctx, e.st, `SELECT device_id, service, count(*)::int AS count, min(received_at) AS since FROM (
			SELECT device_id, service, received_at, at - lag(at, $2 - 1) OVER (PARTITION BY device_id, service ORDER BY at, seq) AS span
			FROM events WHERE kind='service.exited' AND received_at > now() - make_interval(secs => $1)) x
		GROUP BY 1,2 HAVING bool_or(span <= make_interval(secs => $1))`, e.cfg.CrashSeconds, e.cfg.CrashCount)
	if err != nil {
		return err
	}
	for _, l := range loops {
		add(Alert{Rule: "crash_loop", Severity: "warning", DeviceID: l.DeviceID, Service: l.Service, Since: l.Since,
			Message: fmt.Sprintf("%s on %s exited %d times within %d s", l.Service, l.DeviceID, l.Count, e.cfg.CrashSeconds)}, l.DeviceID+":"+l.Service)
	}
	type withdrawn struct{ ID, Version, QuarantineReason string }
	ws, err := store.Many[withdrawn](ctx, e.st, `SELECT d.id, r.version, r.quarantine_reason FROM devices d JOIN releases r ON r.version=d.current_version
		WHERE r.status='quarantined' AND d.status='online' AND d.revoked_at IS NULL
		AND NOT EXISTS (SELECT 1 FROM experiments x WHERE x.device_id=d.id AND x.state='running')`)
	if err != nil {
		return err
	}
	for _, w := range ws {
		add(Alert{Rule: "quarantined_release", Severity: "critical", DeviceID: w.ID,
			Message: fmt.Sprintf("%s runs the quarantined release %s: %s", w.ID, w.Version, w.QuarantineReason)}, w.ID)
	}
	type paused struct{ ID, Version, StateReason string }
	ps, err := store.Many[paused](ctx, e.st, `SELECT id::text AS id, version, state_reason FROM deployments WHERE state='paused'`)
	if err != nil {
		return err
	}
	for _, p := range ps {
		add(Alert{Rule: "deployment_paused", Severity: "warning", DeploymentID: p.ID, Message: "deployment of " + p.Version + " is paused: " + p.StateReason}, p.ID)
	}
	e.swap(next)
	return nil
}

func (e *Engine) swap(next map[string]Alert) {
	e.mu.Lock()
	defer e.mu.Unlock()
	count := map[string]int{}
	for _, r := range rules {
		count[r] = 0
	}
	for id, a := range next {
		count[a.Rule]++
		if old, ok := e.firing[id]; ok {
			a.Since = old.Since
			next[id] = a
		} else {
			e.bus.Publish("alert", change{a, true})
		}
	}
	for id, a := range e.firing {
		if _, ok := next[id]; !ok {
			e.bus.Publish("alert", change{a, false})
		}
	}
	e.firing = next
	e.met.Alerts(count)
}
