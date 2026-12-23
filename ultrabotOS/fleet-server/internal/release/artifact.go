package release

import (
	"archive/tar"
	"bytes"
	"compress/gzip"
	"crypto/ed25519"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"
)

// CheckArtifact confirms size and SHA-256, then walks the archive and applies the content rules.
func CheckArtifact(file string, m *Manifest) error {
	f, err := os.Open(file)
	if err != nil {
		return err
	}
	defer f.Close()
	h := sha256.New()
	n, err := io.Copy(h, io.LimitReader(f, MaxArtifactBytes+1))
	if err != nil {
		return err
	}
	if n != m.Artifact.Size || hex.EncodeToString(h.Sum(nil)) != m.Artifact.SHA256 {
		return ErrChecksum
	}
	if _, err := f.Seek(0, io.SeekStart); err != nil {
		return err
	}
	return checkContents(f, m)
}

func checkContents(r io.Reader, m *Manifest) error {
	gz, err := gzip.NewReader(r)
	if err != nil {
		return fmt.Errorf("artifact is not gzip: %w", err)
	}
	limited := &io.LimitedReader{R: gz, N: MaxUnpackedBytes + 1}
	tr := tar.NewReader(limited)
	executables := map[string]bool{}
	for count := 0; ; count++ {
		h, err := tr.Next()
		if err == io.EOF {
			break
		}
		if err != nil {
			if limited.N <= 0 {
				return errors.New("artifact unpacks to more than 256 MiB")
			}
			return fmt.Errorf("artifact is not a valid tar: %w", err)
		}
		if count >= maxEntries {
			return errors.New("artifact has too many entries")
		}
		name := strings.TrimSuffix(strings.TrimPrefix(h.Name, "./"), "/")
		if name == "" && h.Typeflag == tar.TypeDir {
			continue
		}
		if name == "" || path.IsAbs(h.Name) || path.Clean(name) != name || name == ".." || strings.HasPrefix(name, "../") ||
			strings.ContainsAny(name, "\\\x00") {
			return fmt.Errorf("artifact entry %q has an unsafe path", h.Name)
		}
		switch h.Typeflag {
		case tar.TypeDir:
		case tar.TypeReg:
			if h.Mode&0o111 != 0 {
				executables[name] = true
			}
		default:
			return fmt.Errorf("artifact entry %q is not a regular file or directory", h.Name)
		}
	}
	if _, err := io.Copy(io.Discard, limited); err != nil {
		return fmt.Errorf("artifact is damaged: %w", err)
	}
	if limited.N <= 0 {
		return errors.New("artifact unpacks to more than 256 MiB")
	}
	for _, s := range m.Services {
		if !executables[s.Exec] {
			return fmt.Errorf("service %s: %s is not an executable file in the artifact", s.Name, s.Exec)
		}
	}
	return nil
}

// Pack builds manifest.json, manifest.sig and artifact.tar.gz. Equal inputs give equal bytes.
// The input manifest has no artifact field, or one that is replaced.
func Pack(dir string, manifestIn []byte, key ed25519.PrivateKey, out string) (*Manifest, error) {
	m, err := decode(manifestIn)
	if err != nil {
		return nil, err
	}
	var buf bytes.Buffer
	newest, err := writeArchive(&buf, dir)
	if err != nil {
		return nil, err
	}
	if buf.Len() > MaxArtifactBytes {
		return nil, errors.New("artifact is larger than 64 MiB")
	}
	sum := sha256.Sum256(buf.Bytes())
	m.Artifact = Artifact{SHA256: hex.EncodeToString(sum[:]), Size: int64(buf.Len())}
	if m.CreatedAt == "" {
		// The clock would make each run different.
		m.CreatedAt = newest.UTC().Format(time.RFC3339)
		if v := os.Getenv("SOURCE_DATE_EPOCH"); v != "" {
			sec, err := strconv.ParseInt(v, 10, 64)
			if err != nil {
				return nil, errors.New("SOURCE_DATE_EPOCH is not a number")
			}
			m.CreatedAt = time.Unix(sec, 0).UTC().Format(time.RFC3339)
		}
	}
	for i := range m.Services {
		if m.Services[i].Args == nil {
			m.Services[i].Args = []string{}
		}
		if m.Services[i].DependsOn == nil {
			m.Services[i].DependsOn = []string{}
		}
	}
	raw, err := json.Marshal(m)
	if err != nil {
		return nil, err
	}
	if m, err = Parse(raw); err != nil {
		return nil, err
	}
	if err := checkContents(bytes.NewReader(buf.Bytes()), m); err != nil {
		return nil, err
	}
	if err := os.MkdirAll(out, 0o755); err != nil {
		return nil, err
	}
	sig := base64.StdEncoding.EncodeToString(ed25519.Sign(key, raw)) + "\n"
	for name, data := range map[string][]byte{"manifest.json": raw, "manifest.sig": []byte(sig), "artifact.tar.gz": buf.Bytes()} {
		if err := os.WriteFile(filepath.Join(out, name), data, 0o644); err != nil {
			return nil, err
		}
	}
	return m, nil
}

func writeArchive(w io.Writer, dir string) (newest time.Time, err error) {
	type entry struct {
		name string
		info fs.FileInfo
	}
	var entries []entry
	err = filepath.WalkDir(dir, func(p string, d fs.DirEntry, err error) error {
		if err != nil {
			return err
		}
		rel, err := filepath.Rel(dir, p)
		if err != nil || rel == "." {
			return err
		}
		info, err := d.Info()
		if err != nil {
			return err
		}
		if !info.Mode().IsRegular() && !info.IsDir() {
			return fmt.Errorf("%s is not a regular file or directory", p)
		}
		if info.Mode().IsRegular() && info.ModTime().After(newest) {
			newest = info.ModTime()
		}
		entries = append(entries, entry{filepath.ToSlash(rel), info})
		return nil
	})
	if err != nil {
		return
	}
	sort.Slice(entries, func(i, j int) bool { return entries[i].name < entries[j].name })
	gz, _ := gzip.NewWriterLevel(w, gzip.BestCompression)
	tw := tar.NewWriter(gz)
	for _, e := range entries {
		h := &tar.Header{Name: e.name, Mode: 0o644, ModTime: time.Unix(0, 0), Format: tar.FormatUSTAR}
		if e.info.IsDir() {
			h.Typeflag, h.Name, h.Mode = tar.TypeDir, e.name+"/", 0o755
		} else {
			h.Typeflag, h.Size = tar.TypeReg, e.info.Size()
			if e.info.Mode()&0o111 != 0 {
				h.Mode = 0o755
			}
		}
		if err = tw.WriteHeader(h); err != nil {
			return
		}
		if e.info.IsDir() {
			continue
		}
		f, err2 := os.Open(filepath.Join(dir, filepath.FromSlash(e.name)))
		if err2 != nil {
			return newest, err2
		}
		_, err = io.Copy(tw, f)
		f.Close()
		if err != nil {
			return
		}
	}
	if err = tw.Close(); err != nil {
		return
	}
	return newest, gz.Close()
}
