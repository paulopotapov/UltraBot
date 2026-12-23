package fleet

import (
	"context"
	"fmt"
	"sync"
	"time"
)

// denials keeps one refused device from filling the audit log, from which nothing can be deleted. The first refusal is
// recorded at once; equal ones that follow are counted and recorded together when the window ends.
type denials struct {
	mu   sync.Mutex
	seen map[denial]*repeats
}

type denial struct{ id, action, ip, detail string }

type repeats struct {
	since time.Time
	n     int
}

func (h *Hub) deny(ctx context.Context, id, action, ip, detail string) {
	k := denial{id, action, ip, detail}
	h.denials.mu.Lock()
	r := h.denials.seen[k]
	if r != nil {
		r.n++
	} else {
		if h.denials.seen == nil {
			h.denials.seen = map[denial]*repeats{}
		}
		h.denials.seen[k] = &repeats{since: time.Now()}
	}
	h.denials.mu.Unlock()
	if r == nil {
		h.auditDevice(ctx, id, action, "denied", ip, detail)
	}
}

// flushDenials records the counts of the windows that have ended by now.
func (h *Hub) flushDenials(now time.Time) {
	ended := map[denial]*repeats{}
	h.denials.mu.Lock()
	for k, r := range h.denials.seen {
		if now.Sub(r.since) >= h.cfg.DenialWindow {
			ended[k] = r
			delete(h.denials.seen, k)
		}
	}
	h.denials.mu.Unlock()
	if len(ended) == 0 {
		return
	}
	// The counts must be written at shutdown too.
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	for k, r := range ended {
		if r.n > 0 {
			h.auditDevice(ctx, k.id, k.action, "denied", k.ip, fmt.Sprintf("%s; repeated %d times since %s", k.detail, r.n, r.since.UTC().Format(time.RFC3339)))
		}
	}
}
