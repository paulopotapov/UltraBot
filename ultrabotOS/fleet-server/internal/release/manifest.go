// Package release implements the signed release format shared by the server and ubosctl.
package release

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"path"
	"regexp"
	"strconv"
	"strings"
	"time"
	"unicode/utf8"
)

const (
	MaxArtifactBytes = 64 << 20
	MaxUnpackedBytes = 256 << 20
	MaxManifestBytes = 256 << 10
	maxEntries       = 10000
)

var (
	nameRE    = regexp.MustCompile(`^[a-z][a-z0-9-]{0,31}$`)
	versionRE = regexp.MustCompile(`^(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})\.(0|[1-9][0-9]{0,8})$`)
	sha256RE  = regexp.MustCompile(`^[0-9a-f]{64}$`)
	keyRE     = regexp.MustCompile(`^[a-z0-9_]+$`)
)

type Manifest struct {
	Schema          int       `json:"schema"`
	Name            string    `json:"name"`
	Version         string    `json:"version"`
	Arch            string    `json:"arch"`
	Profiles        []string  `json:"profiles"`
	MinAgentVersion string    `json:"min_agent_version"`
	Artifact        Artifact  `json:"artifact"`
	CreatedAt       string    `json:"created_at"`
	Notes           string    `json:"notes"`
	Services        []Service `json:"services"`
}

type Artifact struct {
	SHA256 string `json:"sha256"`
	Size   int64  `json:"size"`
}

type Service struct {
	Name      string   `json:"name"`
	Exec      string   `json:"exec"`
	Args      []string `json:"args"`
	DependsOn []string `json:"depends_on"`
	Critical  bool     `json:"critical"`
	Health    Health   `json:"health"`
	Restart   Restart  `json:"restart"`
	Limits    Limits   `json:"limits"`
}

type Health struct {
	IntervalMS   int64 `json:"interval_ms"`
	TimeoutMS    int64 `json:"timeout_ms"`
	Failures     int   `json:"failures"`
	StartGraceMS int64 `json:"start_grace_ms"`
}

type Restart struct {
	MaxRestarts      int   `json:"max_restarts"`
	WindowMS         int64 `json:"window_ms"`
	BackoffInitialMS int64 `json:"backoff_initial_ms"`
	BackoffMaxMS     int64 `json:"backoff_max_ms"`
}

type Limits struct {
	MemoryMB int64 `json:"memory_mb"`
	NoFile   int64 `json:"nofile"`
}

// Parse decodes and validates exact manifest bytes.
func Parse(raw []byte) (*Manifest, error) {
	m, err := decode(raw)
	if err != nil {
		return nil, err
	}
	if !sha256RE.MatchString(m.Artifact.SHA256) {
		return nil, errors.New("artifact.sha256 must be 64 lowercase hex characters")
	}
	if m.Artifact.Size <= 0 || m.Artifact.Size > MaxArtifactBytes {
		return nil, fmt.Errorf("artifact.size must be between 1 and %d", MaxArtifactBytes)
	}
	if err := checkPresence(raw); err != nil {
		return nil, err
	}
	return m, m.validate()
}

// checkPresence refuses what decoding turns into a zero value, but a device does not accept.
func checkPresence(raw []byte) error {
	var m struct {
		Services []struct {
			Name     string
			Critical *bool
		}
	}
	if err := json.Unmarshal(raw, &m); err != nil {
		return err
	}
	for _, s := range m.Services {
		if s.Critical == nil {
			return fmt.Errorf("service %s: critical is required", s.Name)
		}
	}
	return nil
}

// checkText refuses what other readers of the same bytes would see differently: PostgreSQL stores no NUL and no invalid
// text, and a device matches keys exactly and takes the last of two equal ones.
func checkText(raw []byte) error {
	if !utf8.Valid(raw) {
		return errors.New("manifest is not valid UTF-8")
	}
	return checkValue(json.NewDecoder(bytes.NewReader(raw)))
}

func checkValue(dec *json.Decoder) error {
	tok, err := dec.Token()
	if err != nil {
		return err
	}
	switch v := tok.(type) {
	case nil:
		return errors.New("manifest contains null")
	case string:
		// The decoder puts U+FFFD where an escape is no character.
		if strings.ContainsAny(v, "\x00\uFFFD") {
			return errors.New("manifest contains text that is not valid")
		}
	case json.Delim:
		keys := map[string]bool{}
		for dec.More() {
			if v == '{' {
				k, err := dec.Token()
				if err != nil {
					return err
				}
				name, _ := k.(string)
				if !keyRE.MatchString(name) {
					return fmt.Errorf("manifest contains the unknown key %q", name)
				}
				if keys[name] {
					return fmt.Errorf("manifest contains the key %s twice", name)
				}
				keys[name] = true
			}
			if err := checkValue(dec); err != nil {
				return err
			}
		}
		_, err = dec.Token()
	}
	return err
}

func decode(raw []byte) (*Manifest, error) {
	if len(raw) == 0 || len(raw) > MaxManifestBytes {
		return nil, fmt.Errorf("manifest must be between 1 and %d bytes", MaxManifestBytes)
	}
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.DisallowUnknownFields()
	var m Manifest
	if err := dec.Decode(&m); err != nil {
		return nil, fmt.Errorf("manifest is not valid JSON: %w", err)
	}
	if _, err := dec.Token(); err != io.EOF {
		return nil, errors.New("manifest has trailing data")
	}
	if err := checkText(raw); err != nil {
		return nil, err
	}
	return &m, nil
}

