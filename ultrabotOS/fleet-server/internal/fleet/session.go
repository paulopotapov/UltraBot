package fleet

import (
	"context"
	"crypto/x509"
	"encoding/json"
	"log/slog"
	"slices"
	"sync"
	"time"

	"github.com/jackc/pgx/v5"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials"
	"google.golang.org/grpc/peer"
	"google.golang.org/grpc/status"
	"google.golang.org/protobuf/proto"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/store"
)

type FleetService struct {
	pb.UnimplementedFleetServer
	*Hub
}

type session struct {
	out    chan *pb.ServerMessage
	kick   chan struct{}
	done   chan struct{}
	once   sync.Once
	reason string
	acked  bool // a heartbeat of this stream was answered; guarded by device.mu
}

func (s *session) close(reason string) {
	s.once.Do(func() { s.reason = reason; close(s.done) })
}

func (s *session) closed() bool {
	select {
	case <-s.done:
		return true
	default:
		return false
	}
}

func (s *session) send(m *pb.ServerMessage) {
	select {
	case s.out <- m:
	case <-s.done:
	default:
		// The peer stopped reading. Everything important is resent on the next stream.
		s.close("receiver is too slow")
	}
}

// identify maps the verified client certificate to an enrolled, not revoked device.
func (h *Hub) identify(ctx context.Context) (*store.Device, error) {
	cert, ip, err := peerCertificate(ctx)
	if err != nil {
		return nil, err
	}
	id := cert.Subject.CommonName
	d, err := store.GetDevice(ctx, h.st, id)
	if err != nil {
		slog.Error("load device", "device", id, "error", err)
		return nil, status.Error(codes.Unavailable, "try again")
	}
	refuse := func(why string) error {
		h.deny(ctx, id, "device.connect", ip, why+" (certificate "+cert.SerialNumber.Text(16)+")")
		return status.Error(codes.PermissionDenied, why)
	}
	switch {
	case d == nil:
		return nil, refuse("device is not known")
	case d.RevokedAt != nil:
		return nil, refuse("device is revoked")
	case d.CertSerial != cert.SerialNumber.Text(16):
		return nil, refuse("certificate was replaced by a newer enrollment")
	}
	return d, nil
}

func peerCertificate(ctx context.Context) (*x509.Certificate, string, error) {
	p, ok := peer.FromContext(ctx)
	if !ok {
		return nil, "", status.Error(codes.Unauthenticated, "client certificate required")
	}
	info, ok := p.AuthInfo.(credentials.TLSInfo)
	if !ok || len(info.State.VerifiedChains) == 0 || len(info.State.VerifiedChains[0]) == 0 {
		return nil, "", status.Error(codes.Unauthenticated, "client certificate required")
	}
	return info.State.VerifiedChains[0][0], hostOf(p.Addr), nil
}

func (f *FleetService) Connect(stream pb.Fleet_ConnectServer) error {
	h, ctx := f.Hub, stream.Context()
	rec, err := h.identify(ctx)
	if err != nil {
		return err
	}
	s := &session{out: make(chan *pb.ServerMessage, 256), kick: make(chan struct{}, 1), done: make(chan struct{})}
	defer s.close("stream ended")

	recvErr := make(chan error, 1)
	in := make(chan *pb.AgentMessage)
	go func() {
		for {
			m, err := stream.Recv()
			if err != nil {
				recvErr <- err
				return
			}
			select {
			case in <- m:
			case <-s.done:
				return
			}
		}
	}()

	var first *pb.AgentMessage
	select {
	case first = <-in:
	case err := <-recvErr:
		return err
	case <-time.After(10 * time.Second):
		return status.Error(codes.DeadlineExceeded, "hello expected")
	}
	if first.GetHello().GetInfo() == nil {
		return status.Error(codes.InvalidArgument, "the first message must be hello")
	}
	d := h.device(rec.ID)
	defer h.detach(d, s) // also when attach fails half way
	if err := h.attach(ctx, d, s, first); err != nil {
		return err
	}

	sendErr := make(chan error, 1)
	go func() {
		var seq uint64
		for {
			select {
			case <-s.done:
				return
			case m := <-s.out:
				seq++
				m.Seq, m.SentAtMs = seq, time.Now().UnixMilli()
				if err := stream.Send(m); err != nil {
					sendErr <- err
					return
				}
			}
		}
	}()

	if err := h.dispatch(ctx, d, s, true); err != nil {
		slog.Error("dispatch commands", "device", d.id, "error", err)
	}
	resend := time.NewTicker(h.cfg.Resend)
	defer resend.Stop()
	for {
		var err error
		select {
		case <-s.done:
			return status.Error(codes.Aborted, s.reason)
		case <-ctx.Done():
			return ctx.Err()
		case err := <-recvErr:
			return err
		case err := <-sendErr:
			return err
		case m := <-in:
			err = h.receive(ctx, d, s, m)
		case <-s.kick:
			err = h.dispatch(ctx, d, s, false)
		case <-resend.C:
			err = h.dispatch(ctx, d, s, true)
		}
		if err != nil {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			// Without a working database nothing may be acknowledged; the agent reconnects and resends.
			slog.Error("device message", "device", d.id, "error", err)
			return status.Error(codes.Unavailable, "temporary server error")
		}
	}
}

