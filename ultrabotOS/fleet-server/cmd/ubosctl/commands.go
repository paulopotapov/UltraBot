package main

import (
	"bytes"
	"crypto/ed25519"
	"encoding/base64"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

func (c *cli) keygen(args []string) error {
	fs := c.flags("keygen")
	out := fs.String("out", "", "folder")
	if _, err := parse(fs, args); err != nil {
		return err
	}
	if *out == "" {
		return errUsage
	}
	id, key, pub, err := release.GenerateKey(*out)
	if err != nil {
		return err
	}
	raw, _ := json.Marshal(map[string]string{"key_id": id, "private_key": key, "public_key": pub})
	return c.show(raw, func(w io.Writer) { fmt.Fprintf(w, "key id\t%s\nprivate key\t%s\npublic key\t%s\n", id, key, pub) })
}

func (c *cli) pack(args []string) error {
	fs := c.flags("pack")
	dir, in := fs.String("dir", "", "folder with the release files"), fs.String("manifest-in", "", "manifest without the artifact field")
	key, out := fs.String("key", "", "private key"), fs.String("out", "", "output folder")
	if _, err := parse(fs, args); err != nil {
		return err
	}
	if *dir == "" || *in == "" || *key == "" || *out == "" {
		return errUsage
	}
	manifest, err := os.ReadFile(*in)
	if err != nil {
		return err
	}
	priv, err := release.ReadPrivateKey(*key)
	if err != nil {
		return err
	}
	m, err := release.Pack(*dir, manifest, priv, *out)
	if err != nil {
		return err
	}
	id := release.KeyID(priv.Public().(ed25519.PublicKey))
	raw, _ := json.Marshal(map[string]any{"version": m.Version, "sha256": m.Artifact.SHA256, "size": m.Artifact.Size, "key_id": id, "out": *out})
	return c.show(raw, func(w io.Writer) {
		fmt.Fprintf(w, "version\t%s\nsha256\t%s\nsize\t%d\nkey id\t%s\n", m.Version, m.Artifact.SHA256, m.Artifact.Size, id)
	})
}

func (c *cli) verify(args []string) error {
	fs := c.flags("verify")
	dir := fs.String("dir", "", "folder written by pack")
	keysDir, pub := fs.String("trusted-keys", "", "folder with <key_id>.pub files"), fs.String("pub", "", "one public key")
	if _, err := parse(fs, args); err != nil {
		return err
	}
	if *dir == "" || (*keysDir == "") == (*pub == "") {
		return errUsage
	}
	keys := release.TrustedKeys{}
	if *pub != "" {
		k, err := release.ReadPublicKey(*pub)
		if err != nil {
			return err
		}
		keys[release.KeyID(k)] = k
	} else {
		var err error
		if keys, err = release.LoadTrustedKeys(*keysDir); err != nil {
			return err
		}
	}
	manifest, err := os.ReadFile(filepath.Join(*dir, "manifest.json"))
	if err != nil {
		return err
	}
	text, err := os.ReadFile(filepath.Join(*dir, "manifest.sig"))
	if err != nil {
		return err
	}
	sig, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(text)))
	if err != nil {
		return release.ErrSignature
	}
	id, err := keys.Verify(manifest, sig, "")
	if err != nil {
		return err
	}
	m, err := release.Parse(manifest)
	if err != nil {
		return err
	}
	if err := release.CheckArtifact(filepath.Join(*dir, "artifact.tar.gz"), m); err != nil {
		return err
	}
	raw, _ := json.Marshal(map[string]any{"version": m.Version, "key_id": id, "valid": true})
	return c.show(raw, func(w io.Writer) { fmt.Fprintf(w, "%s is intact, signed by %s\n", m.Version, id) })
}

