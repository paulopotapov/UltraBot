package fleet

import (
	"math"
	"strings"
	"time"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/store"
)

// Device input is never trusted: every value is bounded before it is stored or shown.

func num(f float64) float64 {
	if math.IsNaN(f) || math.IsInf(f, 0) {
		return 0
	}
	return f
}

// measured is nil for NaN and infinities, with which a device reports that it could not measure a value.
func measured(f float64) *float64 {
	if math.IsNaN(f) || math.IsInf(f, 0) {
		return nil
	}
	return &f
}

func i64(u uint64) int64 { return int64(min(u, math.MaxInt64)) }

func fromMs(ms int64, fallback time.Time) time.Time {
	const lo, hi = 946684800000, 4102444800000 // years 2000 and 2100
	if ms < lo || ms > hi {
		return fallback
	}
	return time.UnixMilli(ms).UTC()
}

func serviceState(s pb.ServiceState) string {
	if s == pb.ServiceState_SERVICE_STATE_UNSPECIFIED || pb.ServiceState_name[int32(s)] == "" {
		return "stopped"
	}
	return strings.ToLower(strings.TrimPrefix(s.String(), "SERVICE_"))
}

func services(in []*pb.ServiceStatus, critical map[string]bool, now time.Time) []store.Service {
	out := make([]store.Service, 0, len(in))
	for _, s := range in[:min(len(in), 64)] {
		name := store.Clean(s.GetName(), 64)
		out = append(out, store.Service{Name: name, State: serviceState(s.GetState()), Critical: critical == nil || critical[name],
			PID: s.GetPid(), Restarts: s.GetRestarts(), Since: fromMs(s.GetSinceMs(), now), LastExitCode: s.GetLastExitCode(),
			LastExitSignal: s.GetLastExitSignal(), Detail: store.Clean(s.GetDetail(), 512), CPUPercent: measured(s.GetCpuPercent()), RSSBytes: i64(s.GetRssBytes())})
	}
	return out
}

func readings(in []*pb.SimulatedReading) []store.Reading {
	out := make([]store.Reading, 0, len(in))
	for _, r := range in[:min(len(in), 64)] {
		out = append(out, store.Reading{Name: store.Clean(r.GetName(), 64), Value: num(r.GetValue()), Unit: store.Clean(r.GetUnit(), 16)})
	}
	return out
}

// Health summarizes a connected device.
func Health(ss []store.Service) string {
	if len(ss) == 0 {
		return "unknown"
	}
	h := "healthy"
	for _, s := range ss {
		if s.Critical && s.State == "failed" {
			return "failed"
		}
		if s.State != "healthy" {
			h = "degraded"
		}
	}
	return h
}

func lines(in []string) []string {
	out := make([]string, 0, min(len(in), 500))
	for _, l := range in[:min(len(in), 500)] {
		out = append(out, store.Clean(l, 4096))
	}
	return out
}

func versions(in []string) []string {
	out := make([]string, 0, len(in))
	for _, v := range in[:min(len(in), 64)] {
		out = append(out, store.Clean(v, 32))
	}
	return out
}

// deviceEventKind admits only the families a device may report, so it cannot forge the server's own records.
func deviceEventKind(k string) bool {
	if len(k) > 64 || k != store.Clean(k, 64) {
		return false
	}
	for _, p := range []string{"service.", "fault.", "deploy.", "agent.", "sensor."} {
		if strings.HasPrefix(k, p) && len(k) > len(p) {
			return true
		}
	}
	return false
}