// attach makes this stream the only active one and reconciles the state reported in Hello.
func (h *Hub) attach(ctx context.Context, d *device, s *session, m *pb.AgentMessage) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	hello, info := m.GetHello(), m.GetHello().GetInfo()
	boot := store.Clean(info.GetBootId(), 64)
	if boot == "" || m.GetSeq() == 0 {
		return status.Error(codes.InvalidArgument, "hello needs a boot id and a sequence number")
	}
	// The certificate may have been revoked or replaced since the stream was opened. See Disconnect.
	if _, err := h.identify(ctx); err != nil {
		return err
	}
	now := time.Now().UTC()
	started := min(info.GetStartedAtMs(), now.UnixMilli()) // a start in the future would lock out every later process
	if boot == d.bootID && m.GetSeq() <= d.seq {
		h.met.Ignored("stale_hello")
		return status.Error(codes.FailedPrecondition, "stale hello: its sequence number was already used")
	}
	if boot != d.bootID && d.sess.Load() != nil && started < d.bootStart {
		h.met.Ignored("stale_hello")
		return status.Error(codes.FailedPrecondition, "stale hello: a newer agent process is connected")
	}
	if old := d.sess.Swap(s); old != nil {
		old.close("replaced by a newer stream")
		h.met.Replaced()
	}
	if boot != d.bootID {
		d.sample = nil // its counters may have started again
	}
	d.revoked = false
	d.bootID, d.bootStart, d.seq = boot, started, m.GetSeq()
	d.rtt, d.rttFresh = nil, false
	d.lastSeen.Store(now.UnixNano())
	h.met.Session()

	fail := func(err error) error {
		slog.Error("reconcile device", "device", d.id, "error", err)
		return status.Error(codes.Unavailable, "temporary server error")
	}
	if _, err := h.st.Exec(ctx, `UPDATE devices SET agent_version=$2,os=$3,kernel=$4,arch=$5,profile=$6,reported_virtual=$7,boot_id=$8,
		boot_started_ms=$9,last_seq=$10,last_seen_at=$11 WHERE id=$1`, d.id, store.Clean(info.GetAgentVersion(), 32), store.Clean(info.GetOs(), 128),
		store.Clean(info.GetKernel(), 128), store.Clean(info.GetArch(), 32), store.Clean(info.GetProfile(), 64), info.GetVirtual(), boot,
		d.bootStart, i64(d.seq), now); err != nil {
		return fail(err)
	}
	s.send(&pb.ServerMessage{Body: &pb.ServerMessage_Welcome{Welcome: &pb.Welcome{
		HeartbeatIntervalMs: h.cfg.Heartbeat.Milliseconds(), TelemetryIntervalMs: h.cfg.Telemetry.Milliseconds()}}})
	if err := h.Record(ctx, &store.Event{DeviceID: &d.id, Kind: "device.connected", Message: "stream opened",
		Attrs: map[string]string{"boot_id": boot, "agent_version": store.Clean(info.GetAgentVersion(), 32)}}); err != nil {
		return fail(err)
	}
	if err := h.inventory(ctx, d, hello.GetInventory(), now); err != nil {
		return fail(err)
	}
	if err := h.markOnline(ctx, d, now); err != nil {
		return fail(err)
	}
	h.PublishDevice(ctx, d.id)
	return nil
}

