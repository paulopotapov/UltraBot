package fleet

import (
	"context"
	"errors"
	"io"
	"log/slog"
	"net"
	"os"
	"path/filepath"
	"regexp"
	"time"

	"github.com/jackc/pgx/v5"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/peer"
	"google.golang.org/grpc/status"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/auth"
	"ultrabotos/fleet-server/internal/pki"
	"ultrabotos/fleet-server/internal/store"
)

var deviceIDRE = regexp.MustCompile(`^[a-z0-9][a-z0-9-]{2,62}$`)

func ValidDeviceID(id string) bool { return deviceIDRE.MatchString(id) }

func hostOf(a net.Addr) string {
	if a == nil {
		return ""
	}
	host, _, err := net.SplitHostPort(a.String())
	if err != nil {
		return a.String()
	}
	return host
}

type EnrollService struct {
	pb.UnimplementedEnrollmentServer
	*Hub
	CA      *pki.CA
	Limiter *auth.Limiter
}

func (h *Hub) auditDevice(ctx context.Context, id, action, outcome, ip, detail string) {
	if err := store.AddAudit(ctx, h.st, store.Audit{Actor: "device:" + store.Clean(id, 64), Role: "device", Action: action,
		Target: store.Clean(id, 64), Outcome: outcome, RemoteIP: ip, Detail: detail}); err != nil {
		slog.Error("write audit", "action", action, "error", err)
	}
}

func (e *EnrollService) Enroll(ctx context.Context, req *pb.EnrollRequest) (*pb.EnrollResponse, error) {
	ip := ""
	if p, ok := peer.FromContext(ctx); ok {
		ip = hostOf(p.Addr)
	}
	if !e.Limiter.Add(ip) {
		return nil, status.Error(codes.ResourceExhausted, "too many enrollment attempts")
	}
	id := req.GetDeviceId()
	refuse := func(code codes.Code, public, detail string) error {
		e.auditDevice(ctx, id, "device.enroll", "denied", ip, detail)
		return status.Error(code, public)
	}
	if !ValidDeviceID(id) {
		return nil, refuse(codes.InvalidArgument, "device id is invalid", "device id is invalid")
	}
	// The certificate request is checked first, so that a mistake there does not consume the token.
	issued, err := e.CA.SignDevice(req.GetCsrDer(), id)
	if err != nil {
		return nil, refuse(codes.InvalidArgument, err.Error(), err.Error())
	}
	errToken := errors.New("token")
	why := ""
	err = e.st.Tx(ctx, func(tx pgx.Tx) error {
		var deviceID string
		var virtual, expired bool
		var group *string
		var usedAt *time.Time
		var createdAt time.Time
		err := tx.QueryRow(ctx, `SELECT device_id,virtual,group_name,used_at,created_at,expires_at <= now() FROM enrollment_tokens WHERE token_hash=$1 FOR UPDATE`,
			auth.HashToken(req.GetEnrollmentToken())).Scan(&deviceID, &virtual, &group, &usedAt, &createdAt, &expired)
		switch {
		case errors.Is(err, pgx.ErrNoRows):
			why = "token is unknown"
		case err != nil:
			return err
		case usedAt != nil:
			why = "token was already used"
		case expired:
			why = "token has expired"
		case deviceID != id:
			why = "token belongs to another device"
		}
		if why != "" {
			return errToken
		}
		if _, err := tx.Exec(ctx, `UPDATE enrollment_tokens SET used_at=now() WHERE token_hash=$1`, auth.HashToken(req.GetEnrollmentToken())); err != nil {
			return err
		}
		i := req.GetInfo()
		// A token from before the revocation may be in the wrong hands with the device, so it does not undo it.
		tag, err := tx.Exec(ctx, `INSERT INTO devices(id,display_name,group_name,profile,virtual,reported_virtual,agent_version,os,kernel,arch,enrolled_at,cert_serial,cert_not_after)
			VALUES ($1,$1,$2,$3,$4,$5,$6,$7,$8,$9,now(),$10,$11)
			ON CONFLICT (id) DO UPDATE SET group_name=COALESCE(EXCLUDED.group_name,devices.group_name), profile=EXCLUDED.profile, virtual=EXCLUDED.virtual,
			reported_virtual=EXCLUDED.reported_virtual, agent_version=EXCLUDED.agent_version, os=EXCLUDED.os, kernel=EXCLUDED.kernel, arch=EXCLUDED.arch,
			enrolled_at=now(), cert_serial=EXCLUDED.cert_serial, cert_not_after=EXCLUDED.cert_not_after, revoked_at=NULL
			WHERE devices.revoked_at IS NULL OR devices.revoked_at < $12`,
			id, group, store.Clean(i.GetProfile(), 64), virtual, i.GetVirtual(), store.Clean(i.GetAgentVersion(), 32), store.Clean(i.GetOs(), 128),
			store.Clean(i.GetKernel(), 128), store.Clean(i.GetArch(), 32), issued.Serial, issued.NotAfter, createdAt)
		if err == nil && tag.RowsAffected() == 0 {
			why = "token is older than the revocation of the device"
			return errToken
		}
		return err
	})
	if errors.Is(err, errToken) {
		// One answer for every token problem: the caller must not learn which tokens exist.
		return nil, refuse(codes.PermissionDenied, "enrollment token is not valid", why)
	}
	if err != nil {
		slog.Error("enroll", "device", id, "error", err)
		return nil, status.Error(codes.Unavailable, "temporary server error")
	}
	e.Disconnect(id, "device enrolled again")
	e.auditDevice(ctx, id, "device.enroll", "success", ip, "certificate "+issued.Serial)
	e.PublishDevice(ctx, id)
	return &pb.EnrollResponse{CertificatePem: issued.PEM, CaPem: e.CA.CertPEM}, nil
}