func (c *cli) login(args []string) error {
	fs := c.flags("login")
	user, file := fs.String("username", "", "user name"), fs.String("password-file", "", "file with the password")
	if _, err := parse(fs, args); err != nil {
		return err
	}
	if *user == "" {
		return errUsage
	}
	var raw []byte
	var err error
	if *file != "" {
		raw, err = os.ReadFile(*file)
	} else {
		fmt.Fprintln(c.err, "reading the password from standard input")
		raw, err = io.ReadAll(io.LimitReader(c.in, 4096))
	}
	if err != nil {
		return err
	}
	body, _ := json.Marshal(map[string]string{"username": *user, "password": strings.TrimRight(string(raw), "\r\n")})
	res, err := c.send("POST", "/auth/token", "application/json", bytes.NewReader(body), false)
	if err != nil {
		return err
	}
	defer res.Body.Close()
	var t struct {
		Token     string    `json:"token"`
		Username  string    `json:"username"`
		Role      string    `json:"role"`
		ExpiresAt time.Time `json:"expires_at"`
	}
	if err := json.NewDecoder(res.Body).Decode(&t); err != nil {
		return err
	}
	if err := writeSecret(c.tokenFile, t.Token+"\n"); err != nil {
		return err
	}
	// The token itself is never printed.
	info, _ := json.Marshal(map[string]any{"username": t.Username, "role": t.Role, "expires_at": t.ExpiresAt, "token_file": c.tokenFile})
	return c.show(info, func(w io.Writer) {
		fmt.Fprintf(w, "signed in as %s (%s) until %s\n", t.Username, t.Role, t.ExpiresAt.Format(time.RFC3339))
	})
}

func (c *cli) logout(args []string) error {
	if _, err := parse(c.flags("logout"), args); err != nil {
		return err
	}
	if _, err := c.call("POST", "/auth/logout", nil, nil); err != nil {
		return err
	}
	return os.Remove(c.tokenFile)
}

// post runs an action without a body on one object: POST /<collection>/<id>/<action>.
func (c *cli) post(args []string, name, collection, action string) error {
	pos, err := parse(c.flags(name), args, "ID")
	if err != nil {
		return err
	}
	raw, err := c.call("POST", "/"+collection+"/"+esc(pos[0])+"/"+action, nil, nil)
	if err != nil {
		return err
	}
	return c.show(raw, func(w io.Writer) { fmt.Fprintln(w, name+": done") })
}

func (c *cli) devices(args []string) error {
	fs := c.flags("devices")
	if err := fs.Parse(args); err != nil {
		return errUsage
	}
	if fs.NArg() > 0 {
		pos, err := parse(fs, args, "ID")
		if err != nil {
			return err
		}
		var d store.Device
		raw, err := c.call("GET", "/devices/"+esc(pos[0]), nil, &d)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) {
			fmt.Fprintf(w, "id\t%s\nstatus\t%s\nhealth\t%s\nversion\t%s\nprevious\t%s\nagent\t%s\nlast seen\t%s\nrtt ms\t%s\nvirtual\t%t\n", d.ID, d.Status, d.Health,
				orDash(d.CurrentVersion), orDash(d.PreviousVersion), d.AgentVersion, deref(d.LastSeenAt), deref(d.RttMs), d.Virtual)
			if d.ReservedAt != nil {
				fmt.Fprintf(w, "reserved\tby %s: %s\n", d.ReservedBy, d.ReservedReason)
			}
			for _, s := range d.Services {
				fmt.Fprintf(w, "service %s\t%s, %d restarts %s\n", s.Name, s.State, s.Restarts, s.Detail)
			}
		})
	}
	var l struct{ Items []store.Device }
	raw, err := c.call("GET", "/devices", nil, &l)
	if err != nil {
		return err
	}
	return c.show(raw, func(w io.Writer) {
		fmt.Fprintln(w, "ID\tSTATUS\tHEALTH\tVERSION\tGROUP\tRTT_MS\tRESERVED")
		for _, d := range l.Items {
			fmt.Fprintf(w, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", d.ID, d.Status, d.Health, orDash(d.CurrentVersion), deref(d.GroupName), deref(d.RttMs), orDash(d.ReservedReason))
		}
	})
}