func (h *Hub) detach(d *device, s *session) {
	if d.sess.CompareAndSwap(s, nil) {
		d.endedAt.Store(time.Now().UnixNano())
	}
}

func (h *Hub) receive(ctx context.Context, d *device, s *session, m *pb.AgentMessage) error {
	d.mu.Lock()
	defer d.mu.Unlock()
	if d.sess.Load() != s || s.closed() {
		return nil // a newer stream took over while this message waited, or this one was refused
	}
	now := time.Now().UTC()
	d.lastSeen.Store(now.UnixNano())
	// The time the database took is not silence of the device.
	defer func() { d.lastSeen.Store(time.Now().UnixNano()) }()
	stale := m.GetSeq() <= d.seq
	if stale {
		h.met.Ignored("sequence")
	} else {
		d.seq = m.GetSeq()
	}
	if !d.online {
		if err := h.markOnline(ctx, d, now); err != nil {
			return err
		}
		h.PublishDevice(ctx, d.id)
	}
	switch b := m.GetBody().(type) {
	// Events and command results carry their own identity. Processing one twice changes nothing, and refusing to
	// acknowledge an old one would make the agent resend it forever, so the sequence check does not apply.
	case *pb.AgentMessage_Event:
		return h.deviceEvent(ctx, d, s, b.Event, now)
	case *pb.AgentMessage_CommandUpdate:
		return h.ackCommand(ctx, d, s, b.CommandUpdate)
	}
	if stale {
		return nil
	}
	switch b := m.GetBody().(type) {
	case *pb.AgentMessage_Heartbeat:
		s.send(&pb.ServerMessage{Body: &pb.ServerMessage_HeartbeatAck{HeartbeatAck: &pb.HeartbeatAck{HeartbeatSeq: m.GetSeq()}}})
		// The first heartbeat of a stream follows no answer on it; its value would be from the stream before.
		if us := b.Heartbeat.GetLastRttUs(); s.acked && us > 0 && us < 600_000_000 {
			d.rtt, d.rttFresh = ptr(float64(us)/1000), true
			h.met.RTT(d.id, *d.rtt)
			h.Lab.OnRTT(ctx, d.id, *d.rtt)
		}
		s.acked = true
		_, err := h.st.Exec(ctx, `UPDATE devices SET last_seen_at=$2,last_seq=$3,rtt_ms=$4 WHERE id=$1`, d.id, now, i64(d.seq), d.rtt)
		return err
	case *pb.AgentMessage_Telemetry:
		return h.telemetry(ctx, d, b.Telemetry, now)
	case *pb.AgentMessage_Inventory:
		err := h.inventory(ctx, d, b.Inventory, now)
		h.PublishDevice(ctx, d.id)
		return err
	case *pb.AgentMessage_DeploymentUpdate:
		return h.deploymentUpdate(ctx, d, b.DeploymentUpdate, false)
	}
	return nil
}

func (h *Hub) ackCommand(ctx context.Context, d *device, s *session, u *pb.CommandUpdate) error {
	if err := h.commandUpdate(ctx, d, u); err != nil {
		return err
	}
	s.send(&pb.ServerMessage{Body: &pb.ServerMessage_CommandUpdateAck{CommandUpdateAck: &pb.CommandUpdateAck{CommandId: u.GetCommandId(), State: u.GetState()}}})
	return nil
}

