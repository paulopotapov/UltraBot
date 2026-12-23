package store

import (
	"testing"
	"time"
)

func TestMeasure(t *testing.T) {
	t0 := time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)
	s := func(n int) time.Time { return t0.Add(time.Duration(n) * time.Second) }
	yes, no := true, false
	e := func(sub string, at int, up *bool) HealthEntry { return HealthEntry{"d", sub, s(at), up} }
	base := []HealthEntry{e("", -50, &yes), e("nav", -40, &yes), e("sim", -40, &yes)}
	for name, c := range map[string]struct {
		log               []HealthEntry
		up, down, unknown int
	}{
		"all up":               {base, 100, 0, 0},
		"one service down":     {append(base[:3:3], e("nav", 10, &no), e("nav", 30, &yes)), 80, 20, 0},
		"overlap counts once":  {append(base[:3:3], e("nav", 10, &no), e("sim", 20, &no), e("nav", 30, &yes), e("sim", 40, &yes)), 70, 30, 0},
		"offline":              {append(base[:3:3], e("", 90, &no)), 90, 10, 0},
		"not critical":         {append(base[:3:3], e("motion", 10, &no)), 100, 0, 0},
		"server away":          {append(base[:3:3], e("", 50, nil), e("", 60, &yes)), 90, 0, 10},
		"down beats unknown":   {append(base[:3:3], e("nav", 50, &no), e("", 50, nil), e("", 60, &yes)), 50, 50, 0},
		"nothing recorded":     {nil, 0, 0, 100},
		"after the window":     {append(base[:3:3], e("nav", 100, &no)), 100, 0, 0},
		"first seen in window": {[]HealthEntry{e("", 40, &yes), e("nav", 40, &yes), e("sim", 40, &yes)}, 60, 0, 40},
	} {
		a := Measure(c.log, []string{"nav", "sim"}, s(0), s(100))
		if a.Up != time.Duration(c.up)*time.Second || a.Down != time.Duration(c.down)*time.Second || a.Unknown != time.Duration(c.unknown)*time.Second {
			t.Errorf("%s: %+v", name, a)
		}
	}
	if a := (Availability{Up: time.Hour, Unknown: 3 * time.Hour}); *a.Percent() != 100 || *a.Measured() != 25 {
		t.Errorf("one hour of four: %v%% of %v%%", *a.Percent(), *a.Measured())
	}
	if (Availability{}).Percent() != nil || (Availability{}).Measured() != nil {
		t.Error("a percentage without a measurement")
	}
}

func TestClean(t *testing.T) {
	for in, want := range map[string]string{"a\x00b\x1b[31m": "ab[31m", "ok\tline\n": "ok\tline\n", "\xff": "\uFFFD", "äöü": "äö"} {
		if got := Clean(in, 5+boolInt(len(in) > 6)*4); got != want {
			t.Errorf("%q: %q, want %q", in, got, want)
		}
	}
}

func boolInt(b bool) int {
	if b {
		return 1
	}
	return 0
}
