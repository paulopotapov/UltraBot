// Package bus fans changed objects out to live subscribers.
package bus

import (
	"encoding/json"
	"log/slog"
	"sync"
)

type Message struct {
	Type string
	Data []byte
}

type Bus struct {
	mu   sync.Mutex
	subs map[chan Message]struct{}
}

func New() *Bus { return &Bus{subs: map[chan Message]struct{}{}} }

func (b *Bus) Subscribe() (<-chan Message, func()) {
	ch := make(chan Message, 256)
	b.mu.Lock()
	b.subs[ch] = struct{}{}
	b.mu.Unlock()
	return ch, func() {
		b.mu.Lock()
		defer b.mu.Unlock()
		if _, ok := b.subs[ch]; ok {
			delete(b.subs, ch)
			close(ch)
		}
	}
}

// Publish never blocks. A subscriber that cannot keep up is closed, and its client reconnects and reloads.
func (b *Bus) Publish(typ string, v any) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if len(b.subs) == 0 {
		return
	}
	data, err := json.Marshal(v)
	if err != nil {
		slog.Error("encode stream message", "type", typ, "error", err)
		return
	}
	for ch := range b.subs {
		select {
		case ch <- Message{typ, data}:
		default:
			delete(b.subs, ch)
			close(ch)
		}
	}
}
