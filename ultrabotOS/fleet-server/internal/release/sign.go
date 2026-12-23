package release

import (
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"crypto/x509"
	"encoding/base64"
	"encoding/hex"
	"encoding/pem"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
)

var (
	ErrSignature  = errors.New("signature is not valid for this manifest")
	ErrUnknownKey = errors.New("no trusted key made this signature")
	ErrChecksum   = errors.New("artifact does not match the signed size and SHA-256")
)

func KeyID(pub ed25519.PublicKey) string {
	sum := sha256.Sum256(pub)
	return hex.EncodeToString(sum[:])[:16]
}

type TrustedKeys map[string]ed25519.PublicKey

// LoadTrustedKeys reads <key_id>.pub files. A file whose name does not match its key is an error, not a key.
func LoadTrustedKeys(dir string) (TrustedKeys, error) {
	files, err := filepath.Glob(filepath.Join(dir, "*.pub"))
	if err != nil {
		return nil, err
	}
	keys := TrustedKeys{}
	for _, f := range files {
		pub, err := ReadPublicKey(f)
		if err != nil {
			return nil, err
		}
		id := strings.TrimSuffix(filepath.Base(f), ".pub")
		if KeyID(pub) != id {
			return nil, fmt.Errorf("%s: file name does not match key id %s", f, KeyID(pub))
		}
		keys[id] = pub
	}
	return keys, nil
}

func ReadPublicKey(file string) (ed25519.PublicKey, error) {
	b, err := os.ReadFile(file)
	if err != nil {
		return nil, err
	}
	raw, err := base64.StdEncoding.DecodeString(strings.TrimSpace(string(b)))
	if err != nil || len(raw) != ed25519.PublicKeySize {
		return nil, fmt.Errorf("%s is not a base64 raw Ed25519 public key", file)
	}
	return raw, nil
}

// Verify returns the id of the trusted key that signed the manifest. The signature format carries no key id,
// so with several trusted keys an altered manifest and a foreign key look the same; with no match the result is
// ErrSignature when any key is trusted and ErrUnknownKey when claimedKey is given but not trusted.
func (t TrustedKeys) Verify(manifest, sig []byte, claimedKey string) (string, error) {
	if claimedKey != "" {
		pub, ok := t[claimedKey]
		if !ok {
			return "", ErrUnknownKey
		}
		if len(sig) != ed25519.SignatureSize || !ed25519.Verify(pub, manifest, sig) {
			return "", ErrSignature
		}
		return claimedKey, nil
	}
	if len(t) == 0 {
		return "", ErrUnknownKey
	}
	if len(sig) != ed25519.SignatureSize {
		return "", ErrSignature
	}
	for id, pub := range t {
		if ed25519.Verify(pub, manifest, sig) {
			return id, nil
		}
	}
	return "", ErrSignature
}

// GenerateKey writes signing.key (PKCS#8 PEM, 0600) and <key_id>.pub. It never overwrites a key.
func GenerateKey(dir string) (keyID, keyFile, pubFile string, err error) {
	if err = os.MkdirAll(dir, 0o700); err != nil {
		return
	}
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		return
	}
	der, err := x509.MarshalPKCS8PrivateKey(priv)
	if err != nil {
		return
	}
	keyFile = filepath.Join(dir, "signing.key")
	f, err := os.OpenFile(keyFile, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if err != nil {
		return
	}
	if err = pem.Encode(f, &pem.Block{Type: "PRIVATE KEY", Bytes: der}); err != nil {
		f.Close()
		return
	}
	if err = f.Close(); err != nil {
		return
	}
	keyID = KeyID(pub)
	pubFile = filepath.Join(dir, keyID+".pub")
	err = os.WriteFile(pubFile, []byte(base64.StdEncoding.EncodeToString(pub)+"\n"), 0o644)
	return
}

func ReadPrivateKey(file string) (ed25519.PrivateKey, error) {
	b, err := os.ReadFile(file)
	if err != nil {
		return nil, err
	}
	block, _ := pem.Decode(b)
	if block == nil {
		return nil, fmt.Errorf("%s is not a PEM file", file)
	}
	k, err := x509.ParsePKCS8PrivateKey(block.Bytes)
	if err != nil {
		return nil, fmt.Errorf("%s: %w", file, err)
	}
	priv, ok := k.(ed25519.PrivateKey)
	if !ok {
		return nil, fmt.Errorf("%s is not an Ed25519 key", file)
	}
	return priv, nil
}
