package api

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"os"
	"reflect"
	"slices"
	"strings"
	"time"

	"ultrabotos/fleet-server/internal/apierr"
	"ultrabotos/fleet-server/internal/fleet"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

func (a *API) listReleases(w http.ResponseWriter, r *request) error {
	rs, err := store.ListReleases(r.Context(), a.Store)
	if err != nil {
		return err
	}
	return items(w, rs)
}

func (a *API) release(r *request, version string) (*store.Release, error) {
	if !release.ValidVersion(version) {
		return nil, apierr.NotFound("release")
	}
	rel, err := store.GetRelease(r.Context(), a.Store, version)
	if err == nil && rel == nil {
		err = apierr.NotFound("release " + version)
	}
	return rel, err
}

func (a *API) getRelease(w http.ResponseWriter, r *request) error {
	rel, err := a.release(r, r.PathValue("version"))
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusOK, rel)
}

// uploadRelease streams the artifact to a temporary file and publishes it only after every check has passed.
func (a *API) uploadRelease(w http.ResponseWriter, r *request) error {
	mr, err := r.MultipartReader()
	if err != nil {
		return apierr.Bad("multipart/form-data is required")
	}
	r.target = "release"
	var manifest, sig, keyID []byte
	tmp, err := os.CreateTemp(a.ArtifactsDir, "upload-*")
	if err != nil {
		return err
	}
	defer os.Remove(tmp.Name())
	defer tmp.Close()
	seen := map[string]bool{}
	for {
		part, err := mr.NextPart()
		if err == io.EOF {
			break
		}
		var tooBig *http.MaxBytesError
		if errors.As(err, &tooBig) {
			return err
		}
		if err != nil {
			return apierr.Bad("the multipart body is damaged")
		}
		name := part.FormName()
		if seen[name] {
			return apierr.Bad("part %q is given twice", store.Clean(name, 32))
		}
		seen[name] = true
		small := func() ([]byte, error) {
			b, err := io.ReadAll(io.LimitReader(part, release.MaxManifestBytes+1))
			if err == nil && len(b) > release.MaxManifestBytes {
				err = apierr.New(http.StatusRequestEntityTooLarge, "too_large", "part %s is too large", name)
			}
			return b, err
		}
		switch name {
		case "manifest":
			manifest, err = small()
		case "signature":
			sig, err = small()
		case "key_id":
			keyID, err = small()
		case "artifact":
			_, err = io.Copy(tmp, part)
		default:
			return apierr.Bad("unknown part %q", store.Clean(name, 32))
		}
		if errors.Is(err, io.ErrUnexpectedEOF) {
			return apierr.Bad("the upload ended inside part %q", name)
		}
		if err != nil {
			return err
		}
	}
	for _, name := range []string{"manifest", "signature", "artifact"} {
		if !seen[name] {
			return apierr.Bad("part %q is missing", name)
		}
	}
	refuse := func(code, msg string) error {
		return apierr.New(http.StatusUnprocessableEntity, code, "%s", msg)
	}
	raw, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(sig)))
	if err != nil {
		return refuse("signature_invalid", "the signature is not base64")
	}
	// The signature comes first: nothing in an unsigned manifest is worth reading.
	key, err := a.Keys.Verify(manifest, raw, strings.TrimSpace(string(keyID)))
	if errors.Is(err, release.ErrUnknownKey) {
		return refuse("unknown_key", err.Error())
	}
	if err != nil {
		return refuse("signature_invalid", err.Error())
	}
	m, err := release.Parse(manifest)
	if err != nil {
		return refuse("manifest_invalid", err.Error())
	}
	r.target = "release/" + m.Version
	if err := release.CheckArtifact(tmp.Name(), m); errors.Is(err, release.ErrChecksum) {
		return refuse("checksum_mismatch", err.Error())
	} else if err != nil {
		return refuse("artifact_invalid", err.Error())
	}
	var exists bool
	if err := a.Store.QueryRow(r.Context(), `SELECT EXISTS (SELECT 1 FROM releases WHERE version=$1)`, m.Version).Scan(&exists); err != nil {
		return err
	}
	conflict := apierr.Conflict("version_exists", "release %s exists already; versions are never replaced", m.Version)
	if exists {
		return conflict
	}
	if err := tmp.Sync(); err != nil {
		return err
	}
	if err := os.Rename(tmp.Name(), fleet.ArtifactPath(a.ArtifactsDir, m.Artifact.SHA256)); err != nil {
		return err
	}
	_, err = a.Store.Exec(r.Context(), `INSERT INTO releases(version,name,notes,manifest,signature,key_id,signature_valid,sha256,size,uploaded_by)
		VALUES ($1,$2,$3,$4,$5,$6,true,$7,$8,$9)`, m.Version, m.Name, m.Notes, manifest, raw, key, m.Artifact.SHA256, m.Artifact.Size, r.user.username)
	if store.IsUnique(err) {
		return conflict
	}
	if err != nil {
		return err
	}
	if err := a.Hub.RefreshReleases(r.Context()); err != nil {
		return err
	}
	r.detail = "key " + key + ", sha256 " + m.Artifact.SHA256
	rel, err := a.release(r, m.Version)
	if err != nil {
		return err
	}
	return writeJSON(w, http.StatusCreated, rel)
}

