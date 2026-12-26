// Package fakeagent is a device for tests. It speaks the real protocol over real mutual TLS and keeps the promises of
// the contract (idempotent commands, resent events, verification before activation), but runs no processes: service
// states and measurements are values in memory. It is not part of any binary.
package fakeagent

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"crypto/tls"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/hex"
	"errors"
	"io"
	"strconv"
	"sync"
	"time"

	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/command"
	"ultrabotos/fleet-server/internal/release"
	"ultrabotos/fleet-server/internal/store"
)

type Options struct {
	ID, EnrollAddr, FleetAddr string
	Roots                     *x509.CertPool
	Keys                      release.TrustedKeys
	Virtual                   bool
	Version                   string        // installed from the beginning, "" for none
	Step                      time.Duration // time that each phase of a deployment takes
}

// Behaviour makes the agent misbehave.
type Behaviour struct {
	Unhealthy      map[string]bool // versions whose health check fails here
	NeverRecover   bool            // a killed service stays down
	SilentFaults   bool            // faults are accepted but not reported
	SkipChecksum   bool            // installs what it downloads
	IgnoreCommands int             // drops this many commands without an answer
	RefuseFaults   bool
}

type Agent struct {
	o    Options
	key  *ecdsa.PrivateKey
	cert *tls.Certificate

	mu        sync.Mutex
	b         Behaviour
	boot      string
	started   time.Time
	seq       uint64
	version   string
	previous  string
	installed map[string]bool
	services  map[string]*pb.ServiceStatus
	cpu, rtt  float64
	mem       uint64
	results   map[string]*pb.CommandUpdate
	deploys   map[string]*pb.DeploymentUpdate
	unacked   map[string]*pb.AgentMessage
	order     []string
	executed  map[string]int
	fetches   int
	blocked   bool
	stream    pb.Fleet_ConnectClient
	drop      context.CancelFunc
	stop      context.CancelFunc
	done      chan struct{}
	life      context.Context
}

func New(o Options) *Agent {
	if o.Step == 0 {
		o.Step = 20 * time.Millisecond
	}
	a := &Agent{o: o, version: o.Version, installed: map[string]bool{}, services: map[string]*pb.ServiceStatus{}, cpu: 5, rtt: 2, mem: 100 << 20,
		results: map[string]*pb.CommandUpdate{}, deploys: map[string]*pb.DeploymentUpdate{}, unacked: map[string]*pb.AgentMessage{}, executed: map[string]int{}}
	if o.Version != "" {
		a.installed[o.Version] = true
		for _, n := range []string{"sensor-sim", "nav-core", "motion-mock"} {
			a.services[n] = &pb.ServiceStatus{Name: n, State: pb.ServiceState_SERVICE_HEALTHY, Pid: 100, SinceMs: time.Now().UnixMilli()}
		}
	}
	return a
}

func (a *Agent) Misbehave(b Behaviour) { a.mu.Lock(); a.b = b; a.mu.Unlock() }
func (a *Agent) Version() string       { a.mu.Lock(); defer a.mu.Unlock(); return a.version }
func (a *Agent) Fetches() int          { a.mu.Lock(); defer a.mu.Unlock(); return a.fetches }

// Executed tells how many times a command was carried out.
func (a *Agent) Executed(id string) int { a.mu.Lock(); defer a.mu.Unlock(); return a.executed[id] }

func (a *Agent) TLS() *tls.Config {
	c := &tls.Config{RootCAs: a.o.Roots, ServerName: "localhost", MinVersion: tls.VersionTLS12}
	if a.cert != nil {
		c.Certificates = []tls.Certificate{*a.cert}
	}
	return c
}

// CSR makes a new key and a certificate request.
func CSR(cn string) (*ecdsa.PrivateKey, []byte, error) {
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, nil, err
	}
	der, err := x509.CreateCertificateRequest(rand.Reader, &x509.CertificateRequest{Subject: pkix.Name{CommonName: cn}}, key)
	return key, der, err
}

