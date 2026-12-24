// Package fleet speaks the device protocol: enrollment, sessions, commands, events and telemetry.
package fleet

import (
	"context"
	"log/slog"
	"sync"
	"sync/atomic"
	"time"

	"github.com/jackc/pgx/v5"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/bus"
	"ultrabotos/fleet-server/internal/metrics"
	"ultrabotos/fleet-server/internal/store"
)

type Config struct {
	Heartbeat     time.Duration
	Telemetry     time.Duration
	Resend        time.Duration
	StreamGrace   time.Duration // after the end of a stream
	Reconnect     time.Duration // longest pause of an agent between two attempts to connect
	DenialWindow  time.Duration // repeated refusals within it become one audit entry
	Keepalive     time.Duration
	ArtifactsDir  string
	EnrollPerIP   int
	SweepInterval time.Duration
}

func DefaultConfig() Config {
	return Config{Heartbeat: time.Second, Telemetry: 2 * time.Second, Resend: 5 * time.Second, StreamGrace: 3 * time.Second,
		Reconnect: 5 * time.Second, DenialWindow: time.Hour, Keepalive: 2 * time.Second, EnrollPerIP: 60, SweepInterval: 250 * time.Millisecond}
}

type Update struct {
	DeploymentID, State, Message string
	AtMs, BytesDone, BytesTotal  int64
	Replayed                     bool // from the inventory, which also says what the device runs now
}

// Deployments receives progress reported by devices.
type Deployments interface {
	// ApplyUpdate returns the version the device now runs when the update settles it, else "".
	ApplyUpdate(ctx context.Context, device string, u Update) (string, error)
	Wake()
}

type Measurement struct {
	CPUPercent   *float64 // nil when it was not measured
	MemUsedBytes int64
	Health       string
	Version      string
}

// Lab receives measurements while an experiment may be running.
type Lab interface {
	OnEvent(e *store.Event)
	OnTelemetry(ctx context.Context, device string, m Measurement)
	OnRTT(ctx context.Context, device string, rttMs float64)
	CorruptStream(ctx context.Context, device, deploymentID string) (experimentID string, corrupt bool)
}

type Hub struct {
	st   *store.Store
	bus  *bus.Bus
	met  *metrics.Metrics
	cfg  Config
	Dep  Deployments
	Lab  Lab
	mu   sync.Mutex
	devs map[string]*device
	crit atomic.Pointer[map[string][]string]

	started time.Time
	denials denials
}

type mark struct {
	at time.Time
	up *bool
}

// device is the live state of one device. mu serializes everything received from it.
type device struct {
	id       string
	sess     atomic.Pointer[session]
	lastSeen atomic.Int64 // unix nanoseconds
	endedAt  atomic.Int64

	mu        sync.Mutex
	online    bool
	revoked   bool // left out of the metrics of the fleet until it connects again
	bootID    string
	bootStart int64
	seq       uint64
	version   string
	rtt       *float64
	rttFresh  bool // received since the last telemetry row
	services  []store.Service
	health    string
	sample    *store.Sample
	marks     map[string]mark
}

func NewHub(ctx context.Context, st *store.Store, b *bus.Bus, m *metrics.Metrics, cfg Config) (*Hub, error) {
	h := &Hub{st: st, bus: b, met: m, cfg: cfg, devs: map[string]*device{}, started: time.Now()}
	if err := h.RefreshReleases(ctx); err != nil {
		return nil, err
	}
	ds, err := store.ListDevices(ctx, st)
	if err != nil {
		return nil, err
	}
	for _, d := range ds {
		dev := &device{id: d.ID, online: d.Status == "online", bootID: d.BootID, bootStart: d.BootStartedMs,
			seq: uint64(d.LastSeq), version: d.CurrentVersion, revoked: d.RevokedAt != nil, services: d.Services, health: d.Health, rtt: d.RttMs, marks: map[string]mark{}}
		// Every agent has to connect again and may be in its longest pause just now.
		dev.endedAt.Store(h.started.Add(cfg.Reconnect).UnixNano())
		if d.LastSeenAt != nil {
			dev.lastSeen.Store(d.LastSeenAt.UnixNano())
			if dev.online {
				// What happened while the server was away was not measured.
				if err := h.logHealth(ctx, dev, "", *d.LastSeenAt, nil); err != nil {
					return nil, err
				}
			}
		}
		h.devs[d.ID] = dev
		if d.RevokedAt == nil && d.LastSeenAt != nil {
			// setPresence reports changes only; a device that stays online across a restart has none.
			m.SetOnline(d.ID, dev.online)
		}
	}
	return h, nil
}