func (h *Hub) deviceEvent(ctx context.Context, d *device, s *session, in *pb.DeviceEvent, now time.Time) error {
	id := store.Clean(in.GetEventId(), 64)
	ack := func() {
		s.send(&pb.ServerMessage{Body: &pb.ServerMessage_EventAck{EventAck: &pb.EventAck{EventIds: []string{in.GetEventId()}}}})
	}
	if id == "" || id != in.GetEventId() || !deviceEventKind(in.GetKind()) {
		h.met.Ignored("event_kind")
		slog.Warn("event refused", "device", d.id, "kind", store.Clean(in.GetKind(), 64))
		ack() // it will never become valid, so the agent must not keep it
		return nil
	}
	e := &store.Event{ID: id, DeviceID: &d.id, At: fromMs(in.GetAtMs(), now), ReceivedAt: now, Kind: in.GetKind(), Severity: "info",
		Service: store.Clean(in.GetService(), 64), ExperimentID: store.Clean(in.GetExperimentId(), 64), Message: store.Clean(in.GetMessage(), 1024),
		Attrs: map[string]string{}, Source: "device"}
	if v := in.GetSeverity(); v == "warning" || v == "critical" {
		e.Severity = v
	}
	for k, v := range in.GetAttrs() {
		if len(e.Attrs) < 32 {
			e.Attrs[store.Clean(k, 64)] = store.Clean(v, 512)
		}
	}
	var up *bool
	if e.Service != "" {
		switch e.Kind {
		case "service.exited", "service.unhealthy", "service.failed", "service.stopped":
			up = ptr(false)
		case "service.recovered":
			up = ptr(true)
		}
	}
	fresh := false
	err := h.st.Tx(ctx, func(tx pgx.Tx) (err error) {
		if fresh, err = store.AddEvent(ctx, tx, e); err != nil || !fresh || up == nil {
			return err
		}
		return store.LogHealth(ctx, tx, d.id, e.Service, e.At, up)
	})
	if err != nil {
		return err
	}
	if fresh {
		if up != nil {
			d.mark(e.Service, e.At, up)
		}
		h.recorded(e)
	}
	ack()
	return nil
}

func (h *Hub) deploymentUpdate(ctx context.Context, d *device, u *pb.DeploymentUpdate, replayed bool) error {
	states := map[pb.DeploymentPhase]string{pb.DeploymentPhase_DEPLOY_VERIFYING: "verifying", pb.DeploymentPhase_DEPLOY_DOWNLOADING: "downloading",
		pb.DeploymentPhase_DEPLOY_INSTALLING: "installing", pb.DeploymentPhase_DEPLOY_SWITCHING: "switching",
		pb.DeploymentPhase_DEPLOY_HEALTH_CHECK: "health_check", pb.DeploymentPhase_DEPLOY_SUCCEEDED: "succeeded",
		pb.DeploymentPhase_DEPLOY_REJECTED: "rejected", pb.DeploymentPhase_DEPLOY_ROLLING_BACK: "rolling_back",
		pb.DeploymentPhase_DEPLOY_ROLLED_BACK: "rolled_back", pb.DeploymentPhase_DEPLOY_FAILED: "failed"}
	state := states[u.GetPhase()]
	if state == "" || !store.ValidID(u.GetDeploymentId()) {
		return nil
	}
	version, err := h.Dep.ApplyUpdate(ctx, d.id, Update{DeploymentID: u.GetDeploymentId(), State: state, Message: store.Clean(u.GetMessage(), 1024),
		AtMs: u.GetAtMs(), BytesDone: i64(u.GetBytesDone()), BytesTotal: i64(u.GetBytesTotal()), Replayed: replayed})
	if err == nil && version != "" {
		d.version = version
	}
	return err
}

func (h *Hub) inventory(ctx context.Context, d *device, inv *pb.Inventory, now time.Time) error {
	if inv == nil {
		return nil
	}
	d.version = store.Clean(inv.GetCurrentVersion(), 32)
	if err := h.setServices(ctx, d, services(inv.GetServices(), h.critical(d.version), now)); err != nil {
		return err
	}
	if _, err := h.st.Exec(ctx, `UPDATE devices SET current_version=$2,previous_version=$3,installed_versions=$4,services=$5,health=$6 WHERE id=$1`,
		d.id, d.version, store.Clean(inv.GetPreviousVersion(), 32), versions(inv.GetInstalledVersions()), d.services, d.health); err != nil {
		return err
	}
	// Hello lists results in short form, without log lines. They are not acknowledged here, so the device also sends the full ones.
	for _, c := range inv.GetRecentCommands() {
		if err := h.commandUpdate(ctx, d, c); err != nil {
			return err
		}
	}
	for _, u := range inv.GetRecentDeployments() {
		if err := h.deploymentUpdate(ctx, d, u, true); err != nil {
			return err
		}
	}
	h.Dep.Wake()
	return nil
}