func (a *Agent) info() *pb.DeviceInfo {
	return &pb.DeviceInfo{AgentVersion: "0.1.0", Os: "test", Kernel: "test", Arch: "x86_64", Profile: "ultrabot-virtual", Virtual: a.o.Virtual,
		BootId: a.boot, StartedAtMs: a.started.UnixMilli()}
}

func (a *Agent) Enroll(ctx context.Context, token string) error {
	key, csr, err := CSR(a.o.ID)
	if err != nil {
		return err
	}
	conn, err := grpc.NewClient(a.o.EnrollAddr, grpc.WithTransportCredentials(credentials.NewTLS(&tls.Config{RootCAs: a.o.Roots, ServerName: "localhost"})))
	if err != nil {
		return err
	}
	defer conn.Close()
	res, err := pb.NewEnrollmentClient(conn).Enroll(ctx, &pb.EnrollRequest{DeviceId: a.o.ID, EnrollmentToken: token, CsrDer: csr, Info: a.info()})
	if err != nil {
		return err
	}
	der, err := x509.MarshalECPrivateKey(key)
	if err != nil {
		return err
	}
	cert, err := tls.X509KeyPair(res.CertificatePem, pemKey(der))
	if err != nil {
		return err
	}
	a.key, a.cert = key, &cert
	return nil
}

// Start begins a new process life: a new boot id, but the same stored state.
func (a *Agent) Start() {
	ctx, cancel := context.WithCancel(context.Background())
	a.mu.Lock()
	a.boot, a.started, a.seq, a.stop, a.life, a.done = store.NewID(), time.Now(), 0, cancel, ctx, make(chan struct{})
	done := a.done
	a.mu.Unlock()
	a.Event("agent.started", "info", "", "", nil)
	go func() {
		defer close(done)
		for first := true; ctx.Err() == nil; first = false {
			a.mu.Lock()
			blocked := a.blocked
			a.mu.Unlock()
			if !blocked {
				if !first {
					a.Event("agent.reconnected", "info", "", "", nil)
				}
				a.connect(ctx)
			}
			select {
			case <-ctx.Done():
			case <-time.After(30 * time.Millisecond):
			}
		}
	}()
}

func (a *Agent) Stop() {
	a.mu.Lock()
	stop, done := a.stop, a.done
	a.mu.Unlock()
	if stop != nil {
		stop()
		<-done
	}
}

// Block cuts the network until it is called with false.
func (a *Agent) Block(on bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.blocked = on
	if on && a.drop != nil {
		a.drop()
	}
}

func (a *Agent) connect(ctx context.Context) {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	conn, err := grpc.NewClient(a.o.FleetAddr, grpc.WithTransportCredentials(credentials.NewTLS(a.TLS())))
	if err != nil {
		return
	}
	defer conn.Close()
	st, err := pb.NewFleetClient(conn).Connect(ctx)
	if err != nil {
		return
	}
	a.mu.Lock()
	a.stream, a.drop = st, cancel
	inv := a.inventory()
	for _, u := range a.results {
		if u.State != pb.CommandState_COMMAND_ACCEPTED {
			inv.RecentCommands = append(inv.RecentCommands, u)
		}
	}
	for _, u := range a.deploys {
		inv.RecentDeployments = append(inv.RecentDeployments, u)
	}
	a.send(&pb.AgentMessage{Body: &pb.AgentMessage_Hello{Hello: &pb.Hello{Info: a.info(), Inventory: inv}}})
	for _, id := range a.order {
		if m := a.unacked[id]; m != nil {
			a.send(m)
		}
	}
	a.mu.Unlock()
	defer func() {
		a.mu.Lock()
		a.stream = nil
		a.mu.Unlock()
	}()
	var tick sync.Once
	for {
		m, err := st.Recv()
		if err != nil {
			return
		}
		switch b := m.Body.(type) {
		case *pb.ServerMessage_Welcome:
			tick.Do(func() {
				go a.every(ctx, b.Welcome.HeartbeatIntervalMs, a.heartbeat)
				go a.every(ctx, b.Welcome.TelemetryIntervalMs, a.telemetry)
			})
		case *pb.ServerMessage_EventAck:
			a.mu.Lock()
			for _, id := range b.EventAck.EventIds {
				delete(a.unacked, id)
			}
			a.mu.Unlock()
		case *pb.ServerMessage_Command:
			a.command(b.Command)
		}
	}
}

