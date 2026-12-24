// Package metrics exposes Prometheus metrics with the prefix ubos_.
package metrics

import (
	"net/http"
	"strconv"
	"time"

	"github.com/prometheus/client_golang/prometheus"
	"github.com/prometheus/client_golang/prometheus/collectors"
	"github.com/prometheus/client_golang/prometheus/promhttp"

	"ultrabotos/fleet-server/internal/store"
)

type Metrics struct {
	reg            *prometheus.Registry
	online         *prometheus.GaugeVec
	cpu, mem, memL *prometheus.GaugeVec
	rttNow         *prometheus.GaugeVec
	rtt            prometheus.Histogram
	commands       *prometheus.CounterVec
	commandLatency *prometheus.HistogramVec
	events         *prometheus.CounterVec
	ignored        *prometheus.CounterVec
	sessions       prometheus.Counter
	replaced       prometheus.Counter
	artifactBytes  prometheus.Counter
	deployments    *prometheus.CounterVec
	deployTime     prometheus.Histogram
	experiments    *prometheus.CounterVec
	alerts         *prometheus.GaugeVec
	httpTotal      *prometheus.CounterVec
	httpTime       *prometheus.HistogramVec
	loginFailures  prometheus.Counter
}

func New() *Metrics {
	m := &Metrics{reg: prometheus.NewRegistry()}
	gauge := func(name, help string, labels ...string) *prometheus.GaugeVec {
		g := prometheus.NewGaugeVec(prometheus.GaugeOpts{Name: "ubos_" + name, Help: help}, labels)
		m.reg.MustRegister(g)
		return g
	}
	counters := func(name, help string, labels ...string) *prometheus.CounterVec {
		c := prometheus.NewCounterVec(prometheus.CounterOpts{Name: "ubos_" + name, Help: help}, labels)
		m.reg.MustRegister(c)
		return c
	}
	counter := func(name, help string) prometheus.Counter {
		c := prometheus.NewCounter(prometheus.CounterOpts{Name: "ubos_" + name, Help: help})
		m.reg.MustRegister(c)
		return c
	}
	hist := func(name, help string, buckets []float64, labels ...string) *prometheus.HistogramVec {
		h := prometheus.NewHistogramVec(prometheus.HistogramOpts{Name: "ubos_" + name, Help: help, Buckets: buckets}, labels)
		m.reg.MustRegister(h)
		return h
	}
	m.online = gauge("device_online", "1 while the device is connected.", "device")
	m.cpu = gauge("device_cpu_percent", "CPU use of the device, 100 is one core.", "device")
	m.mem = gauge("device_memory_used_bytes", "Memory used by the device.", "device")
	m.memL = gauge("device_memory_limit_bytes", "Memory limit of the device.", "device")
	m.rttNow = gauge("device_rtt_milliseconds", "Last heartbeat round trip.", "device")
	lat := []float64{.0005, .001, .0025, .005, .01, .025, .05, .1, .25, .5, 1, 2.5, 5}
	r := hist("heartbeat_rtt_seconds", "Heartbeat round trips measured by the agents.", lat)
	m.rtt = r.WithLabelValues().(prometheus.Histogram)
	m.commands = counters("commands_total", "Finished commands, without those of experiments.", "kind", "state")
	m.commandLatency = hist("command_duration_seconds", "Time from creation to result.", []float64{.01, .05, .1, .25, .5, 1, 2.5, 5, 10, 30, 60, 300}, "kind")
	m.events = counters("events_total", "Stored events.", "kind")
	m.ignored = counters("messages_ignored_total", "Device messages ignored.", "reason")
	m.sessions = counter("sessions_total", "Accepted device streams.")
	m.replaced = counter("sessions_replaced_total", "Device streams replaced by a newer one.")
	m.artifactBytes = counter("artifact_bytes_total", "Artifact bytes sent to devices.")
	m.deployments = counters("deployments_total", "Finished deployments, without those of experiments.", "state")
	d := hist("deployment_duration_seconds", "Duration of finished deployments.", []float64{1, 5, 10, 20, 30, 60, 120, 300, 600, 1800, 3600})
	m.deployTime = d.WithLabelValues().(prometheus.Histogram)
	m.experiments = counters("experiments_total", "Finished reliability experiments.", "kind", "state")
	m.alerts = gauge("alerts_firing", "Firing server-side alerts.", "rule")
	m.httpTotal = counters("http_requests_total", "API requests.", "route", "code")
	m.httpTime = hist("http_request_duration_seconds", "API request duration.", lat, "route")
	m.loginFailures = counter("login_failures_total", "Refused logins.")
	m.reg.MustRegister(collectors.NewGoCollector(), collectors.NewProcessCollector(collectors.ProcessCollectorOpts{}))
	return m
}

