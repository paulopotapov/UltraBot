// Package api serves the HTTP API and the dashboard.
package api

import (
	"context"
	"encoding/json"
	"errors"
	"io"
	"log/slog"
	"net"
	"net/http"
	"os"
	"path"
	"path/filepath"
	"runtime/debug"
	"strconv"
	"strings"
	"time"

	"golang.org/x/sync/singleflight"

	"ultrabotos/fleet-server/internal/alerts"
	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/auth"
	"ultrabotos/fleet-server/internal/bus"
	"ultrabotos/fleet-server/internal/deploy"
	"ultrabotos/fleet-server/internal/fleet"
	"ultrabotos/fleet-server/internal/lab"
	"ultrabotos/fleet-server/internal/metrics"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

type API struct {
	Store        *store.Store
	Bus          *bus.Bus
	Metrics      *metrics.Metrics
	Hub          *fleet.Hub
	Deploy       *deploy.Engine
	Lab          *lab.Lab
	Alerts       *alerts.Engine
	Keys         release.TrustedKeys
	ArtifactsDir string
	StaticDir    string
	SessionTTL   time.Duration
	Closing      <-chan struct{} // ends streams at shutdown

	loginUser, loginIP, anonymous *auth.Limiter
	verifying                     singleflight.Group // by release
	verifySlots                   chan struct{}
}

const (
	cookieName = "ubos_session"
	base       = "/api/v1"
	maxBody    = 64 << 10
	commandTTL = time.Minute
)

type handler func(w http.ResponseWriter, r *request) error

// Route is one line of the API table. Role "" means that no session is needed.
type Route struct {
	Method, Path, Role string
	action             string // audited when set
	h                  handler
	upload             bool
}

type request struct {
	*http.Request
	user    *session
	target  string // for the audit log
	detail  string
	actor   string
	noAudit bool
}

type session struct {
	username, role, token, kind string
	expires                     time.Time
}

func (a *API) Routes() []Route {
	v, o, ad := auth.Viewer, auth.Operator, auth.Admin
	return []Route{
		{"POST", "/auth/login", "", "auth.login", a.login, false},
		{"POST", "/auth/token", "", "auth.token", a.login, false},
		{"POST", "/auth/logout", v, "auth.logout", a.logout, false},
		{"GET", "/auth/me", v, "", a.me, false},
		{"GET", "/users", ad, "users.list", a.listUsers, false},
		{"POST", "/users", ad, "user.create", a.createUser, false},
		{"PATCH", "/users/{username}", ad, "user.update", a.updateUser, false},

		{"GET", "/overview", v, "", a.overview, false},
		{"GET", "/devices", v, "", a.listDevices, false},
		{"GET", "/devices/{id}", v, "", a.getDevice, false},
		{"PATCH", "/devices/{id}", o, "device.update", a.updateDevice, false},
		{"POST", "/devices/{id}/revoke", ad, "device.revoke", a.revokeDevice, false},
		{"GET", "/devices/{id}/telemetry", v, "", a.telemetry, false},
		{"GET", "/devices/{id}/events", v, "", a.events, false},
		{"POST", "/devices/{id}/services/{name}/start", o, "service.start", a.service("start"), false},
		{"POST", "/devices/{id}/services/{name}/stop", o, "service.stop", a.service("stop"), false},
		{"POST", "/devices/{id}/services/{name}/restart", o, "service.restart", a.service("restart"), false},
		{"POST", "/devices/{id}/services/{name}/logs", o, "service.logs", a.logs, false},
		{"GET", "/events", v, "", a.events, false},
		{"GET", "/commands", v, "", a.listCommands, false},
		{"GET", "/commands/{id}", v, "", a.getCommand, false},
		{"GET", "/groups", v, "", a.listGroups, false},
		{"POST", "/groups", o, "group.create", a.createGroup, false},
		{"DELETE", "/groups/{name}", o, "group.delete", a.deleteGroup, false},
		{"POST", "/enrollment-tokens", ad, "enrollment_token.create", a.createToken, false},

		{"GET", "/releases", v, "", a.listReleases, false},
		{"POST", "/releases", ad, "release.upload", a.uploadRelease, true},
		{"GET", "/releases/compare", v, "", a.compareReleases, false},
		{"GET", "/releases/{version}", v, "", a.getRelease, false},
		{"POST", "/releases/{version}/verify", v, "release.verify", a.verifyRelease, false},
		{"POST", "/releases/{version}/quarantine", ad, "release.quarantine", a.quarantine, false},
		{"POST", "/releases/{version}/release", ad, "release.release", a.unquarantine, false},

		{"GET", "/deployments", v, "", a.listDeployments, false},
		{"POST", "/deployments", o, "deployment.create", a.createDeployment, false},
		{"GET", "/deployments/{id}", v, "", a.getDeployment, false},
		{"POST", "/deployments/{id}/cancel", o, "deployment.cancel", a.actDeployment, false},
		{"POST", "/deployments/{id}/pause", o, "deployment.pause", a.actDeployment, false},
		{"POST", "/deployments/{id}/resume", o, "deployment.resume", a.actDeployment, false},
		{"POST", "/deployments/{id}/rollback", o, "deployment.rollback", a.actDeployment, false},
		{"POST", "/deployments/{id}/retry", o, "deployment.retry", a.actDeployment, false},

		{"GET", "/experiments", v, "", a.listExperiments, false},
		{"POST", "/experiments", o, "experiment.create", a.createExperiment, false},
		{"GET", "/experiments/summary", v, "", a.experimentSummary, false},
		{"GET", "/experiments/{id}", v, "", a.getExperiment, false},
		{"POST", "/experiments/{id}/abort", o, "experiment.abort", a.abortExperiment, false},

		{"GET", "/metrics/fleet", v, "", a.fleetMetrics, false},
		{"GET", "/alerts", v, "", a.listAlerts, false},
		{"GET", "/audit", o, "audit.read", a.listAudit, false},
		{"GET", "/reports/{name}", o, "report.download", a.reports, false},
		{"GET", "/stream", v, "", a.stream, false},
	}
}

func (a *API) Handler() http.Handler {
	a.loginUser, a.loginIP, a.anonymous = auth.NewLimiter(5, time.Minute), auth.NewLimiter(50, time.Minute), auth.NewLimiter(60, time.Minute)
	a.verifySlots = make(chan struct{}, 2)
	mux := http.NewServeMux()
	for _, r := range a.Routes() {
		mux.Handle(r.Method+" "+base+r.Path, a.wrap(r))
	}
	mux.HandleFunc("/api/", func(w http.ResponseWriter, r *http.Request) {
		writeError(w, apierr.NotFound("route"))
	})
	mux.HandleFunc("GET /healthz", func(w http.ResponseWriter, r *http.Request) {
		ctx, cancel := context.WithTimeout(r.Context(), 2*time.Second)
		defer cancel()
		if err := a.Store.Ping(ctx); err != nil {
			http.Error(w, "database is not reachable", http.StatusServiceUnavailable)
			return
		}
		io.WriteString(w, "ok\n")
	})
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet && r.Method != http.MethodHead {
			w.Header().Set("Allow", "GET, HEAD")
			http.Error(w, "method not allowed", http.StatusMethodNotAllowed)
			return
		}
		a.static(w, r)
	})
	return securityHeaders(mux)
}