func (c *cli) reserve(sub string, args []string) error {
	fs := c.flags("device " + sub)
	reason := ""
	if sub == "reserve" {
		fs.StringVar(&reason, "reason", "", "why the device takes no new release")
	}
	pos, err := parse(fs, args, "ID")
	if err != nil {
		return err
	}
	if sub == "reserve" && strings.TrimSpace(reason) == "" {
		return errors.New("--reason is required")
	}
	raw, err := c.call("PATCH", "/devices/"+esc(pos[0]), map[string]string{"reserved_reason": reason}, nil)
	if err != nil {
		return err
	}
	return c.show(raw, func(w io.Writer) {
		fmt.Fprintln(w, pos[0]+" is "+map[string]string{"reserve": "reserved", "unreserve": "no longer reserved"}[sub])
	})
}

func (c *cli) events(args []string) error {
	fs := c.flags("events")
	device, kind, limit := fs.String("device", "", "device id"), fs.String("kind", "", "event kind"), fs.Int("limit", 50, "number of events")
	if _, err := parse(fs, args); err != nil {
		return err
	}
	q := url.Values{"device": {*device}, "kind": {*kind}, "limit": {strconv.Itoa(*limit)}}
	var l struct{ Items []store.Event }
	raw, err := c.call("GET", "/events?"+q.Encode(), nil, &l)
	if err != nil {
		return err
	}
	return c.show(raw, func(w io.Writer) {
		fmt.Fprintln(w, "AT\tDEVICE\tSEVERITY\tKIND\tSERVICE\tMESSAGE")
		for _, e := range l.Items {
			fmt.Fprintf(w, "%s\t%s\t%s\t%s\t%s\t%s\n", e.At.Format(time.RFC3339Nano), deref(e.DeviceID), e.Severity, e.Kind, orDash(e.Service), e.Message)
		}
	})
}

func (c *cli) alerts(args []string) error {
	if _, err := parse(c.flags("alerts"), args); err != nil {
		return err
	}
	var l struct {
		Items []struct {
			Rule, Severity, Message string
			Since                   time.Time
		}
	}
	raw, err := c.call("GET", "/alerts", nil, &l)
	if err != nil {
		return err
	}
	return c.show(raw, func(w io.Writer) {
		if len(l.Items) == 0 {
			fmt.Fprintln(w, "no alert is firing")
		}
		for _, a := range l.Items {
			fmt.Fprintf(w, "%s\t%s\t%s\t%s\n", a.Since.Format(time.RFC3339), a.Severity, a.Rule, a.Message)
		}
	})
}

func (c *cli) tokenCreate(args []string) error {
	fs := c.flags("token create")
	device, group := fs.String("device", "", "device id"), fs.String("group", "", "group")
	virtual, ttl := fs.Bool("virtual", true, "the device is virtual"), fs.Duration("ttl", time.Hour, "validity")
	out := fs.String("out", "", "write the token to this file with mode 0600 instead of printing it")
	if _, err := parse(fs, args); err != nil {
		return err
	}
	if *device == "" {
		return errUsage
	}
	var t struct {
		Token     string    `json:"token"`
		ExpiresAt time.Time `json:"expires_at"`
	}
	raw, err := c.call("POST", "/enrollment-tokens", map[string]any{"device_id": *device, "virtual": *virtual, "group": *group, "ttl_s": int64(ttl.Seconds())}, &t)
	if err != nil {
		return err
	}
	if *out != "" {
		if err := writeSecret(*out, t.Token+"\n"); err != nil {
			return err
		}
		fmt.Fprintf(c.out, "token for %s written to %s, valid until %s\n", *device, *out, t.ExpiresAt.Format(time.RFC3339))
		return nil
	}
	return c.show(raw, func(w io.Writer) { fmt.Fprintln(w, t.Token) })
}