func (a *API) verifyRelease(w http.ResponseWriter, r *request) error {
	rel, err := a.release(r, r.PathValue("version"))
	if err != nil {
		return err
	}
	v, err := a.shared(rel.Version, func() (any, error) {
		// The others wait for this result even when the first caller has gone away.
		return a.verify(context.WithoutCancel(r.Context()), rel.Version)
	})
	if ae, ok := apierr.As(err); ok && ae.Status == http.StatusTooManyRequests {
		w.Header().Set("Retry-After", "5")
	}
	if err != nil {
		return err
	}
	result := v.(verification)
	r.detail = result.Message
	return writeJSON(w, http.StatusOK, result)
}

// shared bounds the verification, which reads a whole artifact and is open to every viewer: callers share one run per
// release, and few run at once.
func (a *API) shared(version string, run func() (any, error)) (any, error) {
	v, err, _ := a.verifying.Do(version, func() (any, error) {
		select {
		case a.verifySlots <- struct{}{}:
			defer func() { <-a.verifySlots }()
			return run()
		default:
			return nil, apierr.New(http.StatusTooManyRequests, "rate_limited", "other releases are being verified, try again in a moment")
		}
	})
	return v, err
}

type verification struct {
	Version        string    `json:"version"`
	SignatureValid bool      `json:"signature_valid"`
	ManifestValid  bool      `json:"manifest_valid"`
	ChecksumValid  bool      `json:"checksum_valid"`
	KeyID          string    `json:"key_id"`
	VerifiedAt     time.Time `json:"verified_at"`
	Message        string    `json:"message"`
}

func (a *API) verify(ctx context.Context, version string) (any, error) {
	manifest, sig, keyID, err := store.ReleaseBytes(ctx, a.Store, version)
	if err != nil {
		return nil, err
	}
	var problems []string
	_, sigErr := a.Keys.Verify(manifest, sig, keyID)
	if sigErr != nil {
		problems = append(problems, sigErr.Error())
	}
	m, manErr := release.Parse(manifest)
	var sumErr error
	if manErr != nil {
		problems = append(problems, manErr.Error())
		sumErr = manErr
	} else if sumErr = release.CheckArtifact(fleet.ArtifactPath(a.ArtifactsDir, m.Artifact.SHA256), m); sumErr != nil {
		if errors.Is(sumErr, os.ErrNotExist) {
			sumErr = errors.New("the stored artifact is missing")
		}
		problems = append(problems, sumErr.Error())
	}
	now := time.Now().UTC()
	if _, err := a.Store.Exec(ctx, `UPDATE releases SET signature_valid=$2, verified_at=$3 WHERE version=$1`, version, sigErr == nil, now); err != nil {
		return nil, err
	}
	a.Deploy.Wake() // a rollout of a release that is no longer valid must pause
	msg := "signature, manifest and artifact are intact"
	if len(problems) > 0 {
		msg = strings.Join(problems, "; ")
	}
	return verification{version, sigErr == nil, manErr == nil, sumErr == nil, keyID, now, msg}, nil
}