func securityHeaders(next http.Handler) http.Handler {
	// A Vite build loads only its own files. Inline style attributes are allowed because chart elements set them;
	// inline scripts and style blocks are not.
	const csp = "default-src 'none'; script-src 'self'; style-src 'self'; style-src-attr 'unsafe-inline'; img-src 'self' data:; " +
		"font-src 'self'; connect-src 'self'; manifest-src 'self'; worker-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'; object-src 'none'"
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		h := w.Header()
		h.Set("Content-Security-Policy", csp)
		h.Set("Strict-Transport-Security", "max-age=31536000")
		h.Set("X-Content-Type-Options", "nosniff")
		h.Set("X-Frame-Options", "DENY")
		h.Set("Referrer-Policy", "no-referrer")
		h.Set("Permissions-Policy", "camera=(), geolocation=(), microphone=(), usb=()")
		h.Set("Cross-Origin-Opener-Policy", "same-origin")
		h.Set("Cross-Origin-Resource-Policy", "same-origin")
		if strings.HasPrefix(r.URL.Path, "/api/") {
			h.Set("Cache-Control", "no-store")
		}
		next.ServeHTTP(w, r)
	})
}

type statusWriter struct {
	http.ResponseWriter
	code int
}

func (s *statusWriter) WriteHeader(code int) {
	if s.code == 0 {
		s.code = code
	}
	s.ResponseWriter.WriteHeader(code)
}

func (s *statusWriter) Write(b []byte) (int, error) {
	if s.code == 0 {
		s.code = http.StatusOK
	}
	return s.ResponseWriter.Write(b)
}

func (s *statusWriter) Unwrap() http.ResponseWriter { return s.ResponseWriter }

func remoteIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

