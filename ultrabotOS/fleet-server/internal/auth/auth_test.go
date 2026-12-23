package auth

import (
	"testing"
	"time"
)

func TestPasswords(t *testing.T) {
	h, err := HashPassword("correct horse")
	if err != nil {
		t.Fatal(err)
	}
	other, _ := HashPassword("correct horse")
	if h == other || !CheckPassword(h, "correct horse") || CheckPassword(h, "wrong") {
		t.Error("password check is wrong")
	}
	for _, bad := range []string{"", "x", "$argon2id$v=19$m=1,t=1,p=0$YQ$YQ", "$argon2id$v=19$m=999999999,t=1,p=1$YQ$YQ", "$argon2i$v=19$m=1,t=1,p=1$YQ$YQ", h[:len(h)-3] + "$$$"} {
		if CheckPassword(bad, "x") {
			t.Errorf("%q was accepted", bad)
		}
	}
}

func TestLimiter(t *testing.T) {
	now := time.Now()
	l := NewLimiter(2, time.Minute)
	l.now = func() time.Time { return now }
	l.Add("a")
	if _, b := l.Blocked("a"); b {
		t.Error("blocked after one")
	}
	l.Add("a")
	if wait, b := l.Blocked("a"); !b || wait != time.Minute {
		t.Errorf("after two: %v %v", wait, b)
	}
	if _, b := l.Blocked("b"); b {
		t.Error("another key is blocked")
	}
	now = now.Add(time.Minute)
	if _, b := l.Blocked("a"); b {
		t.Error("still blocked after the window")
	}
}

func TestRolesAndCSRF(t *testing.T) {
	if !Allows(Admin, Viewer) || Allows(Viewer, Operator) || Allows("root", Viewer) || Allows("", "") {
		t.Error("role order is wrong")
	}
	if !CheckCSRF("s", CSRFToken("s")) || CheckCSRF("s", CSRFToken("t")) || CheckCSRF("s", "") {
		t.Error("CSRF check is wrong")
	}
}