func (c *cli) release(sub string, args []string) error {
	fs := c.flags("release " + sub)
	switch sub {
	case "list":
		if _, err := parse(fs, args); err != nil {
			return err
		}
		var l struct{ Items []store.Release }
		raw, err := c.call("GET", "/releases", nil, &l)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) {
			fmt.Fprintln(w, "VERSION\tSTATUS\tSIGNATURE\tSIZE\tUPLOADED\tNOTES")
			for _, r := range l.Items {
				sig := "valid"
				if !r.SignatureValid {
					sig = "INVALID"
				}
				fmt.Fprintf(w, "%s\t%s\t%s\t%d\t%s\t%s\n", r.Version, r.Status, sig, r.Size, r.UploadedAt.Format(time.RFC3339), r.Notes)
			}
		})
	case "show":
		pos, err := parse(fs, args, "VERSION")
		if err != nil {
			return err
		}
		raw, err := c.call("GET", "/releases/"+esc(pos[0]), nil, nil)
		if err != nil {
			return err
		}
		var pretty bytes.Buffer
		if err := json.Indent(&pretty, raw, "", "  "); err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) { fmt.Fprintln(w, strings.TrimSpace(pretty.String())) })
	case "upload":
		dir, key := fs.String("dir", "", "folder written by pack"), fs.String("key-id", "", "key that signed the release, for a clearer refusal")
		if _, err := parse(fs, args); err != nil {
			return err
		}
		if *dir == "" {
			return errUsage
		}
		return c.upload(*dir, *key)
	case "verify":
		pos, err := parse(fs, args, "VERSION")
		if err != nil {
			return err
		}
		var v struct {
			SignatureValid bool `json:"signature_valid"`
			ChecksumValid  bool `json:"checksum_valid"`
			ManifestValid  bool `json:"manifest_valid"`
			Message        string
		}
		raw, err := c.call("POST", "/releases/"+esc(pos[0])+"/verify", nil, &v)
		if err != nil {
			return err
		}
		if err := c.show(raw, func(w io.Writer) { fmt.Fprintln(w, v.Message) }); err != nil {
			return err
		}
		if !v.SignatureValid || !v.ChecksumValid || !v.ManifestValid {
			return errors.New("the stored release is not intact")
		}
		return nil
	case "quarantine":
		reason := fs.String("reason", "", "reason")
		pos, err := parse(fs, args, "VERSION")
		if err != nil {
			return err
		}
		raw, err := c.call("POST", "/releases/"+esc(pos[0])+"/quarantine", map[string]string{"reason": *reason}, nil)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) { fmt.Fprintln(w, pos[0]+" is quarantined") })
	case "release":
		return c.post(args, "release release", "releases", "release")
	}
	return errUsage
}

func (c *cli) upload(dir, keyID string) error {
	pr, pw := io.Pipe()
	mw := multipart.NewWriter(pw)
	go func() {
		err := func() error {
			if keyID != "" {
				if err := mw.WriteField("key_id", keyID); err != nil {
					return err
				}
			}
			for _, p := range [][2]string{{"manifest", "manifest.json"}, {"signature", "manifest.sig"}, {"artifact", "artifact.tar.gz"}} {
				f, err := os.Open(filepath.Join(dir, p[1]))
				if err != nil {
					return err
				}
				w, err := mw.CreateFormFile(p[0], p[1])
				if err == nil {
					_, err = io.Copy(w, f)
				}
				f.Close()
				if err != nil {
					return err
				}
			}
			return mw.Close()
		}()
		pw.CloseWithError(err)
	}()
	res, err := c.send("POST", "/releases", mw.FormDataContentType(), pr, true)
	pr.Close()
	if err != nil {
		return err
	}
	defer res.Body.Close()
	raw, err := io.ReadAll(res.Body)
	if err != nil {
		return err
	}
	var r store.Release
	if err := json.Unmarshal(raw, &r); err != nil {
		return err
	}
	return c.show(raw, func(w io.Writer) { fmt.Fprintf(w, "uploaded %s, sha256 %s\n", r.Version, r.SHA256) })
}

type list []string

