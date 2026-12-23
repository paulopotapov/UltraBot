package app_test

import (
	"io"
	"strings"
	"testing"
)

func (e *env) metric(line string) bool {
	e.t.Helper()
	r, err := e.http().Get("https://" + e.app.MetricsAddr + "/metrics")
	must(e.t, err)
	defer r.Body.Close()
	b, err := io.ReadAll(r.Body)
	must(e.t, err)
	return strings.Contains(string(b), line+"\n")
}

// A device that stays online across a restart has no transition, so the gauge must not depend on one.
func TestOnlineMetricSurvivesServerRestart(t *testing.T) {
	t.Parallel()
	e := newEnv(t)
	e.release("1.0.0", "")
	e.fleet(1, "1.0.0")
	want := `ubos_device_online{device="ubot-001"} 1`
	if !e.metric(want) {
		t.Fatal("no gauge before the restart")
	}
	e.restart()
	if !e.metric(want) {
		t.Fatal("no gauge after the restart")
	}
}
