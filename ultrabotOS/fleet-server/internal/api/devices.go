package api

import (
	"net/http"
	"regexp"
	"slices"
	"strings"
	"time"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/auth"
	"ultrabotos/fleet-server/internal/command"
	"ultrabotos/fleet-server/internal/fleet"
	"ultrabotos/fleet-server/internal/store"
)

var groupRE = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{0,31}$`)

func (a *API) listDevices(w http.ResponseWriter, r *request) error {
	ds, err := store.ListDevices(r.Context(), a.Store)
	if err != nil {
		return err
	}
	return items(w, ds)
}

func (a *API) device(r *request) (*store.Device, error) {
	id := r.PathValue("id")
	if !fleet.ValidDeviceID(id) {
		return nil, apierr.NotFound("device")
	}
	d, err := store.GetDevice(r.Context(), a.Store, id)
	if err == nil && d == nil {
		err = apierr.NotFound("device")
	}
	return d, err
}

func (a *API) getDevice(w http.ResponseWriter, r *request) error {
	d, err := a.device(r)
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, d)
}

func (a *API) groupExists(r *request, name string) error {
	var ok bool
	if err := a.Store.QueryRow(r.Context(), `SELECT EXISTS (SELECT 1 FROM device_groups WHERE name=$1)`, store.Clean(name, 64)).Scan(&ok); err != nil {
		return err
	}
	if !ok {
		return apierr.Field("group %q does not exist", store.Clean(name, 64))
	}
	return nil
}

func (a *API) updateDevice(w http.ResponseWriter, r *request) error {
	d, err := a.device(r)
	if err != nil {
		return err
	}
	var in struct {
		DisplayName *string `json:"display_name"`
		Group       *string `json:"group"`           // "" removes the device from its group
		Reserve     *string `json:"reserved_reason"` // "" ends the reservation
	}
	if err := decode(r, &in, false); err != nil {
		return err
	}
	if in.DisplayName == nil && in.Group == nil && in.Reserve == nil {
		return apierr.Field("nothing to change")
	}
	var name *string
	if in.DisplayName != nil {
		v := strings.TrimSpace(*in.DisplayName)
		if v == "" || len(v) > 64 || v != store.Clean(v, 64) || strings.ContainsAny(v, "\n\t") {
			return apierr.Field("display_name must have 1 to 64 printable characters")
		}
		name, r.detail = &v, "display_name "+v
	}
	if in.Group != nil {
		if *in.Group != "" {
			if err := a.groupExists(r, *in.Group); err != nil {
				return err
			}
		}
		r.detail = strings.TrimSpace(r.detail + " group " + *in.Group)
	}
	if in.Reserve != nil {
		v := strings.TrimSpace(*in.Reserve)
		if len(v) > 200 || v != store.Clean(v, 200) || strings.ContainsAny(v, "\n\t") {
			return apierr.Field("reserved_reason must have at most 200 printable characters")
		}
		if in.Reserve = &v; v == "" {
			r.detail = strings.TrimSpace(r.detail + " reservation ended")
		} else {
			r.detail = strings.TrimSpace(r.detail + " reserved: " + v)
		}
	}
	// Only the given fields: another change may be on its way at the same time.
	if _, err := a.Store.Exec(r.Context(), `UPDATE devices SET display_name=COALESCE($2,display_name),
		group_name=CASE WHEN $3::text IS NULL THEN group_name ELSE NULLIF($3,'') END,
		reserved_reason=COALESCE($4,reserved_reason), reserved_by=CASE WHEN $4::text IS NULL THEN reserved_by WHEN $4='' THEN '' ELSE $5 END,
		reserved_at=CASE WHEN $4::text IS NULL THEN reserved_at WHEN $4='' THEN NULL ELSE COALESCE(reserved_at,now()) END
		WHERE id=$1`, d.ID, name, in.Group, in.Reserve, r.user.username); err != nil {
		return err
	}
	a.Hub.PublishDevice(r.Context(), d.ID)
	return a.getDevice(w, r)
}

func (a *API) revokeDevice(w http.ResponseWriter, r *request) error {
	d, err := a.device(r)
	if err != nil {
		return err
	}
	if d.RevokedAt != nil {
		return apierr.Conflict("wrong_state", "the device is already revoked")
	}
	if _, err := a.Store.Exec(r.Context(), `UPDATE devices SET revoked_at=now() WHERE id=$1`, d.ID); err != nil {
		return err
	}
	a.Hub.Revoked(d.ID)
	a.Hub.PublishDevice(r.Context(), d.ID)
	return a.getDevice(w, r)
}

func (a *API) telemetry(w http.ResponseWriter, r *request) error {
	d, err := a.device(r)
	if err != nil {
		return err
	}
	span, _, err := queryRange(r, 15*time.Minute)
	if err != nil {
		return err
	}
	ps, err := store.Telemetry(r.Context(), a.Store, d.ID, time.Now().Add(-span), max(span/500, time.Millisecond))
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, map[string]any{"points": ps})
}

func (a *API) events(w http.ResponseWriter, r *request) error {
	p, err := page(r, func(id string) bool { return id == store.Clean(id, 128) }) // the devices choose these ids
	if err != nil {
		return err
	}
	q, err := filter(r, "device", "kind", "severity")
	if err != nil {
		return err
	}
	f := store.EventFilter{Device: q["device"], Kind: q["kind"], Severity: q["severity"], Page: p}
	if f.Severity != "" && !slices.Contains([]string{"info", "warning", "critical"}, f.Severity) {
		return apierr.Field("severity must be info, warning or critical")
	}
	if r.PathValue("id") != "" {
		d, err := a.device(r)
		if err != nil {
			return err
		}
		f.Device = d.ID
	}
	es, err := store.ListEvents(r.Context(), a.Store, f)
	if err != nil {
		return err
	}
	return items(w, es)
}

// serviceTarget checks that the device runs a service of that name and can take a command.
func (a *API) serviceTarget(r *request) (*store.Device, string, error) {
	d, err := a.device(r)
	if err != nil {
		return nil, "", err
	}
	name := r.PathValue("name")
	if !slices.ContainsFunc(d.Services, func(s store.Service) bool { return s.Name == name }) {
		return nil, "", apierr.NotFound("service")
	}
	if d.RevokedAt != nil {
		return nil, "", apierr.Conflict("device_revoked", "the device is revoked")
	}
	return d, name, nil
}

func (a *API) service(op string) handler {
	return func(w http.ResponseWriter, r *request) error {
		d, name, err := a.serviceTarget(r)
		if err != nil {
			return err
		}
		cmd, err := command.Service(d.ID, r.user.username, op, name, commandTTL)
		if err != nil {
			return err
		}
		return a.submit(w, r, cmd)
	}
}

func (a *API) logs(w http.ResponseWriter, r *request) error {
	d, name, err := a.serviceTarget(r)
	if err != nil {
		return err
	}
	in := struct {
		MaxLines int `json:"max_lines"`
	}{100}
	if err := decode(r, &in, true); err != nil {
		return err
	}
	if in.MaxLines < 1 || in.MaxLines > 500 {
		return apierr.Field("max_lines must be between 1 and 500")
	}
	return a.submit(w, r, command.GetLogs(d.ID, r.user.username, name, uint32(in.MaxLines), commandTTL))
}

func (a *API) submit(w http.ResponseWriter, r *request, cmd *store.Command) error {
	if err := a.Hub.Submit(r.Context(), cmd); err != nil {
		return err
	}
	r.detail = "command " + cmd.ID
	return writeJSON(w, http.StatusAccepted, map[string]any{"command": cmd})
}

func (a *API) listCommands(w http.ResponseWriter, r *request) error {
	p, err := page(r, store.ValidID)
	if err != nil {
		return err
	}
	q, err := filter(r, "device", "state")
	if err != nil {
		return err
	}
	cs, err := store.ListCommands(r.Context(), a.Store, store.CommandFilter{Device: q["device"], State: q["state"], Page: p})
	if err != nil {
		return err
	}
	return items(w, cs)
}

func (a *API) getCommand(w http.ResponseWriter, r *request) error {
	if !store.ValidID(r.PathValue("id")) {
		return apierr.NotFound("command")
	}
	c, err := store.GetCommand(r.Context(), a.Store, r.PathValue("id"))
	if err != nil {
		return err
	}
	if c == nil {
		return apierr.NotFound("command")
	}
	return writeJSON(w, http.StatusOK, c)
}

func (a *API) listGroups(w http.ResponseWriter, r *request) error {
	gs, err := store.ListGroups(r.Context(), a.Store)
	if err != nil {
		return err
	}
	return items(w, gs)
}

func (a *API) createGroup(w http.ResponseWriter, r *request) error {
	var in struct {
		Name string `json:"name"`
	}
	if err := decode(r, &in, false); err != nil {
		return err
	}
	r.target = "group/" + store.Clean(in.Name, 64)
	if !groupRE.MatchString(in.Name) {
		return apierr.Field("name must have 1 to 32 of a-z, 0-9 and dash")
	}
	g, err := store.One[store.Group](r.Context(), a.Store, `INSERT INTO device_groups(name,created_by) VALUES ($1,$2) RETURNING *`, in.Name, r.user.username)
	if store.IsUnique(err) {
		return apierr.Conflict("group_exists", "the group exists already")
	}
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusCreated, g)
}

func (a *API) deleteGroup(w http.ResponseWriter, r *request) error {
	tag, err := a.Store.Exec(r.Context(), `DELETE FROM device_groups WHERE name=$1`, store.Clean(r.PathValue("name"), 64))
	if err != nil {
		return err
	}
	if tag.RowsAffected() == 0 {
		return apierr.NotFound("group")
	}
	w.WriteHeader(http.StatusNoContent)
	return nil
}

func (a *API) createToken(w http.ResponseWriter, r *request) error {
	var in struct {
		DeviceID string `json:"device_id"`
		Virtual  *bool  `json:"virtual"`
		Group    string `json:"group"`
		TTLSec   int64  `json:"ttl_s"`
	}
	if err := decode(r, &in, false); err != nil {
		return err
	}
	r.target = "device/" + store.Clean(in.DeviceID, 64)
	if !fleet.ValidDeviceID(in.DeviceID) {
		return apierr.Field("device_id must have 3 to 63 of a-z, 0-9 and dash")
	}
	if in.Virtual == nil {
		return apierr.Field("virtual is required")
	}
	if in.TTLSec == 0 {
		in.TTLSec = 3600
	}
	if in.TTLSec < 1 || in.TTLSec > 7*24*3600 {
		return apierr.Field("ttl_s must be between 1 and 604800")
	}
	var group *string
	if in.Group != "" {
		if err := a.groupExists(r, in.Group); err != nil {
			return err
		}
		group = &in.Group
	}
	token, hash := auth.NewToken("ubet_")
	expires := time.Now().UTC().Add(time.Duration(in.TTLSec) * time.Second).Truncate(time.Millisecond)
	if _, err := a.Store.Exec(r.Context(), `INSERT INTO enrollment_tokens(token_hash,device_id,virtual,group_name,created_by,expires_at) VALUES ($1,$2,$3,$4,$5,$6)`,
		hash, in.DeviceID, *in.Virtual, group, r.user.username, expires); err != nil {
		return err
	}
	r.detail = "expires " + expires.Format(time.RFC3339)
	return writeJSON(w, http.StatusCreated, map[string]any{"token": token, "device_id": in.DeviceID, "virtual": *in.Virtual, "group": group, "expires_at": expires})
}