func (m *Metrics) Handler() http.Handler {
	return promhttp.HandlerFor(m.reg, promhttp.HandlerOpts{MaxRequestsInFlight: 4})
}

func (m *Metrics) SetOnline(device string, on bool) {
	v := 0.0
	if on {
		v = 1
	}
	m.online.WithLabelValues(device).Set(v)
}

func (m *Metrics) RTT(device string, ms float64) {
	m.rtt.Observe(ms / 1000)
	m.rttNow.WithLabelValues(device).Set(ms)
}

// Forget drops the measurements of a device that sends none; the last values would otherwise look current for ever.
func (m *Metrics) Forget(device string) {
	for _, g := range []*prometheus.GaugeVec{m.cpu, m.mem, m.memL, m.rttNow} {
		g.DeleteLabelValues(device)
	}
}

// Remove drops everything about a device that left the fleet.
func (m *Metrics) Remove(device string) {
	m.online.DeleteLabelValues(device)
	m.Forget(device)
}

// Telemetry takes a nil cpu when it was not measured.
func (m *Metrics) Telemetry(device string, cpu *float64, used, limit int64) {
	if cpu != nil {
		m.cpu.WithLabelValues(device).Set(*cpu)
	} else {
		m.cpu.DeleteLabelValues(device)
	}
	m.mem.WithLabelValues(device).Set(float64(used))
	m.memL.WithLabelValues(device).Set(float64(limit))
}

func (m *Metrics) Command(c *store.Command) {
	m.commands.WithLabelValues(c.Kind, c.State).Inc()
	if c.FinishedAt != nil {
		m.commandLatency.WithLabelValues(c.Kind).Observe(c.FinishedAt.Sub(c.CreatedAt).Seconds())
	}
}

var knownKinds = map[string]bool{}

func init() {
	for _, k := range []string{"service.exited", "service.unhealthy", "service.restarting", "service.recovered", "service.failed", "service.started",
		"service.stopped", "fault.injected", "fault.cleared", "deploy.phase", "agent.started", "agent.reconnected", "sensor.disconnected", "sensor.reconnected",
		"device.connected", "device.online", "device.offline", "server.started", "server.interrupted", "deployment.target", "experiment.artifact_corrupted",
		"observed.rtt_high", "observed.rtt_normal", "observed.cpu_high", "observed.cpu_normal", "observed.memory_high", "observed.memory_normal", "observed.healthy"} {
		knownKinds[k] = true
	}
}

// Event folds kinds a device made up into one label value, so devices cannot create unbounded series.
func (m *Metrics) Event(kind string) {
	if !knownKinds[kind] {
		kind = "other"
	}
	m.events.WithLabelValues(kind).Inc()
}

func (m *Metrics) Ignored(reason string) { m.ignored.WithLabelValues(reason).Inc() }
func (m *Metrics) Session()              { m.sessions.Inc() }
func (m *Metrics) Replaced()             { m.replaced.Inc() }
func (m *Metrics) ArtifactBytes(n int)   { m.artifactBytes.Add(float64(n)) }
func (m *Metrics) LoginFailure()         { m.loginFailures.Inc() }

func (m *Metrics) Deployment(d *store.Deployment) {
	m.deployments.WithLabelValues(d.State).Inc()
	if d.StartedAt != nil && d.FinishedAt != nil {
		m.deployTime.Observe(d.FinishedAt.Sub(*d.StartedAt).Seconds())
	}
}

func (m *Metrics) Experiment(kind, state string) { m.experiments.WithLabelValues(kind, state).Inc() }

func (m *Metrics) Alerts(byRule map[string]int) {
	for rule, n := range byRule {
		m.alerts.WithLabelValues(rule).Set(float64(n))
	}
}

func (m *Metrics) HTTP(route string, code int, took time.Duration) {
	m.httpTotal.WithLabelValues(route, strconv.Itoa(code)).Inc()
	m.httpTime.WithLabelValues(route).Observe(took.Seconds())
}