func (h *Hub) setServices(ctx context.Context, d *device, ss []store.Service) error {
	d.services = ss
	if old := d.health; old != Health(ss) {
		d.health = Health(ss)
		h.Dep.Wake()
	}
	return h.observeServices(ctx, d, ss)
}

func (h *Hub) telemetry(ctx context.Context, d *device, t *pb.Telemetry, now time.Time) error {
	cur := &store.Sample{At: now, CPUPercent: measured(t.GetCpuPercent()), MemUsedBytes: i64(t.GetMemUsedBytes()), MemLimitBytes: i64(t.GetMemLimitBytes()),
		DiskUsedBytes: i64(t.GetDiskUsedBytes()), DiskTotalBytes: i64(t.GetDiskTotalBytes()), RxBytes: i64(t.GetNetRxBytes()),
		TxBytes: i64(t.GetNetTxBytes()), Load1: num(t.GetLoad1()), ProcessCount: t.GetProcessCount()}
	if p := d.sample; p != nil && cur.RxBytes >= p.RxBytes && cur.TxBytes >= p.TxBytes {
		if sec := now.Sub(p.At).Seconds(); sec > 0.05 {
			cur.RxBps, cur.TxBps = ptr(float64(cur.RxBytes-p.RxBytes)*8/sec), ptr(float64(cur.TxBytes-p.TxBytes)*8/sec)
		}
	}
	d.sample = cur
	if err := h.setServices(ctx, d, services(t.GetServices(), h.critical(d.version), now)); err != nil {
		return err
	}
	raw, err := json.Marshal(cur)
	if err != nil {
		return err
	}
	if _, err := h.st.Exec(ctx, `UPDATE devices SET telemetry=$2,services=$3,simulated=$4,health=$5,last_seen_at=$6,last_seq=$7 WHERE id=$1`,
		d.id, json.RawMessage(raw), d.services, readings(t.GetSimulated()), d.health, now, i64(d.seq)); err != nil {
		return err
	}
	rtt := d.rtt
	if !d.rttFresh {
		rtt = nil // nothing was measured since the last row
	}
	d.rttFresh = false
	if _, err := h.st.Exec(ctx, `INSERT INTO telemetry VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9,$10) ON CONFLICT DO NOTHING`, d.id, now, cur.CPUPercent,
		cur.MemUsedBytes, cur.MemLimitBytes, cur.DiskUsedBytes, cur.DiskTotalBytes, cur.RxBps, cur.TxBps, rtt); err != nil {
		return err
	}
	h.met.Telemetry(d.id, cur.CPUPercent, cur.MemUsedBytes, cur.MemLimitBytes)
	h.Lab.OnTelemetry(ctx, d.id, Measurement{cur.CPUPercent, cur.MemUsedBytes, d.health, d.version})
	h.PublishDevice(ctx, d.id)
	return nil
}

// dispatch sends new commands, and with all also every unfinished one that was not sent a moment ago.
func (h *Hub) dispatch(ctx context.Context, d *device, s *session, all bool) error {
	if d.sess.Load() != s {
		return nil
	}
	cs, err := store.Many[store.Command](ctx, h.st, `WITH due AS (
			SELECT id FROM commands WHERE device_id=$1 AND expires_at > now() AND (state='pending' OR $2 AND state IN ('sent','accepted'))
			ORDER BY created_at LIMIT 100 FOR UPDATE)
		UPDATE commands c SET state = CASE WHEN c.state='pending' THEN 'sent' ELSE c.state END, sent_at=COALESCE(sent_at,now()),
			last_sent_at=now(), attempts=attempts+1 FROM due WHERE c.id=due.id RETURNING c.*`, d.id, all)
	if err != nil {
		return err
	}
	// RETURNING does not keep the order of the inner query, and "stop, start" must not become "start, stop".
	slices.SortStableFunc(cs, func(a, b store.Command) int { return a.CreatedAt.Compare(b.CreatedAt) })
	for i := range cs {
		m := &pb.Command{}
		if err := proto.Unmarshal(cs[i].Payload, m); err != nil {
			return err
		}
		s.send(&pb.ServerMessage{Body: &pb.ServerMessage_Command{Command: m}})
		if cs[i].Attempts == 1 {
			h.bus.Publish("command", &cs[i])
		}
	}
	return nil
}
