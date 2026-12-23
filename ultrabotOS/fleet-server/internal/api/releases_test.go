package api

import (
	"net/http"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"ultrabotos/fleet-server/internal/apierr"
)

func TestVerificationsAreSharedAndBounded(t *testing.T) {
	a := &API{verifySlots: make(chan struct{}, 2)}
	var runs atomic.Int32
	started, release := make(chan struct{}, 20), make(chan struct{})
	run := func() (any, error) {
		runs.Add(1)
		started <- struct{}{}
		<-release
		return "done", nil
	}
	var wg sync.WaitGroup
	call := func(version string) {
		wg.Go(func() {
			if v, err := a.shared(version, run); v != "done" || err != nil {
				t.Errorf("%s: %v %v", version, v, err)
			}
		})
	}
	call("1.0.0")
	call("1.1.0")
	<-started
	<-started
	for range 10 {
		call("1.0.0")
	}
	time.Sleep(50 * time.Millisecond)
	_, err := a.shared("1.2.0", run)
	if ae, ok := apierr.As(err); !ok || ae.Status != http.StatusTooManyRequests {
		t.Errorf("a third release at the same time: %v", err)
	}
	close(release)
	wg.Wait()
	if n := runs.Load(); n != 2 {
		t.Errorf("%d runs for two releases", n)
	}
	if v, err := a.shared("1.2.0", run); v != "done" || err != nil {
		t.Errorf("after the others: %v %v", v, err)
	}
}