func (a *API) quarantine(w http.ResponseWriter, r *request) error {
	var in struct {
		Reason string `json:"reason"`
	}
	if err := decode(r, &in, true); err != nil {
		return err
	}
	rel, err := a.release(r, r.PathValue("version"))
	if err != nil {
		return err
	}
	if rel.Status == "quarantined" {
		return apierr.Conflict("wrong_state", "the release is already quarantined")
	}
	reason := strings.TrimSpace(store.Clean(in.Reason, 500))
	if reason == "" {
		reason = "quarantined by " + r.user.username
	}
	r.detail = reason
	if err := store.QuarantineRelease(r.Context(), a.Store, rel.Version, reason); err != nil {
		return err
	}
	a.Deploy.Wake() // pauses a rollout of it
	return a.getRelease(w, r)
}

func (a *API) unquarantine(w http.ResponseWriter, r *request) error {
	rel, err := a.release(r, r.PathValue("version"))
	if err != nil {
		return err
	}
	if rel.Status != "quarantined" {
		return apierr.Conflict("wrong_state", "the release is not quarantined")
	}
	r.detail = "was: " + rel.QuarantineReason
	if _, err := a.Store.Exec(r.Context(), `UPDATE releases SET status='available', quarantine_reason='' WHERE version=$1`, rel.Version); err != nil {
		return err
	}
	return a.getRelease(w, r)
}

type fieldDiff struct {
	Field string `json:"field"`
	A     any    `json:"a"`
	B     any    `json:"b"`
}

func diff(a, b any, skip ...string) []fieldDiff {
	toMap := func(v any) map[string]any {
		raw, _ := json.Marshal(v)
		m := map[string]any{}
		json.Unmarshal(raw, &m)
		return m
	}
	ma, mb := toMap(a), toMap(b)
	out := []fieldDiff{}
	for k, va := range ma {
		if !slices.Contains(skip, k) && !reflect.DeepEqual(va, mb[k]) {
			out = append(out, fieldDiff{k, va, mb[k]})
		}
	}
	slices.SortFunc(out, func(x, y fieldDiff) int { return strings.Compare(x.Field, y.Field) })
	return out
}

func (a *API) compareReleases(w http.ResponseWriter, r *request) error {
	var ms [2]release.Manifest
	for i, name := range []string{"a", "b"} {
		v := r.URL.Query().Get(name)
		if !release.ValidVersion(v) {
			return apierr.Field("%s must be a version", name)
		}
		rel, err := a.release(r, v)
		if err != nil {
			return err
		}
		if err := json.Unmarshal(rel.Manifest, &ms[i]); err != nil {
			return err
		}
	}
	x, y := &ms[0], &ms[1]
	type changed struct {
		Name   string      `json:"name"`
		Fields []fieldDiff `json:"fields"`
	}
	added, removed, changes := []string{}, []string{}, []changed{}
	for _, s := range y.Services {
		if old := x.Service(s.Name); old == nil {
			added = append(added, s.Name)
		} else if d := diff(old, s, "name"); len(d) > 0 {
			changes = append(changes, changed{s.Name, d})
		}
	}
	for _, s := range x.Services {
		if y.Service(s.Name) == nil {
			removed = append(removed, s.Name)
		}
	}
	return writeJSON(w, http.StatusOK, map[string]any{"a": x.Version, "b": y.Version, "same_artifact": x.Artifact == y.Artifact,
		"size_delta": y.Artifact.Size - x.Artifact.Size, "services": map[string]any{"added": added, "removed": removed, "changed": changes},
		"fields": diff(x, y, "services", "artifact")})
}