func (a *Agent) every(ctx context.Context, ms int64, f func()) {
	t := time.NewTicker(time.Duration(ms) * time.Millisecond)
	defer t.Stop()
	for {
		f()
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
	}
}

// send needs a.mu.
func (a *Agent) send(m *pb.AgentMessage) {
	if a.stream == nil {
		return
	}
	a.seq++
	m.Seq, m.SentAtMs = a.seq, time.Now().UnixMilli()
	a.stream.Send(m) // a broken stream ends in Recv
}

func (a *Agent) heartbeat() {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.send(&pb.AgentMessage{Body: &pb.AgentMessage_Heartbeat{Heartbeat: &pb.Heartbeat{LastRttUs: int64(a.rtt * 1000)}}})
}

func (a *Agent) statuses() []*pb.ServiceStatus {
	var out []*pb.ServiceStatus
	for _, n := range []string{"sensor-sim", "nav-core", "motion-mock"} {
		if s := a.services[n]; s != nil {
			out = append(out, &pb.ServiceStatus{Name: s.Name, State: s.State, Pid: s.Pid, SinceMs: s.SinceMs, Restarts: s.Restarts})
		}
	}
	return out
}

func (a *Agent) telemetry() {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.send(&pb.AgentMessage{Body: &pb.AgentMessage_Telemetry{Telemetry: &pb.Telemetry{CpuPercent: a.cpu, MemUsedBytes: a.mem, MemLimitBytes: 512 << 20,
		DiskUsedBytes: 1, DiskTotalBytes: 2, NetRxBytes: a.seq * 100, NetTxBytes: a.seq * 200, Services: a.statuses(),
		Simulated: []*pb.SimulatedReading{{Name: "battery", Value: 80, Unit: "%"}}}}})
}

func (a *Agent) inventory() *pb.Inventory {
	inv := &pb.Inventory{CurrentVersion: a.version, PreviousVersion: a.previous, Services: a.statuses()}
	for v := range a.installed {
		inv.InstalledVersions = append(inv.InstalledVersions, v)
	}
	return inv
}

func (a *Agent) Event(kind, severity, service, experiment string, attrs map[string]string) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.event(time.Now().UnixMilli(), kind, severity, service, experiment, attrs)
}

// event is Event for a caller that holds the lock.
func (a *Agent) event(at int64, kind, severity, service, experiment string, attrs map[string]string) {
	id := store.NewID()
	m := &pb.AgentMessage{Body: &pb.AgentMessage_Event{Event: &pb.DeviceEvent{EventId: id, AtMs: at, Kind: kind, Severity: severity,
		Service: service, ExperimentId: experiment, Attrs: attrs}}}
	a.unacked[id] = m
	a.order = append(a.order, id)
	a.send(m)
}

func (a *Agent) setService(name string, s pb.ServiceState) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.set(time.Now().UnixMilli(), name, s)
}

// change sets the state of a service and reports it in one step, with one time. Between two steps a heartbeat could carry the new state
// long before the event, whenever the computer pauses this process, and the server would measure two different moments.
func (a *Agent) change(name string, s pb.ServiceState, kind, severity string, attrs map[string]string) {
	a.mu.Lock()
	defer a.mu.Unlock()
	at := time.Now().UnixMilli()
	a.set(at, name, s)
	a.event(at, kind, severity, name, "", attrs)
}

func (a *Agent) set(at int64, name string, s pb.ServiceState) {
	if v := a.services[name]; v != nil && v.State != s {
		v.State, v.SinceMs = s, at
	}
}

// Measure sets what the next heartbeats and samples report.
func (a *Agent) Measure(memBytes uint64, rttMs float64) {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.mem, a.rtt = memBytes, rttMs
}

func (a *Agent) FailService(name string) {
	a.change(name, pb.ServiceState_SERVICE_FAILED, "service.failed", "critical", nil)
}