func (l *list) String() string { return strings.Join(*l, ",") }
func (l *list) Set(v string) error {
	*l = append(*l, strings.Split(v, ",")...)
	return nil
}

func (c *cli) deploy(args []string) error {
	fs := c.flags("deploy")
	var devices list
	fs.Var(&devices, "device", "device id, may be repeated")
	group, all := fs.String("group", "", "group"), fs.Bool("all", false, "every enrolled device")
	strategy := fs.String("strategy", "canary", "canary or rolling")
	canary, conc := fs.Int("canary", 1, "devices in the first wave"), fs.Int("concurrency", 2, "devices at a time")
	maxFail, retries := fs.Int("max-failures", 0, "tolerated failures"), fs.Int("max-retries", 0, "retries for each device")
	health, soak := fs.Duration("health-timeout", 30*time.Second, "time to become healthy"), fs.Duration("soak", 5*time.Second, "healthy time before the next wave")
	offline, at := fs.Duration("offline-wait", time.Minute, "how long to wait for an offline device"), fs.String("at", "", "start time, RFC 3339")
	force, wait := fs.Bool("force", false, "also deploy to devices that already run this version"), fs.Bool("wait", false, "wait for the end")
	pos, err := parse(fs, args, "VERSION")
	if err != nil {
		return err
	}
	body := map[string]any{"version": pos[0], "strategy": *strategy, "canary_count": *canary, "concurrency": *conc, "max_failures": *maxFail, "max_retries": *retries,
		"health_timeout_ms": health.Milliseconds(), "soak_ms": soak.Milliseconds(), "offline_wait_ms": offline.Milliseconds(), "force": *force}
	if len(devices) > 0 {
		body["device_ids"] = devices
	}
	if *group != "" {
		body["group"] = *group
	}
	if *all {
		body["all"] = true
	}
	if *at != "" {
		body["scheduled_at"] = *at
	}
	var d store.Deployment
	raw, err := c.call("POST", "/deployments", body, &d)
	if err != nil {
		return err
	}
	if *wait {
		return c.waitDeployment(d.ID, "succeeded")
	}
	return c.show(raw, func(w io.Writer) { printDeployment(w, &d) })
}

func printDeployment(w io.Writer, d *store.Deployment) {
	fmt.Fprintf(w, "deployment\t%s\nversion\t%s\nstate\t%s\nreason\t%s\n", d.ID, d.Version, d.State, orDash(d.StateReason))
	for _, t := range d.Targets {
		fmt.Fprintf(w, "wave %d %s\t%s %s\n", t.Wave, t.DeviceID, t.State, t.Message)
	}
}

// waitDeployment fails when the deployment ends in another state than wanted.
func (c *cli) waitDeployment(id, want string) error {
	var d store.Deployment
	var raw json.RawMessage
	if err := c.poll(func() (bool, error) {
		d = store.Deployment{}
		var err error
		raw, err = c.call("GET", "/deployments/"+esc(id), nil, &d)
		return err == nil && d.Finished(), err
	}); err != nil {
		return err
	}
	if err := c.show(raw, func(w io.Writer) { printDeployment(w, &d) }); err != nil {
		return err
	}
	if d.State != want {
		return fmt.Errorf("deployment %s: %s", d.State, d.StateReason)
	}
	return nil
}

func (c *cli) deployment(sub string, args []string) error {
	switch sub {
	case "list":
		if _, err := parse(c.flags("deployment list"), args); err != nil {
			return err
		}
		var l struct{ Items []store.Deployment }
		raw, err := c.call("GET", "/deployments", nil, &l)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) {
			fmt.Fprintln(w, "ID\tVERSION\tSTATE\tTARGETS\tCREATED\tREASON")
			for _, d := range l.Items {
				fmt.Fprintf(w, "%s\t%s\t%s\t%d\t%s\t%s\n", d.ID, d.Version, d.State, len(d.Targets), d.CreatedAt.Format(time.RFC3339), orDash(d.StateReason))
			}
		})
	case "show", "wait":
		pos, err := parse(c.flags("deployment "+sub), args, "ID")
		if err != nil {
			return err
		}
		if sub == "wait" {
			return c.waitDeployment(pos[0], "succeeded")
		}
		var d store.Deployment
		raw, err := c.call("GET", "/deployments/"+esc(pos[0]), nil, &d)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) { printDeployment(w, &d) })
	case "pause", "resume", "cancel", "retry":
		return c.post(args, "deployment "+sub, "deployments", sub)
	}
	return errUsage
}

