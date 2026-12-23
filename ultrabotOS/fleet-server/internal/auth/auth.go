// Package auth provides password hashing, session tokens and login throttling.
package auth

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/base64"
	"errors"
	"fmt"
	"strings"
	"sync"
	"time"

	"golang.org/x/crypto/argon2"
)

const (
	Viewer   = "viewer"
	Operator = "operator"
	Admin    = "admin"
)

var rank = map[string]int{Viewer: 1, Operator: 2, Admin: 3}

func ValidRole(r string) bool { return rank[r] > 0 }

// Allows reports whether a role includes the required one.
func Allows(role, required string) bool { return rank[role] > 0 && rank[role] >= rank[required] }

const (
	argonTime    = 2
	argonMemory  = 19 * 1024
	argonThreads = 1
)

// Hashing uses 19 MiB each; the limit keeps a login flood from exhausting memory.
var hashSlots = make(chan struct{}, 4)

func HashPassword(pw string) (string, error) {
	salt := make([]byte, 16)
	if _, err := rand.Read(salt); err != nil {
		return "", err
	}
	hashSlots <- struct{}{}
	defer func() { <-hashSlots }()
	h := argon2.IDKey([]byte(pw), salt, argonTime, argonMemory, argonThreads, 32)
	e := base64.RawStdEncoding
	return fmt.Sprintf("$argon2id$v=%d$m=%d,t=%d,p=%d$%s$%s", argon2.Version, argonMemory, argonTime, argonThreads,
		e.EncodeToString(salt), e.EncodeToString(h)), nil
}

func CheckPassword(encoded, pw string) bool {
	parts := strings.Split(encoded, "$")
	if len(parts) != 6 || parts[1] != "argon2id" {
		return false
	}
	var v int
	var m, t uint32
	var p uint8
	if _, err := fmt.Sscanf(parts[2], "v=%d", &v); err != nil || v != argon2.Version {
		return false
	}
	if _, err := fmt.Sscanf(parts[3], "m=%d,t=%d,p=%d", &m, &t, &p); err != nil || m > 1<<20 || t > 100 || p == 0 {
		return false
	}
	salt, err1 := base64.RawStdEncoding.DecodeString(parts[4])
	want, err2 := base64.RawStdEncoding.DecodeString(parts[5])
	if err1 != nil || err2 != nil || len(want) == 0 {
		return false
	}
	hashSlots <- struct{}{}
	defer func() { <-hashSlots }()
	got := argon2.IDKey([]byte(pw), salt, t, m, p, uint32(len(want)))
	return subtle.ConstantTimeCompare(got, want) == 1
}

var dummyHash = sync.OnceValue(func() string {
	h, _ := HashPassword("no such user")
	return h
})

// BurnCheck spends the time of a real check, so an unknown user cannot be told apart by timing.
func BurnCheck(pw string) { CheckPassword(dummyHash(), pw) }

func CheckPasswordPolicy(pw string) error {
	if len(pw) < 12 || len(pw) > 256 {
		return errors.New("password must have 12 to 256 characters")
	}
	return nil
}

// NewToken returns a random secret for the client and the hash that is stored.
func NewToken(prefix string) (token string, hash []byte) {
	b := make([]byte, 32)
	if _, err := rand.Read(b); err != nil {
		panic(err)
	}
	token = prefix + base64.RawURLEncoding.EncodeToString(b)
	return token, HashToken(token)
}

func HashToken(token string) []byte {
	h := sha256.Sum256([]byte(token))
	return h[:]
}

// CSRFToken is derived from the session secret, so nothing usable is stored on the server.
func CSRFToken(session string) string {
	m := hmac.New(sha256.New, []byte(session))
	m.Write([]byte("ubos-csrf"))
	return base64.RawURLEncoding.EncodeToString(m.Sum(nil))
}

func CheckCSRF(session, got string) bool {
	return got != "" && subtle.ConstantTimeCompare([]byte(CSRFToken(session)), []byte(got)) == 1
}

// Limiter counts events per key in fixed windows.
type Limiter struct {
	mu     sync.Mutex
	window time.Duration
	max    int
	now    func() time.Time
	m      map[string]*bucket
}

type bucket struct {
	start time.Time
	n     int
}

func NewLimiter(max int, window time.Duration) *Limiter {
	return &Limiter{window: window, max: max, now: time.Now, m: map[string]*bucket{}}
}

// Blocked reports whether the key used up its budget and for how long it stays blocked.
func (l *Limiter) Blocked(key string) (time.Duration, bool) {
	l.mu.Lock()
	defer l.mu.Unlock()
	b := l.get(key)
	if b.n >= l.max {
		return b.start.Add(l.window).Sub(l.now()), true
	}
	return 0, false
}

// Add counts one event and reports whether it was still within the budget.
func (l *Limiter) Add(key string) bool {
	l.mu.Lock()
	defer l.mu.Unlock()
	b := l.get(key)
	b.n++
	return b.n <= l.max
}

// Refund takes back one event that turned out not to count.
func (l *Limiter) Refund(key string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if b := l.get(key); b.n > 0 {
		b.n--
	}
}

func (l *Limiter) Reset(key string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	delete(l.m, key)
}

func (l *Limiter) get(key string) *bucket {
	now := l.now()
	if len(l.m) > 10000 {
		for k, b := range l.m {
			if now.Sub(b.start) >= l.window {
				delete(l.m, k)
			}
		}
	}
	b := l.m[key]
	if b == nil || now.Sub(b.start) >= l.window {
		b = &bucket{start: now}
		l.m[key] = b
	}
	return b
}
