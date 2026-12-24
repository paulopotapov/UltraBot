package app_test

import "testing"

// The just-in-time compiler once made the first lab summary after a start take more than five seconds.
func TestDatabaseConnectionsDoNotUseJIT(t *testing.T) {
	e := newEnv(t)
	var jit string
	if err := e.app.Store.QueryRow(t.Context(), `SHOW jit`).Scan(&jit); err != nil || jit != "off" {
		t.Fatalf("jit is %q, %v", jit, err)
	}
}
