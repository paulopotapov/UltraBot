package pki

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/pem"
	"math/big"
	"net/url"
	"os"
	"path/filepath"
	"slices"
	"testing"
	"time"
)

func write(t *testing.T, name, typ string, der []byte) string {
	f := filepath.Join(t.TempDir(), name)
	if err := os.WriteFile(f, pem.EncodeToMemory(&pem.Block{Type: typ, Bytes: der}), 0o600); err != nil {
		t.Fatal(err)
	}
	return f
}

func TestSignDevice(t *testing.T) {
	key, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	other, _ := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	make := func(isCA bool) []byte {
		tpl := &x509.Certificate{SerialNumber: big.NewInt(1), Subject: pkix.Name{CommonName: "ca"}, NotBefore: time.Now().Add(-time.Hour),
			NotAfter: time.Now().Add(48 * time.Hour), IsCA: isCA, BasicConstraintsValid: true, KeyUsage: x509.KeyUsageCertSign}
		der, err := x509.CreateCertificate(rand.Reader, tpl, tpl, key.Public(), key)
		if err != nil {
			t.Fatal(err)
		}
		return der
	}
	priv := func(k *ecdsa.PrivateKey) string {
		der, _ := x509.MarshalPKCS8PrivateKey(k)
		return write(t, "k", "PRIVATE KEY", der)
	}
	if _, err := LoadCA(write(t, "c", "CERTIFICATE", make(false)), priv(key)); err == nil {
		t.Error("a certificate that is no CA was accepted")
	}
	if _, err := LoadCA(write(t, "c", "CERTIFICATE", make(true)), priv(other)); err == nil {
		t.Error("a key that does not fit was accepted")
	}
	ca, err := LoadCA(write(t, "c", "CERTIFICATE", make(true)), priv(key))
	if err != nil {
		t.Fatal(err)
	}
	// Everything but the key and the name in the request is ignored.
	uri, _ := url.Parse("spiffe://x/admin")
	csr, _ := x509.CreateCertificateRequest(rand.Reader, &x509.CertificateRequest{Subject: pkix.Name{CommonName: "ubot-001", Organization: []string{"admins"}},
		DNSNames: []string{"server"}, URIs: []*url.URL{uri}}, other)
	is, err := ca.SignDevice(csr, "ubot-001")
	if err != nil {
		t.Fatal(err)
	}
	b, _ := pem.Decode(is.PEM)
	c, err := x509.ParseCertificate(b.Bytes)
	if err != nil {
		t.Fatal(err)
	}
	if c.IsCA || len(c.DNSNames)+len(c.URIs) != 0 || slices.Contains(c.Subject.Organization, "admins") || c.Subject.CommonName != "ubot-001" ||
		len(c.ExtKeyUsage) != 1 || c.ExtKeyUsage[0] != x509.ExtKeyUsageClientAuth || c.SerialNumber.Text(16) != is.Serial {
		t.Errorf("certificate: %+v", c.Subject)
	}
	if c.NotAfter.After(time.Now().Add(48 * time.Hour)) {
		t.Error("the certificate outlives its CA")
	}
	if _, err := c.Verify(x509.VerifyOptions{Roots: ca.Pool(), KeyUsages: []x509.ExtKeyUsage{x509.ExtKeyUsageClientAuth}}); err != nil {
		t.Error(err)
	}
	if _, err := ca.SignDevice(csr, "ubot-002"); err == nil {
		t.Error("a request for another name was signed")
	}
}