func (c *cli) rollback(args []string) error {
	fs := c.flags("rollback")
	wait := fs.Bool("wait", false, "wait for the end")
	pos, err := parse(fs, args, "DEPLOYMENT")
	if err != nil {
		return err
	}
	var d store.Deployment
	raw, err := c.call("POST", "/deployments/"+esc(pos[0])+"/rollback", nil, &d)
	if err != nil {
		return err
	}
	if *wait {
		return c.waitDeployment(d.ID, "rolled_back")
	}
	return c.show(raw, func(w io.Writer) { printDeployment(w, &d) })
}

func (c *cli) service(op string, args []string) error {
	switch op {
	case "start", "stop", "restart", "logs":
	default:
		return errUsage
	}
	fs := c.flags("service " + op)
	n, wait := fs.Int("lines", 100, "log lines"), fs.Bool("wait", false, "wait for the result")
	pos, err := parse(fs, args, "DEVICE", "SERVICE")
	if err != nil {
		return err
	}
	var body any
	if op == "logs" {
		body, *wait = map[string]int{"max_lines": *n}, true
	}
	var res struct{ Command store.Command }
	raw, err := c.call("POST", "/devices/"+esc(pos[0])+"/services/"+esc(pos[1])+"/"+op, body, &res)
	if err != nil {
		return err
	}
	cmd := res.Command
	if *wait {
		if err := c.poll(func() (bool, error) {
			cmd = store.Command{}
			raw, err = c.call("GET", "/commands/"+esc(res.Command.ID), nil, &cmd)
			return err == nil && cmd.Finished(), err
		}); err != nil {
			return err
		}
	}
	if err := c.show(raw, func(w io.Writer) {
		if op == "logs" && cmd.State == "succeeded" {
			for _, l := range cmd.LogLines {
				fmt.Fprintln(w, l)
			}
			return
		}
		fmt.Fprintf(w, "command %s: %s %s\n", cmd.ID, cmd.State, cmd.Message)
	}); err != nil {
		return err
	}
	if *wait && cmd.State != "succeeded" {
		return fmt.Errorf("command %s: %s", cmd.State, cmd.Message)
	}
	return nil
}

func printExperiment(w io.Writer, x *store.Experiment) {
	pct := "-"
	if x.AvailabilityPct != nil {
		pct = fmt.Sprintf("%.1f", *x.AvailabilityPct)
	}
	fmt.Fprintf(w, "experiment\t%s\nkind\t%s\ndevice\t%s\nstate\t%s\nexpected\t%s\noutcome\t%s\ndetection ms\t%s\nrecovery ms\t%s\navailability %%\t%s\nevidence\t%d events\n",
		x.ID, x.Kind, orDash(x.Device()), x.State, x.Expected, orDash(x.Outcome), deref(x.DetectionMs), deref(x.RecoveryMs), pct, len(x.Evidence))
}