func (a *Agent) finish(id string, s pb.CommandState, msg string, lines ...string) {
	a.mu.Lock()
	defer a.mu.Unlock()
	u := &pb.CommandUpdate{CommandId: id, State: s, Message: msg, AtMs: time.Now().UnixMilli(), LogLines: lines}
	a.results[id] = u
	a.send(&pb.AgentMessage{Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: u}})
}

func (a *Agent) command(c *pb.Command) {
	a.mu.Lock()
	if a.b.IgnoreCommands > 0 {
		a.b.IgnoreCommands--
		a.mu.Unlock()
		return
	}
	if u := a.results[c.CommandId]; u != nil {
		a.send(&pb.AgentMessage{Body: &pb.AgentMessage_CommandUpdate{CommandUpdate: u}})
		a.mu.Unlock()
		return
	}
	a.executed[c.CommandId]++
	life, refuse := a.life, a.b.RefuseFaults
	a.mu.Unlock()
	if time.Now().UnixMilli() > c.ExpiresAtMs {
		a.finish(c.CommandId, pb.CommandState_COMMAND_REJECTED, command.Expired)
		return
	}
	a.finish(c.CommandId, pb.CommandState_COMMAND_ACCEPTED, "")
	switch x := c.Action.(type) {
	case *pb.Command_Service:
		states := map[pb.ServiceAction_Op]pb.ServiceState{pb.ServiceAction_START: pb.ServiceState_SERVICE_HEALTHY, pb.ServiceAction_STOP: pb.ServiceState_SERVICE_STOPPED,
			pb.ServiceAction_RESTART: pb.ServiceState_SERVICE_HEALTHY}
		a.setService(x.Service.Service, states[x.Service.Op])
		a.finish(c.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "done")
	case *pb.Command_GetLogs:
		a.finish(c.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "", "line one", "line two")
	case *pb.Command_Deploy:
		go a.deploy(life, c.CommandId, x.Deploy)
	case *pb.Command_Rollback:
		go a.rollback(c.CommandId, x.Rollback)
	case *pb.Command_InjectFault:
		if refuse || !a.o.Virtual {
			a.finish(c.CommandId, pb.CommandState_COMMAND_REJECTED, "faults are not allowed on this device")
			return
		}
		go a.fault(c.CommandId, x.InjectFault)
	default:
		a.finish(c.CommandId, pb.CommandState_COMMAND_SUCCEEDED, "")
	}
}

func (a *Agent) phase(id string, p pb.DeploymentPhase, msg string) {
	a.mu.Lock()
	defer a.mu.Unlock()
	u := &pb.DeploymentUpdate{DeploymentId: id, Phase: p, Message: msg, AtMs: time.Now().UnixMilli()}
	// Two phases within a millisecond must still be ordered.
	if last := a.deploys[id]; last != nil && u.AtMs <= last.AtMs {
		u.AtMs = last.AtMs + 1
	}
	a.deploys[id] = u
	a.send(&pb.AgentMessage{Body: &pb.AgentMessage_DeploymentUpdate{DeploymentUpdate: u}})
}

