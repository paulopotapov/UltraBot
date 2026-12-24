package api

import (
	"fmt"
	"net/http"
	"path"
	"time"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/deploy"
	"ultrabotos/fleet-server/internal/lab"
	"ultrabotos/fleet-server/internal/store"
)

func (a *API) listDeployments(w http.ResponseWriter, r *request) error {
	p, err := page(r, store.ValidID)
	if err != nil {
		return err
	}
	q, err := filter(r, "state")
	if err != nil {
		return err
	}
	ds, err := store.ListDeployments(r.Context(), a.Store, q["state"], p)
	if err != nil {
		return err
	}
	return items(w, ds)
}

func (a *API) getDeployment(w http.ResponseWriter, r *request) error {
	d, err := store.GetDeployment(r.Context(), a.Store, r.PathValue("id"))
	if err != nil {
		return err
	}
	if d == nil {
		return apierr.NotFound("deployment")
	}
	return writeJSON(w, http.StatusOK, d)
}

func (a *API) createDeployment(w http.ResponseWriter, r *request) error {
	var in deploy.Request
	if err := decode(r, &in, false); err != nil {
		return err
	}
	r.detail = "version " + store.Clean(in.Version, 32)
	d, err := a.Deploy.Create(r.Context(), in, r.user.username)
	if err != nil {
		return err
	}
	r.target = "deployment/" + d.ID
	r.detail += fmt.Sprintf(", %d devices, %s, %s", len(d.Targets), d.Strategy, d.State)
	return writeJSON(w, http.StatusCreated, d)
}

func (a *API) actDeployment(w http.ResponseWriter, r *request) error {
	ctx, id, by := r.Context(), r.PathValue("id"), r.user.username
	var d *store.Deployment
	var err error
	switch path.Base(r.URL.Path) {
	case "cancel":
		d, err = a.Deploy.Cancel(ctx, id, by)
	case "pause":
		d, err = a.Deploy.Pause(ctx, id, by)
	case "resume":
		d, err = a.Deploy.Resume(ctx, id)
	case "rollback":
		d, err = a.Deploy.Rollback(ctx, id, by)
	case "retry":
		d, err = a.Deploy.Retry(ctx, id)
	}
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, d)
}

func (a *API) listExperiments(w http.ResponseWriter, r *request) error {
	p, err := page(r, store.ValidID)
	if err != nil {
		return err
	}
	q, err := filter(r, "device", "kind")
	if err != nil {
		return err
	}
	xs, err := store.ListExperiments(r.Context(), a.Store, q["device"], q["kind"], p)
	if err != nil {
		return err
	}
	return items(w, xs)
}

func (a *API) getExperiment(w http.ResponseWriter, r *request) error {
	x, err := store.GetExperiment(r.Context(), a.Store, r.PathValue("id"))
	if err != nil {
		return err
	}
	if x == nil {
		return apierr.NotFound("experiment")
	}
	return writeJSON(w, http.StatusOK, x)
}

func (a *API) createExperiment(w http.ResponseWriter, r *request) error {
	var in lab.Request
	if err := decode(r, &in, false); err != nil {
		return err
	}
	r.detail = store.Clean(in.Kind, 32) + " on " + store.Clean(in.DeviceID, 64)
	x, err := a.Lab.Create(r.Context(), in, r.user.username)
	if err != nil {
		return err
	}
	r.target = "experiment/" + x.ID
	return writeJSON(w, http.StatusCreated, x)
}

func (a *API) abortExperiment(w http.ResponseWriter, r *request) error {
	x, err := a.Lab.Abort(r.Context(), r.PathValue("id"), r.user.username)
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, x)
}

func (a *API) listAlerts(w http.ResponseWriter, r *request) error { return items(w, a.Alerts.Firing()) }

func (a *API) listAudit(w http.ResponseWriter, r *request) error {
	r.noAudit = true // reading is routine; only a refusal is recorded
	p, err := page(r, validNumber)
	if err != nil {
		return err
	}
	q, err := filter(r, "actor", "action")
	if err != nil {
		return err
	}
	as, err := store.ListAudit(r.Context(), a.Store, q["actor"], q["action"], p)
	if err != nil {
		return err
	}
	return items(w, as)
}

func (a *API) stream(w http.ResponseWriter, r *request) error {
	msgs, cancel := a.Bus.Subscribe()
	defer cancel()
	rc := http.NewResponseController(w)
	if err := rc.SetWriteDeadline(time.Now().Add(10 * time.Second)); err != nil {
		return err
	}
	w.Header().Set("Content-Type", "text/event-stream")
	w.Header().Set("X-Accel-Buffering", "no")
	w.WriteHeader(http.StatusOK)
	write := func(s string) bool {
		rc.SetWriteDeadline(time.Now().Add(10 * time.Second))
		_, err := w.Write([]byte(s))
		return err == nil && rc.Flush() == nil
	}
	if !write("retry: 2000\n: connected\n\n") {
		return nil
	}
	beat := time.NewTicker(15 * time.Second)
	defer beat.Stop()
	for {
		select {
		case <-r.Context().Done():
			return nil
		case <-a.Closing:
			return nil
		case m, ok := <-msgs:
			if !ok || !write("event: "+m.Type+"\ndata: "+string(m.Data)+"\n\n") {
				return nil
			}
		case <-beat.C:
			// A long stream must not outlive its session.
			if s, err := a.session(r.Request); err != nil || s.role != r.user.role || !write(": keep-alive\n\n") {
				return nil
			}
		}
	}
}