func (c *cli) experiment(sub string, args []string) error {
	fs := c.flags("experiment " + sub)
	switch sub {
	case "run":
		device, svc := fs.String("device", "", "virtual device"), fs.String("service", "", "service, for process_kill and process_hang")
		duration, magnitude := fs.Duration("duration", 0, "duration of the fault"), fs.Int("magnitude", 0, "ms, percent or MiB")
		wait := fs.Bool("wait", false, "wait for the result")
		pos, err := parse(fs, args, "KIND")
		if err != nil {
			return err
		}
		var x store.Experiment
		raw, err := c.call("POST", "/experiments", map[string]any{"kind": pos[0], "device_id": *device, "service": *svc,
			"duration_ms": duration.Milliseconds(), "magnitude": *magnitude}, &x)
		if err != nil {
			return err
		}
		if *wait {
			if err := c.poll(func() (bool, error) {
				id := x.ID
				next := store.Experiment{}
				r, err := c.call("GET", "/experiments/"+esc(id), nil, &next)
				if err != nil {
					return false, err
				}
				x, raw = next, r
				return x.State != "running", nil
			}); err != nil {
				return err
			}
		}
		if err := c.show(raw, func(w io.Writer) { printExperiment(w, &x) }); err != nil {
			return err
		}
		if *wait && x.State != "passed" {
			return fmt.Errorf("experiment %s: %s", x.State, x.Outcome)
		}
		return nil
	case "list":
		if _, err := parse(fs, args); err != nil {
			return err
		}
		var l struct{ Items []store.Experiment }
		raw, err := c.call("GET", "/experiments", nil, &l)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) {
			fmt.Fprintln(w, "ID\tKIND\tDEVICE\tSTATE\tDETECT_MS\tRECOVER_MS\tOUTCOME")
			for _, x := range l.Items {
				fmt.Fprintf(w, "%s\t%s\t%s\t%s\t%s\t%s\t%s\n", x.ID, x.Kind, orDash(x.Device()), x.State, deref(x.DetectionMs), deref(x.RecoveryMs), x.Outcome)
			}
		})
	case "show":
		pos, err := parse(fs, args, "ID")
		if err != nil {
			return err
		}
		var x store.Experiment
		raw, err := c.call("GET", "/experiments/"+esc(pos[0]), nil, &x)
		if err != nil {
			return err
		}
		return c.show(raw, func(w io.Writer) { printExperiment(w, &x) })
	case "abort":
		return c.post(args, "experiment abort", "experiments", "abort")
	case "summary":
		if _, err := parse(fs, args); err != nil {
			return err
		}
		type q struct {
			P50 *float64 `json:"p50_ms"`
			P95 *float64 `json:"p95_ms"`
		}
		var s struct {
			Kinds []struct {
				Kind                 string
				Runs, Passed, Failed int
				Detection, Recovery  q
			}
		}
		raw, err := c.call("GET", "/experiments/summary", nil, &s)
		if err != nil {
			return err
		}
		f := func(v *float64) string {
			if v == nil {
				return "-"
			}
			return fmt.Sprintf("%.0f", *v)
		}
		return c.show(raw, func(w io.Writer) {
			fmt.Fprintln(w, "KIND\tRUNS\tPASSED\tFAILED\tDETECT_P50\tDETECT_P95\tRECOVER_P50\tRECOVER_P95")
			for _, k := range s.Kinds {
				fmt.Fprintf(w, "%s\t%d\t%d\t%d\t%s\t%s\t%s\t%s\n", k.Kind, k.Runs, k.Passed, k.Failed, f(k.Detection.P50), f(k.Detection.P95), f(k.Recovery.P50), f(k.Recovery.P95))
			}
		})
	}
	return errUsage
}

func (c *cli) report(args []string) error {
	fs := c.flags("report")
	format, out := fs.String("format", "csv", "csv or json"), fs.String("out", "", "file, otherwise standard output")
	pos, err := parse(fs, args, "NAME")
	if err != nil {
		return err
	}
	res, err := c.send("GET", "/reports/"+esc(pos[0])+"?format="+url.QueryEscape(*format), "", nil, true)
	if err != nil {
		return err
	}
	defer res.Body.Close()
	if res.Header.Get("X-Report-Truncated") != "" {
		fmt.Fprintln(c.err, "ubosctl: the report is cut, its oldest rows are missing")
	}
	if *out == "" {
		_, err = io.Copy(c.out, res.Body)
		return err
	}
	raw, err := io.ReadAll(res.Body)
	if err != nil {
		return err
	}
	return os.WriteFile(*out, raw, 0o600)
}