func (a *API) wrap(route Route) http.Handler {
	label := route.Method + " " + route.Path
	return http.HandlerFunc(func(rw http.ResponseWriter, hr *http.Request) {
		start := time.Now()
		w := &statusWriter{ResponseWriter: rw}
		r := &request{Request: hr, target: strings.TrimPrefix(hr.URL.Path, base+"/")}
		limit := int64(maxBody)
		if route.upload {
			limit = release.MaxArtifactBytes + 1<<20
		}
		hr.Body = http.MaxBytesReader(w, hr.Body, limit)
		var err error
		func() {
			defer func() {
				if p := recover(); p != nil {
					if p == http.ErrAbortHandler {
						panic(p)
					}
					slog.Error("panic in handler", "route", label, "panic", p, "stack", string(debug.Stack()))
					err = errors.New("panic")
				}
			}()
			if err = a.authorize(r, route); err == nil {
				err = route.h(w, r)
			}
		}()
		if err != nil {
			var ae *apierr.Error
			var tooBig *http.MaxBytesError
			switch {
			case errors.As(err, &ae):
			case errors.As(err, &tooBig):
				ae = apierr.New(http.StatusRequestEntityTooLarge, "too_large", "the request is larger than %d bytes", tooBig.Limit)
			case store.IsBadText(err):
				ae = apierr.Bad("the request has text with a NUL character or invalid UTF-8")
			default:
				if hr.Context().Err() == nil {
					slog.Error("request failed", "route", label, "error", err)
				}
				ae = apierr.New(http.StatusInternalServerError, "internal", "internal error")
			}
			if r.detail != "" {
				r.detail += "; "
			}
			r.detail += ae.Code + ": " + ae.Message
			if w.code == 0 {
				writeError(w, ae)
			}
			a.audit(r, route, ae.Status)
		} else {
			a.audit(r, route, w.code)
		}
		a.Metrics.HTTP(label, w.code, time.Since(start))
	})
}

func (a *API) audit(r *request, route Route, code int) {
	action := route.action
	if action == "" {
		if code != http.StatusForbidden {
			return
		}
		action = "api.read"
	}
	if r.noAudit {
		return
	}
	outcome := "success"
	switch {
	case code == http.StatusUnauthorized || code == http.StatusForbidden || code == http.StatusTooManyRequests:
		outcome = "denied"
	case code >= 500:
		outcome = "error"
	case code >= 400:
		outcome = "refused"
	}
	entry := store.Audit{Actor: r.actor, Role: "-", Action: action, Target: r.target, Outcome: outcome, RemoteIP: remoteIP(r.Request), Detail: r.detail}
	if r.user != nil {
		entry.Actor, entry.Role = r.user.username, r.user.role
	} else {
		if entry.Actor == "" {
			entry.Actor = "anonymous"
		}
		// Callers without a session must not be able to fill the audit log.
		if outcome != "success" && !a.anonymous.Add(entry.RemoteIP) {
			return
		}
	}
	// The record must be written even when the client has gone away.
	ctx, cancel := context.WithTimeout(context.WithoutCancel(r.Context()), 5*time.Second)
	defer cancel()
	if err := store.AddAudit(ctx, a.Store, entry); err != nil {
		slog.Error("write audit", "action", action, "error", err)
	}
}

var errUnauthenticated = apierr.New(http.StatusUnauthorized, "unauthenticated", "sign in first")

func (a *API) authorize(r *request, route Route) error {
	if route.Role == "" {
		return nil
	}
	s, err := a.session(r.Request)
	if err != nil {
		return err
	}
	r.user = s
	if r.Method != http.MethodGet && s.kind == "cookie" && !auth.CheckCSRF(s.token, r.Header.Get("X-CSRF-Token")) {
		return apierr.New(http.StatusForbidden, "csrf", "the X-CSRF-Token header is missing or wrong")
	}
	if !auth.Allows(s.role, route.Role) {
		return apierr.New(http.StatusForbidden, "forbidden", "this needs the role %s", route.Role)
	}
	return nil
}

func (a *API) session(r *http.Request) (*session, error) {
	s := &session{}
	if h := r.Header.Get("Authorization"); h != "" {
		token, ok := strings.CutPrefix(h, "Bearer ")
		if !ok {
			return nil, errUnauthenticated
		}
		s.token, s.kind = token, "bearer"
	} else if c, err := r.Cookie(cookieName); err == nil {
		s.token, s.kind = c.Value, "cookie"
	} else {
		return nil, errUnauthenticated
	}
	rows, err := store.One[struct {
		Username, Role string
		ExpiresAt      time.Time
	}](r.Context(), a.Store, `SELECT u.username, u.role, s.expires_at FROM sessions s JOIN users u USING (username)
		WHERE s.token_hash=$1 AND s.kind=$2 AND s.expires_at > now() AND NOT u.disabled`, auth.HashToken(s.token), s.kind)
	if err != nil {
		return nil, err
	}
	if rows == nil {
		return nil, errUnauthenticated
	}
	s.username, s.role, s.expires = rows.Username, rows.Role, rows.ExpiresAt
	return s, nil
}

func writeJSON(w http.ResponseWriter, code int, v any) error {
	raw, err := json.Marshal(v)
	if err != nil {
		return err
	}
	w.Header().Set("Content-Type", "application/json")
	w.WriteHeader(code)
	w.Write(append(raw, '\n'))
	return nil
}