func ArtifactPath(dir, sha string) string { return filepath.Join(dir, sha+".tar.gz") }

const (
	chunkSize = 64 << 10
	recheck   = time.Second // a download ends this soon after the permission for it
)

// fetchable finds the artifact of a deployment that is active on the calling device. A withdrawn release is served to
// the lab only, which uses it to fail on purpose.
func (h *Hub) fetchable(ctx context.Context, req *pb.FetchArtifactRequest) (d *store.Device, sha string, size int64, err error) {
	if d, err = h.identify(ctx); err != nil {
		return
	}
	if !store.ValidID(req.GetDeploymentId()) {
		return nil, "", 0, status.Error(codes.InvalidArgument, "deployment id is invalid")
	}
	var withdrawn bool
	err = h.st.QueryRow(ctx, `SELECT r.sha256, r.size, NOT r.signature_valid OR r.status <> 'available' AND p.experiment_id IS NULL
		FROM deployment_targets t JOIN deployments p ON p.id=t.deployment_id JOIN releases r ON r.version=p.version
		WHERE t.deployment_id=$1 AND t.device_id=$2 AND t.active AND r.sha256=$3`, req.GetDeploymentId(), d.ID, req.GetSha256()).Scan(&sha, &size, &withdrawn)
	why := ""
	switch {
	case errors.Is(err, pgx.ErrNoRows):
		why = "no active deployment of this artifact for this device"
	case err != nil:
		slog.Error("fetch artifact", "device", d.ID, "error", err)
		return nil, "", 0, status.Error(codes.Unavailable, "temporary server error")
	case withdrawn:
		why = "the release is quarantined or its signature is not valid"
	}
	if why != "" {
		_, ip, _ := peerCertificate(ctx)
		h.deny(ctx, d.ID, "artifact.fetch", ip, why)
		return nil, "", 0, status.Error(codes.PermissionDenied, why)
	}
	return d, sha, size, nil
}

// FetchArtifact streams an artifact and keeps checking that the device may have it.
func (f *FleetService) FetchArtifact(req *pb.FetchArtifactRequest, stream pb.Fleet_FetchArtifactServer) error {
	h, ctx := f.Hub, stream.Context()
	d, sha, size, err := h.fetchable(ctx, req)
	if err != nil {
		return err
	}
	checked := time.Now()
	if req.GetOffset() > uint64(size) {
		return status.Error(codes.OutOfRange, "offset is past the end")
	}
	file, err := os.Open(ArtifactPath(h.cfg.ArtifactsDir, sha))
	if err != nil {
		slog.Error("open artifact", "sha256", sha, "error", err)
		return status.Error(codes.Internal, "artifact is not available")
	}
	defer file.Close()
	if _, err := file.Seek(int64(req.GetOffset()), io.SeekStart); err != nil {
		return status.Error(codes.Internal, "artifact is not available")
	}
	experiment, corrupt := h.Lab.CorruptStream(ctx, d.ID, req.GetDeploymentId())
	buf := make([]byte, chunkSize)
	for offset := req.GetOffset(); ; {
		n, err := io.ReadFull(file, buf)
		if n > 0 {
			if time.Since(checked) > recheck {
				if _, _, _, err := h.fetchable(ctx, req); err != nil {
					return err
				}
				checked = time.Now()
			}
			if corrupt {
				// Only this copy in memory changes; the stored artifact stays intact.
				for i := 0; i < min(n, 16); i++ {
					buf[n/2-min(n, 16)/2+i] ^= 0xff
				}
				if err := h.Record(ctx, &store.Event{DeviceID: &d.ID, Kind: "experiment.artifact_corrupted", Severity: "warning", ExperimentID: experiment,
					Message: "bytes flipped in the download stream", Attrs: map[string]string{"deployment_id": req.GetDeploymentId()}}); err != nil {
					return status.Error(codes.Unavailable, "temporary server error")
				}
				corrupt = false
			}
			if err := stream.Send(&pb.ArtifactChunk{Offset: offset, Data: buf[:n]}); err != nil {
				return err
			}
			h.met.ArtifactBytes(n)
			offset += uint64(n)
		}
		if err == io.EOF || err == io.ErrUnexpectedEOF {
			return nil
		}
		if err != nil {
			return status.Error(codes.Internal, "artifact cannot be read")
		}
	}
}