// RefreshReleases reloads which services each release declares critical.
func (h *Hub) RefreshReleases(ctx context.Context) error {
	c, err := store.CriticalServices(ctx, h.st)
	if err == nil {
		h.crit.Store(&c)
	}
	return err
}

// critical is nil for a release the server does not know; every service then counts as critical.
func (h *Hub) critical(version string) map[string]bool {
	list, ok := (*h.crit.Load())[version]
	if !ok {
		return nil
	}
	m := make(map[string]bool, len(list))
	for _, s := range list {
		m[s] = true
	}
	return m
}

func (h *Hub) device(id string) *device {
	h.mu.Lock()
	defer h.mu.Unlock()
	d := h.devs[id]
	if d == nil {
		d = &device{id: id, marks: map[string]mark{}, health: "unknown"}
		h.devs[id] = d
	}
	return d
}

func (h *Hub) all() []*device {
	h.mu.Lock()
	defer h.mu.Unlock()
	out := make([]*device, 0, len(h.devs))
	for _, d := range h.devs {
		out = append(out, d)
	}
	return out
}

// Kick asks the session of a device, if any, to send new commands now.
func (h *Hub) Kick(id string) {
	if s := h.device(id).sess.Load(); s != nil {
		select {
		case s.kick <- struct{}{}:
		default:
		}
	}
}

// Disconnect ends the session of a device whose certificate was revoked or replaced. The change must already be stored:
// attach reads it under the same lock, so a stream with the old certificate is either refused there or closed here.
func (h *Hub) Disconnect(id, reason string) {
	d := h.device(id)
	d.mu.Lock()
	defer d.mu.Unlock()
	if s := d.sess.Load(); s != nil {
		s.close(reason)
	}
}

// Revoked ends the session of a revoked device and takes the device out of the metrics: it is no longer missing.
func (h *Hub) Revoked(id string) {
	d := h.device(id)
	d.mu.Lock()
	defer d.mu.Unlock()
	d.revoked = true
	h.met.Remove(id)
	if s := d.sess.Load(); s != nil {
		s.close("certificate revoked")
	}
}

// Heard tells whether the device has sent anything since this server started. Until then its state is what an earlier
// server process saw.
func (h *Hub) Heard(id string) bool { return h.device(id).lastSeen.Load() >= h.started.UnixNano() }

// SetVersion records a change of version that the deployment engine found out by itself.
func (h *Hub) SetVersion(id, version string) {
	d := h.device(id)
	d.mu.Lock()
	defer d.mu.Unlock()
	d.version = version
}

func (h *Hub) PublishDevice(ctx context.Context, id string) {
	d, err := store.GetDevice(ctx, h.st, id)
	if err != nil {
		slog.Error("load device", "device", id, "error", err)
		return
	}
	if d != nil {
		h.bus.Publish("device", d)
	}
}

// Record stores an event made by the server and publishes it.
func (h *Hub) Record(ctx context.Context, e *store.Event) error {
	e.Source = "server"
	fresh, err := store.AddEvent(ctx, h.st, e)
	if err == nil && fresh {
		h.recorded(e)
	}
	return err
}

// Recorded announces an event that was stored as part of a transaction, once that is committed.
func (h *Hub) Recorded(e *store.Event) { h.recorded(e) }

func (h *Hub) recorded(e *store.Event) {
	h.met.Event(e.Kind)
	h.bus.Publish("event", e)
	if h.Lab != nil {
		h.Lab.OnEvent(e)
	}
}

func (d *device) mark(subject string, at time.Time, up *bool) {
	if last, ok := d.marks[subject]; !ok || !at.Before(last.at) {
		d.marks[subject] = mark{at, up}
	}
}