func (m *Manifest) validate() error {
	switch {
	case m.Schema != 1:
		return errors.New("schema must be 1")
	case !nameRE.MatchString(m.Name):
		return errors.New("name is invalid")
	case !ValidVersion(m.Version):
		return errors.New("version must be MAJOR.MINOR.PATCH")
	case !ValidVersion(m.MinAgentVersion):
		return errors.New("min_agent_version must be MAJOR.MINOR.PATCH")
	case m.Arch == "" || len(m.Arch) > 32:
		return errors.New("arch is required")
	case len(m.Profiles) == 0 || len(m.Profiles) > 32:
		return errors.New("profiles must list 1 to 32 profiles")
	case len(m.Notes) > 4096:
		return errors.New("notes are too long")
	case len(m.Services) == 0 || len(m.Services) > 32:
		return errors.New("services must list 1 to 32 services")
	}
	for _, p := range m.Profiles {
		if !nameRE.MatchString(p) {
			return fmt.Errorf("profile %q is invalid", p)
		}
	}
	if _, err := time.Parse(time.RFC3339, m.CreatedAt); err != nil {
		return errors.New("created_at must be RFC 3339")
	}
	byName := map[string]*Service{}
	critical := false
	for i := range m.Services {
		s := &m.Services[i]
		if !nameRE.MatchString(s.Name) {
			return fmt.Errorf("service name %q is invalid", s.Name)
		}
		if byName[s.Name] != nil {
			return fmt.Errorf("service %s is listed twice", s.Name)
		}
		byName[s.Name] = s
		critical = critical || s.Critical
		if err := s.validate(); err != nil {
			return fmt.Errorf("service %s: %w", s.Name, err)
		}
	}
	if !critical {
		return errors.New("at least one service must be critical")
	}
	return checkDependencies(m.Services, byName)
}

// validate allows nothing that a device refuses; edge-agent/src/manifest.cpp has the same limits. Otherwise a rollout
// would find out on the devices. communication/manifest-limits.json holds the cases both sides are tested with.
func (s *Service) validate() error {
	if s.Exec == "" || len(s.Exec) > 512 || path.IsAbs(s.Exec) || path.Clean(s.Exec) != s.Exec || s.Exec == "." || s.Exec == ".." ||
		strings.HasPrefix(s.Exec, "../") || strings.ContainsFunc(s.Exec, func(r rune) bool { return r < 0x20 || r == 0x7f || r == '\\' }) {
		return errors.New("exec must be a clean relative path inside the release")
	}
	for _, part := range strings.Split(s.Exec, "/") {
		if len(part) > 255 {
			return errors.New("a part of exec is longer than 255 bytes")
		}
	}
	if len(s.Args) > 64 {
		return errors.New("too many args")
	}
	if len(s.DependsOn) > 32 {
		return errors.New("too many dependencies")
	}
	for _, a := range s.Args {
		if len(a) > 1024 || strings.ContainsRune(a, 0) {
			return errors.New("invalid argument")
		}
	}
	h, r, l := s.Health, s.Restart, s.Limits
	switch {
	case h.IntervalMS < 50 || h.IntervalMS > 60000, h.TimeoutMS < 50 || h.TimeoutMS > 60000,
		h.Failures < 1 || h.Failures > 100, h.StartGraceMS < 0 || h.StartGraceMS > 600000:
		return errors.New("health settings are out of range")
	case r.MaxRestarts < 0 || r.MaxRestarts > 1000, r.WindowMS < 1000 || r.WindowMS > 3600000,
		r.BackoffInitialMS < 10 || r.BackoffInitialMS > 60000, r.BackoffMaxMS < r.BackoffInitialMS || r.BackoffMaxMS > 600000:
		return errors.New("restart settings are out of range")
	case l.MemoryMB < 1 || l.MemoryMB > 65536, l.NoFile < 16 || l.NoFile > 65536:
		return errors.New("limits are out of range")
	}
	return nil
}

func checkDependencies(services []Service, byName map[string]*Service) error {
	const visiting, done = 1, 2
	mark := map[string]int{}
	var visit func(name string) error
	visit = func(name string) error {
		switch mark[name] {
		case visiting:
			return fmt.Errorf("services have a dependency cycle through %s", name)
		case done:
			return nil
		}
		mark[name] = visiting
		for _, d := range byName[name].DependsOn {
			if byName[d] == nil {
				return fmt.Errorf("service %s depends on unknown service %q", name, d)
			}
			if err := visit(d); err != nil {
				return err
			}
		}
		mark[name] = done
		return nil
	}
	for _, s := range services {
		if err := visit(s.Name); err != nil {
			return err
		}
	}
	return nil
}

func (m *Manifest) Service(name string) *Service {
	for i := range m.Services {
		if m.Services[i].Name == name {
			return &m.Services[i]
		}
	}
	return nil
}

func ValidVersion(v string) bool { return versionRE.MatchString(v) }

// CompareVersions orders two valid versions numerically.
func CompareVersions(a, b string) int {
	as, bs := strings.Split(a, "."), strings.Split(b, ".")
	for i := 0; i < 3 && i < len(as) && i < len(bs); i++ {
		x, _ := strconv.Atoi(as[i])
		y, _ := strconv.Atoi(bs[i])
		if x != y {
			if x < y {
				return -1
			}
			return 1
		}
	}
	return 0
}
