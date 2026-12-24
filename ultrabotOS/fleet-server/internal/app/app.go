// Package app wires the server together.
package app

import (
	"context"
	"crypto/tls"
	"errors"
	"fmt"
	"log/slog"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strconv"
	"sync"
	"time"

	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials"
	"google.golang.org/grpc/keepalive"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/alerts"
	"ultrabotos/fleet-server/internal/api"
	"ultrabotos/fleet-server/internal/auth"
	"ultrabotos/fleet-server/internal/bus"
	"ultrabotos/fleet-server/internal/deploy"
	"ultrabotos/fleet-server/internal/fleet"
	"ultrabotos/fleet-server/internal/lab"
	"ultrabotos/fleet-server/internal/metrics"
	"ultrabotos/fleet-server/internal/pki"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

type Config struct {
	DBURL                               string
	DeviceCACert, DeviceCAKey           string
	TLSCert, TLSKey                     string
	TrustedKeysDir, DataDir, StaticDir  string
	PasswordFiles                       map[string]string // by role; the user has the name of the role
	HTTPAddr, EnrollAddr                string
	FleetAddr, MetricsAddr              string
	TelemetryRetention, EventsRetention time.Duration
	HistoryRetention                    time.Duration // finished deployments and experiments
	Fleet                               fleet.Config
	Deploy                              deploy.Config
	Lab                                 lab.Config
	Alerts                              alerts.Config
}

func Defaults(dataDir string) Config {
	return Config{DataDir: dataDir, HTTPAddr: ":8443", EnrollAddr: ":7443", FleetAddr: ":7444", MetricsAddr: ":9464",
		TelemetryRetention: 7 * 24 * time.Hour, EventsRetention: 90 * 24 * time.Hour, HistoryRetention: 365 * 24 * time.Hour,
		PasswordFiles: map[string]string{},
		Fleet:         fleet.DefaultConfig(), Deploy: deploy.DefaultConfig(), Lab: lab.DefaultConfig(dataDir), Alerts: alerts.DefaultConfig()}
}

// FromEnv reads the configuration documented in the contract.
func FromEnv() (Config, error) {
	c := Defaults(os.Getenv("UBOS_DATA_DIR"))
	var missing []error
	need := func(name string) string {
		v := os.Getenv(name)
		if v == "" {
			missing = append(missing, fmt.Errorf("%s is not set", name))
		}
		return v
	}
	need("UBOS_DATA_DIR")
	c.DBURL = os.Getenv("UBOS_DB_URL")
	if f := os.Getenv("UBOS_DB_URL_FILE"); c.DBURL == "" && f != "" {
		raw, err := os.ReadFile(f)
		if err != nil {
			return c, err
		}
		c.DBURL = string(trim(raw))
	}
	if c.DBURL == "" {
		missing = append(missing, errors.New("UBOS_DB_URL or UBOS_DB_URL_FILE is not set"))
	}
	c.DeviceCACert, c.DeviceCAKey = need("UBOS_DEVICE_CA_CERT"), need("UBOS_DEVICE_CA_KEY")
	c.TLSCert, c.TLSKey = need("UBOS_TLS_CERT"), need("UBOS_TLS_KEY")
	c.TrustedKeysDir = need("UBOS_TRUSTED_KEYS_DIR")
	c.StaticDir = os.Getenv("UBOS_STATIC_DIR")
	for role, env := range map[string]string{auth.Admin: "UBOS_ADMIN_PASSWORD_FILE", auth.Operator: "UBOS_OPERATOR_PASSWORD_FILE", auth.Viewer: "UBOS_VIEWER_PASSWORD_FILE"} {
		if f := os.Getenv(env); f != "" {
			c.PasswordFiles[role] = f
		}
	}
	for env, addr := range map[string]*string{"UBOS_HTTP_ADDR": &c.HTTPAddr, "UBOS_ENROLL_ADDR": &c.EnrollAddr, "UBOS_FLEET_ADDR": &c.FleetAddr, "UBOS_METRICS_ADDR": &c.MetricsAddr} {
		if v := os.Getenv(env); v != "" {
			*addr = v
		}
	}
	for env, d := range map[string]*time.Duration{"UBOS_TELEMETRY_RETENTION_HOURS": &c.TelemetryRetention, "UBOS_EVENTS_RETENTION_HOURS": &c.EventsRetention,
		"UBOS_HISTORY_RETENTION_HOURS": &c.HistoryRetention} {
		if v := os.Getenv(env); v != "" {
			n, err := strconv.Atoi(v)
			if err != nil || n < 1 || n > 24*3650 {
				return c, fmt.Errorf("%s must be a number of hours", env)
			}
			*d = time.Duration(n) * time.Hour
		}
	}
	return c, errors.Join(missing...)
}

func trim(b []byte) []byte {
	for len(b) > 0 && (b[len(b)-1] == '\n' || b[len(b)-1] == '\r') {
		b = b[:len(b)-1]
	}
	return b
}

type App struct {
	Store                            *store.Store
	API                              *api.API
	Hub                              *fleet.Hub
	Deploy                           *deploy.Engine
	Lab                              *lab.Lab
	Alerts                           *alerts.Engine
	HTTPAddr, EnrollAddr             string
	FleetAddr, MetricsAddr           string
	cfg                              Config
	http, metrics                    *http.Server
	enroll, fleetSrv                 *grpc.Server
	lHTTP, lEnroll, lFleet, lMetrics net.Listener
	interrupted                      chan struct{}
	closing                          chan struct{}
	resumed                          string
}

// ErrInterrupted ends Run when an experiment ordered the server to stop.
var ErrInterrupted = errors.New("interrupted by a reliability experiment")

// New opens the database and all listeners. It first waits out an interruption that is still in force.
func New(ctx context.Context, cfg Config) (*App, error) {
	a := &App{cfg: cfg, interrupted: make(chan struct{}), closing: make(chan struct{})}
	artifacts := filepath.Join(cfg.DataDir, "artifacts")
	if err := os.MkdirAll(artifacts, 0o700); err != nil {
		return nil, err
	}
	cert, err := tls.LoadX509KeyPair(cfg.TLSCert, cfg.TLSKey)
	if err != nil {
		return nil, fmt.Errorf("server certificate: %w", err)
	}
	ca, err := pki.LoadCA(cfg.DeviceCACert, cfg.DeviceCAKey)
	if err != nil {
		return nil, err
	}
	keys, err := release.LoadTrustedKeys(cfg.TrustedKeysDir)
	if err != nil {
		return nil, err
	}
	if len(keys) == 0 {
		slog.Warn("no trusted release key: every upload will be refused", "dir", cfg.TrustedKeysDir)
	}
	if a.resumed, err = lab.StayClosed(ctx, cfg.Lab.StateFile); err != nil {
		return nil, err
	}
	if a.Store, err = store.Open(ctx, cfg.DBURL); err != nil {
		return nil, err
	}
	ok := false
	defer func() {
		if !ok {
			a.Store.Close()
			for _, l := range []net.Listener{a.lHTTP, a.lEnroll, a.lFleet, a.lMetrics} {
				if l != nil {
					l.Close()
				}
			}
		}
	}()
	for role, file := range cfg.PasswordFiles {
		if err := api.SeedUser(ctx, a.Store, role, role, file); err != nil {
			return nil, err
		}
	}
	b, m := bus.New(), metrics.New()
	cfg.Fleet.ArtifactsDir = artifacts
	if a.Hub, err = fleet.NewHub(ctx, a.Store, b, m, cfg.Fleet); err != nil {
		return nil, err
	}
	a.Deploy = deploy.New(a.Store, b, m, a.Hub, cfg.Deploy)
	a.Hub.Dep = a.Deploy
	var once sync.Once
	cfg.Lab.Interrupt = func() { once.Do(func() { close(a.interrupted) }) }
	if a.Lab, err = lab.New(ctx, a.Store, b, m, a.Hub, a.Deploy, cfg.Lab); err != nil {
		return nil, err
	}
	a.Hub.Lab = a.Lab
	cfg.Alerts.Certificates = []alerts.Certificate{{Name: "the server", NotAfter: cert.Leaf.NotAfter}, {Name: "the device CA", NotAfter: ca.Cert.NotAfter}}
	a.Alerts = alerts.New(a.Store, b, m, cfg.Alerts)
	a.API = &api.API{Store: a.Store, Bus: b, Metrics: m, Hub: a.Hub, Deploy: a.Deploy, Lab: a.Lab, Alerts: a.Alerts, Keys: keys,
		ArtifactsDir: artifacts, StaticDir: cfg.StaticDir, SessionTTL: 12 * time.Hour, Closing: a.closing}

	serverTLS := &tls.Config{Certificates: []tls.Certificate{cert}, MinVersion: tls.VersionTLS12}
	mutual := serverTLS.Clone()
	mutual.ClientAuth, mutual.ClientCAs = tls.RequireAndVerifyClientCert, ca.Pool()
	options := func(t *tls.Config) []grpc.ServerOption {
		return []grpc.ServerOption{grpc.Creds(credentials.NewTLS(t)), grpc.MaxRecvMsgSize(1 << 20), grpc.ConnectionTimeout(10 * time.Second),
			grpc.MaxConcurrentStreams(8), grpc.ForceServerCodecV2(fleet.Codec{}), grpc.KeepaliveParams(keepalive.ServerParameters{Time: cfg.Fleet.Keepalive, Timeout: cfg.Fleet.Keepalive}),
			grpc.KeepaliveEnforcementPolicy(keepalive.EnforcementPolicy{MinTime: 500 * time.Millisecond, PermitWithoutStream: true})}
	}
	a.enroll, a.fleetSrv = grpc.NewServer(options(serverTLS)...), grpc.NewServer(options(mutual)...)
	pb.RegisterEnrollmentServer(a.enroll, &fleet.EnrollService{Hub: a.Hub, CA: ca, Limiter: auth.NewLimiter(cfg.Fleet.EnrollPerIP, time.Minute)})
	pb.RegisterFleetServer(a.fleetSrv, &fleet.FleetService{Hub: a.Hub})

	quiet := slog.NewLogLogger(slog.Default().Handler(), slog.LevelDebug)
	// No WriteTimeout: the event stream is long and sets its own deadlines. Uploads need a generous read timeout.
	a.http = &http.Server{Handler: a.API.Handler(), TLSConfig: serverTLS, ReadHeaderTimeout: 10 * time.Second, ReadTimeout: 5 * time.Minute,
		IdleTimeout: 2 * time.Minute, MaxHeaderBytes: 32 << 10, ErrorLog: quiet}
	mux := http.NewServeMux()
	mux.Handle("GET /metrics", m.Handler())
	a.metrics = &http.Server{Handler: mux, TLSConfig: serverTLS, ReadHeaderTimeout: 5 * time.Second, WriteTimeout: 30 * time.Second, ErrorLog: quiet}

	for _, l := range []struct {
		addr string
		ln   *net.Listener
		out  *string
	}{{cfg.HTTPAddr, &a.lHTTP, &a.HTTPAddr}, {cfg.EnrollAddr, &a.lEnroll, &a.EnrollAddr}, {cfg.FleetAddr, &a.lFleet, &a.FleetAddr}, {cfg.MetricsAddr, &a.lMetrics, &a.MetricsAddr}} {
		if *l.ln, err = net.Listen("tcp", l.addr); err != nil {
			return nil, err
		}
		*l.out = (*l.ln).Addr().String()
	}
	if err := a.Hub.Record(ctx, &store.Event{Kind: "server.started", Message: "the server accepts connections", ExperimentID: a.resumed}); err != nil {
		return nil, err
	}
	ok = true
	return a, nil
}

// Run serves until ctx ends or an experiment interrupts the server.
func (a *App) Run(ctx context.Context) error {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	var wg sync.WaitGroup
	for _, f := range []func(context.Context){a.Hub.Run, a.Deploy.Run, a.Lab.Run, a.Alerts.Run, a.prune} {
		wg.Go(func() { f(ctx) })
	}
	failed := make(chan error, 4)
	serve := func(f func() error) {
		wg.Go(func() {
			if err := f(); err != nil && !errors.Is(err, http.ErrServerClosed) && !errors.Is(err, grpc.ErrServerStopped) {
				failed <- err
			}
		})
	}
	serve(func() error { return a.http.ServeTLS(a.lHTTP, "", "") })
	serve(func() error { return a.metrics.ServeTLS(a.lMetrics, "", "") })
	serve(func() error { return a.enroll.Serve(a.lEnroll) })
	serve(func() error { return a.fleetSrv.Serve(a.lFleet) })
	slog.Info("server is running", "http", a.HTTPAddr, "enroll", a.EnrollAddr, "fleet", a.FleetAddr, "metrics", a.MetricsAddr)

	var err error
	select {
	case <-ctx.Done():
	case <-a.interrupted:
		err = ErrInterrupted
	case err = <-failed:
	}
	close(a.closing)
	stop, done := context.WithTimeout(context.Background(), 5*time.Second)
	defer done()
	if a.http.Shutdown(stop) != nil {
		a.http.Close()
	}
	a.metrics.Close()
	a.enroll.Stop()
	a.fleetSrv.Stop()
	cancel()
	wg.Wait()
	a.Store.Close()
	return err
}

// prune applies the retention periods. The audit log is kept.
func (a *App) prune(ctx context.Context) {
	t := time.NewTicker(time.Hour)
	defer t.Stop()
	for {
		if err := a.Prune(ctx, time.Now()); err != nil && ctx.Err() == nil {
			slog.Error("apply retention", "error", err)
		}
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
	}
}

func (a *App) Prune(ctx context.Context, now time.Time) error {
	telemetry, events, history := now.Add(-a.cfg.TelemetryRetention), now.Add(-a.cfg.EventsRetention), now.Add(-a.cfg.HistoryRetention)
	for _, q := range []struct {
		sql string
		arg time.Time
	}{
		{`DELETE FROM telemetry WHERE at < $1`, telemetry},
		{`DELETE FROM events WHERE received_at < $1`, events}, // not at, which a device with a wrong clock sets
		// The last entry of each subject still describes the present, however old it is.
		{`DELETE FROM health_log h WHERE at < $1 AND EXISTS (SELECT 1 FROM health_log n WHERE n.device_id=h.device_id AND n.subject=h.subject AND n.at > h.at AND n.at < $1)`, events},
		// Each holds a manifest or up to 500 log lines. What is still open may need its commands.
		{`DELETE FROM commands c WHERE finished_at < $1
			AND NOT EXISTS (SELECT 1 FROM deployments d WHERE d.id=c.deployment_id AND d.state IN ('scheduled','running','paused','rolling_back'))
			AND NOT EXISTS (SELECT 1 FROM experiments x WHERE x.id=c.experiment_id AND x.state='running')`, events},
		// The deployment of an experiment and the remaining commands of both go with them.
		{`DELETE FROM experiments WHERE state <> 'running' AND finished_at < $1`, history},
		{`DELETE FROM deployments WHERE state NOT IN ('scheduled','running','paused','rolling_back') AND experiment_id IS NULL AND finished_at < $1`, history},
		{`DELETE FROM sessions WHERE expires_at < $1`, now},
		{`DELETE FROM enrollment_tokens WHERE COALESCE(used_at, expires_at) < $1`, now.Add(-30 * 24 * time.Hour)},
	} {
		if _, err := a.Store.Exec(ctx, q.sql, q.arg); err != nil {
			return err
		}
	}
	return nil
}