func (h *Hub) logHealth(ctx context.Context, d *device, subject string, at time.Time, up *bool) error {
	at = at.Truncate(time.Microsecond)
	if err := store.LogHealth(ctx, h.st, d.id, subject, at, up); err != nil {
		return err
	}
	d.mark(subject, at, up)
	return nil
}

// setPresence changes the state, the health log and the event together: if the server stops in between, all of it happens again later.
func (h *Hub) setPresence(ctx context.Context, d *device, online bool, health string, at time.Time, e *store.Event) error {
	at, e.Source, e.DeviceID = at.Truncate(time.Microsecond), "server", &d.id
	status := "offline"
	if online {
		status = "online"
	}
	err := h.st.Tx(ctx, func(tx pgx.Tx) error {
		if _, err := tx.Exec(ctx, `UPDATE devices SET status=$2, health=$3 WHERE id=$1`, d.id, status, health); err != nil {
			return err
		}
		if err := store.LogHealth(ctx, tx, d.id, "", at, &online); err != nil {
			return err
		}
		_, err := store.AddEvent(ctx, tx, e)
		return err
	})
	if err != nil {
		return err
	}
	d.online, d.health = online, health
	d.mark("", at, &online)
	if !d.revoked {
		h.met.SetOnline(d.id, online)
	}
	if !online {
		h.met.Forget(d.id)
	}
	h.recorded(e)
	h.Dep.Wake()
	return nil
}

func ptr[T any](v T) *T { return &v }

// observeServices turns reported service states into transitions, using the time at which each state was entered.
func (h *Hub) observeServices(ctx context.Context, d *device, ss []store.Service) error {
	for _, s := range ss {
		up := s.State == "healthy"
		last, ok := d.marks[s.Name]
		if ok && last.up != nil && *last.up == up || ok && s.Since.Before(last.at) {
			continue
		}
		if err := h.logHealth(ctx, d, s.Name, s.Since, &up); err != nil {
			return err
		}
	}
	return nil
}

// Run watches for silent devices and expires commands until ctx ends.
func (h *Hub) Run(ctx context.Context) {
	t := time.NewTicker(h.cfg.SweepInterval)
	defer t.Stop()
	for {
		select {
		case <-ctx.Done():
			h.flushDenials(time.Now().Add(h.cfg.DenialWindow))
			return
		case <-t.C:
			h.flushDenials(time.Now())
			for _, d := range h.all() {
				if err := h.checkOffline(ctx, d, time.Now()); err != nil && ctx.Err() == nil {
					slog.Error("offline check", "device", d.id, "error", err)
				}
			}
			if err := h.expireCommands(ctx); err != nil && ctx.Err() == nil {
				slog.Error("expire commands", "error", err)
			}
		}
	}
}

func (h *Hub) checkOffline(ctx context.Context, d *device, now time.Time) error {
	silent := func() (bool, string) {
		if d.sess.Load() != nil {
			// A quarter interval absorbs scheduling noise around the third heartbeat.
			return now.Sub(time.Unix(0, d.lastSeen.Load())) > 3*h.cfg.Heartbeat+h.cfg.Heartbeat/4, "three heartbeats missed"
		}
		return now.Sub(time.Unix(0, d.endedAt.Load())) > h.cfg.StreamGrace, "connection ended"
	}
	if quiet, _ := silent(); !quiet {
		return nil
	}
	d.mu.Lock()
	defer d.mu.Unlock()
	quiet, reason := silent()
	if !quiet || !d.online {
		return nil
	}
	seen := time.Unix(0, d.lastSeen.Load()).UTC()
	since := seen
	if since.Before(h.started) {
		since = h.started // before that the server was away, which says nothing about the device
	}
	err := h.setPresence(ctx, d, false, "unknown", since, &store.Event{Kind: "device.offline", Severity: "critical", Message: reason,
		Attrs: map[string]string{"last_seen_at": seen.Format(time.RFC3339Nano)}})
	if err == nil {
		h.PublishDevice(ctx, d.id)
	}
	return err
}