func (a *Agent) deploy(life context.Context, cmd string, d *pb.Deploy) {
	end := func(p pb.DeploymentPhase, s pb.CommandState, msg string) {
		a.phase(d.DeploymentId, p, msg)
		a.finish(cmd, s, msg)
	}
	a.phase(d.DeploymentId, pb.DeploymentPhase_DEPLOY_VERIFYING, "")
	if _, err := a.o.Keys.Verify(d.Manifest, d.Signature, d.KeyId); err != nil {
		end(pb.DeploymentPhase_DEPLOY_REJECTED, pb.CommandState_COMMAND_REJECTED, err.Error())
		return
	}
	m, err := release.Parse(d.Manifest)
	if err != nil {
		end(pb.DeploymentPhase_DEPLOY_REJECTED, pb.CommandState_COMMAND_REJECTED, err.Error())
		return
	}
	a.mu.Lock()
	have, skip := a.installed[m.Version], a.b.SkipChecksum
	a.mu.Unlock()
	if !have {
		a.phase(d.DeploymentId, pb.DeploymentPhase_DEPLOY_DOWNLOADING, "")
		var data []byte
		for {
			var final bool
			if data, final, err = a.fetch(life, m, d.DeploymentId, data); final {
				break
			}
			select {
			case <-life.Done():
				return // a real agent continues from its own database after a restart
			case <-time.After(50 * time.Millisecond):
			}
		}
		if err != nil {
			end(pb.DeploymentPhase_DEPLOY_REJECTED, pb.CommandState_COMMAND_FAILED, err.Error())
			return
		}
		if sum := sha256.Sum256(data); hex.EncodeToString(sum[:]) != m.Artifact.SHA256 && !skip {
			end(pb.DeploymentPhase_DEPLOY_REJECTED, pb.CommandState_COMMAND_FAILED, "checksum mismatch")
			return
		}
	}
	time.Sleep(a.o.Step)
	a.phase(d.DeploymentId, pb.DeploymentPhase_DEPLOY_INSTALLING, "")
	time.Sleep(a.o.Step)
	a.phase(d.DeploymentId, pb.DeploymentPhase_DEPLOY_SWITCHING, "")
	a.mu.Lock()
	old, oldPrevious := a.version, a.previous
	a.installed[m.Version] = true
	a.version, a.previous = m.Version, old
	for _, s := range m.Services {
		a.services[s.Name] = &pb.ServiceStatus{Name: s.Name, State: pb.ServiceState_SERVICE_STARTING, Pid: 200, SinceMs: time.Now().UnixMilli()}
	}
	unhealthy := a.b.Unhealthy[m.Version]
	a.mu.Unlock()
	a.phase(d.DeploymentId, pb.DeploymentPhase_DEPLOY_HEALTH_CHECK, "")
	time.Sleep(a.o.Step)
	if m.Notes == "lab:failed-startup" {
		a.Event("service.exited", "warning", "nav-core", "", map[string]string{"exit_code": "3", "exit_signal": "0"})
		unhealthy = true
	}
	if !unhealthy {
		a.allHealthy()
		a.sendInventory()
		end(pb.DeploymentPhase_DEPLOY_SUCCEEDED, pb.CommandState_COMMAND_SUCCEEDED, "")
		return
	}
	a.phase(d.DeploymentId, pb.DeploymentPhase_DEPLOY_ROLLING_BACK, "nav-core did not become healthy")
	time.Sleep(a.o.Step)
	a.mu.Lock()
	a.version, a.previous = old, oldPrevious
	a.mu.Unlock()
	if old == "" {
		end(pb.DeploymentPhase_DEPLOY_FAILED, pb.CommandState_COMMAND_FAILED, "no previous version")
		return
	}
	a.allHealthy()
	a.sendInventory()
	end(pb.DeploymentPhase_DEPLOY_ROLLED_BACK, pb.CommandState_COMMAND_FAILED, "nav-core did not become healthy")
}

func (a *Agent) sendInventory() {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.send(&pb.AgentMessage{Body: &pb.AgentMessage_Inventory{Inventory: a.inventory()}})
}

func (a *Agent) allHealthy() {
	a.mu.Lock()
	defer a.mu.Unlock()
	for _, s := range a.services {
		s.State, s.SinceMs = pb.ServiceState_SERVICE_HEALTHY, time.Now().UnixMilli()
	}
}

func (a *Agent) rollback(cmd string, r *pb.Rollback) {
	a.phase(r.DeploymentId, pb.DeploymentPhase_DEPLOY_ROLLING_BACK, r.Reason)
	time.Sleep(a.o.Step)
	a.mu.Lock()
	if a.previous == "" {
		a.mu.Unlock()
		a.phase(r.DeploymentId, pb.DeploymentPhase_DEPLOY_FAILED, "no previous version")
		a.finish(cmd, pb.CommandState_COMMAND_FAILED, "no previous version")
		return
	}
	a.version, a.previous = a.previous, a.version
	a.mu.Unlock()
	a.allHealthy()
	a.sendInventory()
	a.phase(r.DeploymentId, pb.DeploymentPhase_DEPLOY_ROLLED_BACK, "")
	a.finish(cmd, pb.CommandState_COMMAND_SUCCEEDED, "")
}

