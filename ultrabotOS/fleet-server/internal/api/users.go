package api

import (
	"context"
	"errors"
	"fmt"
	"net/http"
	"os"
	"path"
	"regexp"
	"strconv"
	"strings"
	"time"

	"github.com/jackc/pgx/v5"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/auth"
	"ultrabotos/fleet-server/internal/store"
)

var usernameRE = regexp.MustCompile(`^[a-z][a-z0-9._-]{1,31}$`)

func (a *API) login(w http.ResponseWriter, r *request) error {
	var in struct {
		Username string `json:"username"`
		Password string `json:"password"`
	}
	if err := decode(r, &in, false); err != nil {
		return err
	}
	kind := "cookie"
	if path.Base(r.URL.Path) == "token" {
		kind = "bearer"
	}
	r.actor, r.target = store.Clean(in.Username, 64), "user/"+store.Clean(in.Username, 64)
	ip := remoteIP(r.Request)
	key := ip + "|" + in.Username
	limited := func(l *auth.Limiter, key string) error {
		wait, _ := l.Blocked(key)
		w.Header().Set("Retry-After", strconv.Itoa(int(wait.Seconds())+1))
		return apierr.New(http.StatusTooManyRequests, "rate_limited", "too many failed sign-ins, try again later")
	}
	// Every attempt counts before the slow password check, or parallel attempts would all pass. A correct one is refunded.
	// The address comes first and a name that cannot exist is not remembered, so one address cannot fill the memory.
	if !a.loginIP.Add(ip) {
		return limited(a.loginIP, ip)
	}
	var u *store.User
	if usernameRE.MatchString(in.Username) {
		if !a.loginUser.Add(key) {
			a.loginIP.Refund(ip)
			return limited(a.loginUser, key)
		}
		var err error
		if u, err = store.One[store.User](r.Context(), a.Store, `SELECT * FROM users WHERE username=$1`, in.Username); err != nil {
			return err
		}
	}
	ok := false
	if u == nil {
		auth.BurnCheck(in.Password)
	} else {
		ok = auth.CheckPassword(u.PasswordHash, in.Password) && !u.Disabled
	}
	token, hash := auth.NewToken("ubos_")
	expires := time.Now().UTC().Add(a.SessionTTL).Truncate(time.Second)
	if ok {
		// The password may have been changed since it was read. Locking the row orders this against updateUser: either the
		// new password is seen here, or the session is there when updateUser deletes the old ones.
		tag, err := a.Store.Exec(r.Context(), `INSERT INTO sessions(token_hash,username,kind,expires_at)
			SELECT $1,username,$3,$4 FROM users WHERE username=$2 AND password_hash=$5 AND NOT disabled FOR SHARE`, hash, u.Username, kind, expires, u.PasswordHash)
		if err != nil {
			return err
		}
		ok = tag.RowsAffected() == 1
	}
	if !ok {
		a.Metrics.LoginFailure()
		return apierr.New(http.StatusUnauthorized, "unauthenticated", "user name or password is wrong")
	}
	a.loginUser.Reset(key)
	a.loginIP.Refund(ip)
	if kind == "bearer" {
		return writeJSON(w, http.StatusOK, map[string]any{"token": token, "username": u.Username, "role": u.Role, "expires_at": expires})
	}
	http.SetCookie(w, &http.Cookie{Name: cookieName, Value: token, Path: "/", Expires: expires, HttpOnly: true, Secure: true, SameSite: http.SameSiteStrictMode})
	return writeJSON(w, http.StatusOK, map[string]any{"username": u.Username, "role": u.Role, "csrf_token": auth.CSRFToken(token)})
}

func (a *API) logout(w http.ResponseWriter, r *request) error {
	if _, err := a.Store.Exec(r.Context(), `DELETE FROM sessions WHERE token_hash=$1`, auth.HashToken(r.user.token)); err != nil {
		return err
	}
	http.SetCookie(w, &http.Cookie{Name: cookieName, Path: "/", MaxAge: -1, HttpOnly: true, Secure: true, SameSite: http.SameSiteStrictMode})
	w.WriteHeader(http.StatusNoContent)
	return nil
}

func (a *API) me(w http.ResponseWriter, r *request) error {
	out := map[string]any{"username": r.user.username, "role": r.user.role}
	if r.user.kind == "cookie" {
		out["csrf_token"] = auth.CSRFToken(r.user.token)
	}
	return writeJSON(w, http.StatusOK, out)
}