func (h *Hub) markOnline(ctx context.Context, d *device, now time.Time) error {
	if !d.online {
		return h.setPresence(ctx, d, true, Health(d.services), now, &store.Event{Kind: "device.online", Message: "device is connected"})
	}
	if m, ok := d.marks[""]; !ok || m.up == nil || !*m.up {
		return h.logHealth(ctx, d, "", now, ptr(true)) // first contact after a restart of the server
	}
	return nil
}

// expireCommands ends commands nobody took in time, and accepted ones whose result never came. A result that comes later
// still replaces this state, see commandUpdate.
func (h *Hub) expireCommands(ctx context.Context) error {
	done, err := store.Many[store.Command](ctx, h.st, `UPDATE commands SET finished_at=now(), state='expired',
		message = CASE WHEN state='accepted' THEN 'the device never reported a result' WHEN state='sent' THEN 'the device did not answer in time'
			ELSE 'the device was not connected in time' END
		WHERE state IN ('pending','sent') AND expires_at < now() OR state='accepted' AND expires_at < now() - interval '15 minutes' RETURNING *`)
	for i := range done {
		h.finished(&done[i])
	}
	return err
}

func (h *Hub) finished(c *store.Command) {
	if c.ExperimentID == nil { // the lab makes commands fail on purpose
		h.met.Command(c)
	}
	h.bus.Publish("command", c)
	h.Dep.Wake()
}

// Announce delivers a command whose transaction has committed.
func (h *Hub) Announce(c *store.Command) {
	h.bus.Publish("command", c)
	h.Kick(c.DeviceID)
}

func (h *Hub) Submit(ctx context.Context, c *store.Command) error {
	if err := store.AddCommand(ctx, h.st, c); err != nil {
		return err
	}
	h.Announce(c)
	return nil
}

func (h *Hub) commandUpdate(ctx context.Context, d *device, u *pb.CommandUpdate) error {
	states := map[pb.CommandState]string{pb.CommandState_COMMAND_ACCEPTED: "accepted", pb.CommandState_COMMAND_SUCCEEDED: "succeeded",
		pb.CommandState_COMMAND_FAILED: "failed", pb.CommandState_COMMAND_REJECTED: "rejected"}
	state := states[u.GetState()]
	if state == "" || !store.ValidID(u.GetCommandId()) {
		return nil
	}
	var changed *store.Command
	first, late := false, false
	err := h.st.Tx(ctx, func(tx pgx.Tx) error {
		// The device id in the condition keeps one device from answering for another.
		c, err := store.One[store.Command](ctx, tx, `SELECT * FROM commands WHERE id=$1 AND device_id=$2 FOR UPDATE`, u.GetCommandId(), d.id)
		if err != nil || c == nil {
			return err
		}
		// A result that arrives after expiry is still what really happened.
		if c.State == state && c.Finished() && len(c.LogLines) == 0 && len(u.GetLogLines()) > 0 {
			c.LogLines, changed = lines(u.GetLogLines()), c
			_, err = tx.Exec(ctx, `UPDATE commands SET log_lines=$2 WHERE id=$1`, c.ID, c.LogLines)
			return err
		}
		if c.Finished() && (c.State != "expired" || state == "accepted") || c.State == "accepted" && state == "accepted" {
			return nil
		}
		now := time.Now().UTC().Truncate(time.Microsecond)
		late = c.Finished()
		c.State, c.Message = state, store.Clean(u.GetMessage(), 2048)
		if c.AcceptedAt == nil && state != "rejected" {
			c.AcceptedAt = &now
		}
		if state != "accepted" {
			c.FinishedAt, c.LogLines = &now, lines(u.GetLogLines())
		}
		changed, first = c, c.Finished()
		_, err = tx.Exec(ctx, `UPDATE commands SET state=$2,message=$3,accepted_at=$4,finished_at=$5,log_lines=$6 WHERE id=$1`,
			c.ID, c.State, c.Message, c.AcceptedAt, c.FinishedAt, c.LogLines)
		return err
	})
	if err == nil && changed != nil {
		if first && !late {
			h.finished(changed)
		} else {
			h.bus.Publish("command", changed) // a late result was counted when the command expired
		}
		if late {
			h.Dep.Wake()
		}
	}
	return err
}
