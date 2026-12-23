package store

import (
	"sort"
	"time"
)

// Availability is measured time, split by what was known.
type Availability struct{ Up, Down, Unknown time.Duration }

func (a *Availability) Add(b Availability) {
	a.Up += b.Up
	a.Down += b.Down
	a.Unknown += b.Unknown
}

// Percent is nil when nothing was measured.
func (a Availability) Percent() *float64 {
	total := a.Up + a.Down
	if total <= 0 {
		return nil
	}
	p := 100 * float64(a.Up) / float64(total)
	return &p
}

// Measured is the share of the time in which the state was known, in percent. It is nil when there was no time.
func (a Availability) Measured() *float64 {
	known := a.Up + a.Down
	if known+a.Unknown <= 0 {
		return nil
	}
	p := 100 * float64(known) / float64(known+a.Unknown)
	return &p
}

// Measure replays the transitions of one device over [from, to). The device is up while the connection and every
// critical service are up, down as soon as one of them is known to be down, and otherwise unknown.
func Measure(log []HealthEntry, critical []string, from, to time.Time) Availability {
	var a Availability
	if !to.After(from) {
		return a
	}
	state := map[string]*bool{"": nil}
	for _, c := range critical {
		state[c] = nil
	}
	entries := make([]HealthEntry, 0, len(log))
	for _, e := range log {
		if _, ok := state[e.Subject]; ok && e.At.Before(to) {
			entries = append(entries, e)
		}
	}
	sort.SliceStable(entries, func(i, j int) bool { return entries[i].At.Before(entries[j].At) })
	account := func(d time.Duration) {
		unknown := false
		for _, up := range state {
			if up == nil {
				unknown = true
			} else if !*up {
				a.Down += d
				return
			}
		}
		if unknown {
			a.Unknown += d
		} else {
			a.Up += d
		}
	}
	at := from
	for _, e := range entries {
		if e.At.After(at) {
			account(e.At.Sub(at))
			at = e.At
		}
		state[e.Subject] = e.Up
	}
	account(to.Sub(at))
	return a
}