// fetch continues a download. It is final when the content is complete or the server refused it.
func (a *Agent) fetch(ctx context.Context, m *release.Manifest, deployment string, have []byte) ([]byte, bool, error) {
	a.mu.Lock()
	a.fetches++
	blocked := a.blocked
	a.mu.Unlock()
	if blocked {
		return have, false, nil
	}
	conn, err := grpc.NewClient(a.o.FleetAddr, grpc.WithTransportCredentials(credentials.NewTLS(a.TLS())))
	if err != nil {
		return have, false, nil
	}
	defer conn.Close()
	st, err := pb.NewFleetClient(conn).FetchArtifact(ctx, &pb.FetchArtifactRequest{Sha256: m.Artifact.SHA256, Offset: uint64(len(have)), DeploymentId: deployment})
	if err != nil {
		return have, false, nil
	}
	for {
		c, err := st.Recv()
		if errors.Is(err, io.EOF) {
			return have, int64(len(have)) >= m.Artifact.Size, nil
		}
		if err != nil {
			if permanent(err) {
				return have, true, err
			}
			return have, false, nil
		}
		if c.Offset != uint64(len(have)) {
			return have, true, errors.New("unexpected offset")
		}
		have = append(have, c.Data...)
	}
}

func (a *Agent) fault(cmd string, f *pb.InjectFault) {
	a.mu.Lock()
	b := a.b
	a.mu.Unlock()
	report := func(kind string) {
		if !b.SilentFaults {
			a.Event(kind, "warning", f.Service, f.ExperimentId, map[string]string{"kind": f.Kind.String(), "at_ms": strconv.FormatInt(time.Now().UnixMilli(), 10),
				"duration_ms": strconv.FormatInt(f.DurationMs, 10)})
		}
	}
	report("fault.injected")
	lasting := time.Duration(f.DurationMs) * time.Millisecond
	set := func(p *float64, v float64) { a.mu.Lock(); *p = v; a.mu.Unlock() }
	switch f.Kind {
	case pb.InjectFault_PROCESS_KILL, pb.InjectFault_PROCESS_HANG:
		kind, state := "service.exited", pb.ServiceState_SERVICE_BACKOFF
		if f.Kind == pb.InjectFault_PROCESS_HANG {
			kind, state = "service.unhealthy", pb.ServiceState_SERVICE_UNHEALTHY
		}
		a.change(f.Service, state, kind, "warning", map[string]string{"exit_signal": "9"})
		if !b.NeverRecover {
			time.Sleep(150 * time.Millisecond)
			a.change(f.Service, pb.ServiceState_SERVICE_HEALTHY, "service.recovered", "info", map[string]string{"down_ms": "150"})
		}
	case pb.InjectFault_NETWORK_LOSS:
		a.Block(true)
		time.Sleep(lasting)
		a.Block(false)
	case pb.InjectFault_NETWORK_DELAY:
		set(&a.rtt, 2+float64(f.Magnitude))
		time.Sleep(lasting)
		set(&a.rtt, 2)
	case pb.InjectFault_CPU_STRESS:
		set(&a.cpu, 5+float64(f.Magnitude))
		time.Sleep(lasting)
		set(&a.cpu, 5)
	case pb.InjectFault_MEMORY_PRESSURE:
		a.mu.Lock()
		a.mem += uint64(f.Magnitude) << 20
		a.mu.Unlock()
		time.Sleep(lasting)
		a.mu.Lock()
		a.mem -= uint64(f.Magnitude) << 20
		a.mu.Unlock()
	case pb.InjectFault_SENSOR_DISCONNECT:
		a.Event("sensor.disconnected", "warning", "sensor-sim", "", nil)
		time.Sleep(lasting)
		report("fault.cleared")
		time.Sleep(a.o.Step) // the monitor notices it a moment later
		a.Event("sensor.reconnected", "info", "sensor-sim", "", nil)
		a.finish(cmd, pb.CommandState_COMMAND_SUCCEEDED, "")
		return
	}
	report("fault.cleared")
	a.finish(cmd, pb.CommandState_COMMAND_SUCCEEDED, "")
}