func (a *API) listUsers(w http.ResponseWriter, r *request) error {
	us, err := store.Many[store.User](r.Context(), a.Store, `SELECT * FROM users ORDER BY username`)
	if err != nil {
		return err
	}
	return items(w, us)
}

func (a *API) createUser(w http.ResponseWriter, r *request) error {
	var in struct {
		Username string `json:"username"`
		Password string `json:"password"`
		Role     string `json:"role"`
	}
	if err := decode(r, &in, false); err != nil {
		return err
	}
	r.target, r.detail = "user/"+store.Clean(in.Username, 64), "role "+store.Clean(in.Role, 16)
	if !usernameRE.MatchString(in.Username) {
		return apierr.Field("username must have 2 to 32 of a-z, 0-9, dot, dash and underscore, and start with a letter")
	}
	if !auth.ValidRole(in.Role) {
		return apierr.Field("role must be viewer, operator or admin")
	}
	if err := auth.CheckPasswordPolicy(in.Password); err != nil {
		return apierr.Field("%s", err)
	}
	hash, err := auth.HashPassword(in.Password)
	if err != nil {
		return err
	}
	u, err := store.One[store.User](r.Context(), a.Store, `INSERT INTO users(username,password_hash,role) VALUES ($1,$2,$3) RETURNING *`, in.Username, hash, in.Role)
	if store.IsUnique(err) {
		return apierr.Conflict("user_exists", "the user exists already")
	}
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusCreated, u)
}

func (a *API) updateUser(w http.ResponseWriter, r *request) error {
	var in struct {
		Role     *string `json:"role"`
		Password *string `json:"password"`
		Disabled *bool   `json:"disabled"`
	}
	if err := decode(r, &in, false); err != nil {
		return err
	}
	name := r.PathValue("username")
	var changes []string
	var hash *string
	if in.Role != nil {
		if !auth.ValidRole(*in.Role) {
			return apierr.Field("role must be viewer, operator or admin")
		}
		changes = append(changes, "role "+*in.Role)
	}
	if in.Disabled != nil {
		changes = append(changes, fmt.Sprintf("disabled %t", *in.Disabled))
	}
	if in.Password != nil {
		if err := auth.CheckPasswordPolicy(*in.Password); err != nil {
			return apierr.Field("%s", err)
		}
		h, err := auth.HashPassword(*in.Password)
		if err != nil {
			return err
		}
		hash = &h
		changes = append(changes, "password")
	}
	r.detail = strings.Join(changes, ", ")
	if len(changes) == 0 {
		return apierr.Field("nothing to change")
	}
	if name == r.user.username && (in.Role != nil || in.Disabled != nil) {
		return apierr.Conflict("own_account", "you cannot change your own role or disable yourself")
	}
	var u *store.User
	if err := a.Store.Tx(r.Context(), func(tx pgx.Tx) (err error) {
		if u, err = store.One[store.User](r.Context(), tx, `UPDATE users SET role=COALESCE($2,role), disabled=COALESCE($3,disabled), password_hash=COALESCE($4,password_hash)
			WHERE username=$1 RETURNING *`, name, in.Role, in.Disabled, hash); err != nil {
			return err
		}
		if u == nil {
			return apierr.NotFound("user")
		}
		// Old sessions must not outlive a changed password or role.
		_, err = tx.Exec(r.Context(), `DELETE FROM sessions WHERE username=$1 AND token_hash <> $2`, name, auth.HashToken(r.user.token))
		return err
	}); err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, u)
}

// SeedUser creates a user from a password file when it does not exist. An existing user is not changed.
func SeedUser(ctx context.Context, st *store.Store, name, role, file string) error {
	var exists bool
	if err := st.QueryRow(ctx, `SELECT EXISTS (SELECT 1 FROM users WHERE username=$1)`, name).Scan(&exists); err != nil || exists {
		return err
	}
	raw, err := os.ReadFile(file)
	if err != nil {
		return err
	}
	pw := strings.TrimRight(string(raw), "\r\n")
	if err := auth.CheckPasswordPolicy(pw); err != nil {
		return errors.Join(fmt.Errorf("password file for %s", name), err)
	}
	hash, err := auth.HashPassword(pw)
	if err != nil {
		return err
	}
	if _, err = st.Exec(ctx, `INSERT INTO users(username,password_hash,role) VALUES ($1,$2,$3) ON CONFLICT DO NOTHING`, name, hash, role); err != nil {
		return err
	}
	return store.AddAudit(ctx, st, store.Audit{Actor: "system", Role: "system", Action: "user.create", Target: "user/" + name, Outcome: "success", Detail: "role " + role + ", at start-up"})
}