func writeError(w http.ResponseWriter, e *apierr.Error) {
	writeJSON(w, e.Status, map[string]any{"error": map[string]string{"code": e.Code, "message": e.Message}})
}

func items(w http.ResponseWriter, v any) error {
	return writeJSON(w, http.StatusOK, map[string]any{"items": v})
}

// decode reads a strict JSON body. An empty body is allowed only when optional is set.
func decode(r *request, v any, optional bool) error {
	dec := json.NewDecoder(r.Body)
	dec.DisallowUnknownFields()
	err := dec.Decode(v)
	if err == io.EOF && optional {
		return nil
	}
	var tooBig *http.MaxBytesError
	if errors.As(err, &tooBig) {
		return err
	}
	if err != nil {
		return apierr.Bad("the body is not valid: %s", strings.TrimPrefix(err.Error(), "json: "))
	}
	if _, err := dec.Token(); err != io.EOF {
		return apierr.Bad("the body has trailing data")
	}
	return nil
}

func validNumber(s string) bool {
	_, err := strconv.ParseInt(s, 10, 64)
	return err == nil
}

func page(r *request, validID func(string) bool) (store.Page, error) {
	p := store.Page{Limit: 100}
	q := r.URL.Query()
	if v := q.Get("limit"); v != "" {
		n, err := strconv.Atoi(v)
		if err != nil || n < 1 || n > 500 {
			return p, apierr.Field("limit must be between 1 and 500")
		}
		p.Limit = n
	}
	if v := q.Get("before"); v != "" {
		t, err := time.Parse(time.RFC3339, v)
		if err != nil {
			return p, apierr.Field("before must be an RFC 3339 time")
		}
		p.Before = &t
	}
	if v := q.Get("before_id"); v != "" {
		if p.Before == nil || !validID(v) {
			return p, apierr.Field("before_id is the id of the last row, together with its time in before")
		}
		p.BeforeID = v
	}
	return p, nil
}

func queryRange(r *request, def time.Duration) (time.Duration, string, error) {
	v := r.URL.Query().Get("range")
	if v == "" {
		return def, def.String(), nil
	}
	var d time.Duration
	var err error
	if days, ok := strings.CutSuffix(v, "d"); ok {
		var n int
		n, err = strconv.Atoi(days)
		if n > 30 {
			n = 31
		}
		d = time.Duration(n) * 24 * time.Hour
	} else {
		d, err = time.ParseDuration(v)
	}
	if err != nil || d < time.Minute || d > 30*24*time.Hour {
		return 0, "", apierr.Field("range must be between 1m and 30d")
	}
	return d, v, nil
}

func filter(r *request, names ...string) (map[string]string, error) {
	out := map[string]string{}
	for _, n := range names {
		v := r.URL.Query().Get(n)
		if v != store.Clean(v, 128) {
			return nil, apierr.Field("%s is invalid", n)
		}
		out[n] = v
	}
	return out, nil
}

// static serves the dashboard and answers unknown paths with index.html, so that its own routes can be opened directly.
func (a *API) static(w http.ResponseWriter, r *http.Request) {
	if a.StaticDir == "" {
		http.Error(w, "the dashboard is not installed", http.StatusNotFound)
		return
	}
	name := path.Clean("/" + r.URL.Path)
	root, err := os.OpenRoot(a.StaticDir) // confines symlinks too
	if err != nil {
		http.Error(w, "the dashboard is not installed", http.StatusNotFound)
		return
	}
	defer root.Close()
	open := func(n string) (*os.File, os.FileInfo) {
		f, err := root.Open(filepath.FromSlash(strings.TrimPrefix(n, "/")))
		if err != nil {
			return nil, nil
		}
		info, err := f.Stat()
		if err != nil || !info.Mode().IsRegular() {
			f.Close()
			return nil, nil
		}
		return f, info
	}
	f, info := open(name)
	if f == nil {
		// A missing file is an error, but /releases/1.0.0 is a page.
		if strings.HasPrefix(name, "/assets/") || strings.ContainsAny(path.Ext(name), "abcdefghijklmnopqrstuvwxyz") {
			http.NotFound(w, r)
			return
		}
		name = "/index.html"
		if f, info = open(name); f == nil {
			http.Error(w, "the dashboard is not installed", http.StatusNotFound)
			return
		}
	}
	defer f.Close()
	if strings.HasPrefix(name, "/assets/") {
		w.Header().Set("Cache-Control", "public, max-age=31536000, immutable") // Vite puts a hash into these names
	} else {
		w.Header().Set("Cache-Control", "no-cache")
	}
	http.ServeContent(w, r, name, info.ModTime(), f)
}
