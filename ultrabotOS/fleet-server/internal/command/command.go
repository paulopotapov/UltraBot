// Package command builds the persistent form of the commands in the protocol's allowlist.
package command

import (
	"encoding/json"
	"fmt"
	"time"

	"google.golang.org/protobuf/proto"

	pb "ultrabotos/fleet-server/gen/ultrabotosv1"
	"ultrabotos/fleet-server/internal/store"
)

func build(device, actor, kind string, ttl time.Duration, params any, set func(*pb.Command)) *store.Command {
	c := &store.Command{ID: store.NewID(), DeviceID: device, Kind: kind, CreatedBy: actor,
		ExpiresAt: time.Now().UTC().Add(ttl).Truncate(time.Millisecond)}
	msg := &pb.Command{CommandId: c.ID, ExpiresAtMs: c.ExpiresAt.UnixMilli()}
	set(msg)
	var err error
	if c.Params, err = json.Marshal(params); err != nil {
		panic(err) // params are always plain maps
	}
	if c.Payload, err = proto.Marshal(msg); err != nil {
		panic(err)
	}
	return c
}

type M = map[string]any

// Expired is how a device refuses a command that came too late. It says something about the delivery, not about the content.
const Expired = "command expired before it arrived"

func Service(device, actor, op, service string, ttl time.Duration) (*store.Command, error) {
	ops := map[string]pb.ServiceAction_Op{"start": pb.ServiceAction_START, "stop": pb.ServiceAction_STOP, "restart": pb.ServiceAction_RESTART}
	o, ok := ops[op]
	if !ok {
		return nil, fmt.Errorf("unknown service operation %q", op)
	}
	return build(device, actor, "service", ttl, M{"op": op, "service": service}, func(c *pb.Command) {
		c.Action = &pb.Command_Service{Service: &pb.ServiceAction{Op: o, Service: service}}
	}), nil
}

func GetLogs(device, actor, service string, lines uint32, ttl time.Duration) *store.Command {
	return build(device, actor, "get_logs", ttl, M{"service": service, "max_lines": lines}, func(c *pb.Command) {
		c.Action = &pb.Command_GetLogs{GetLogs: &pb.GetLogs{Service: service, MaxLines: lines}}
	})
}

func Deploy(device, actor, deploymentID, version string, manifest, sig []byte, keyID string, healthTimeoutMS int64, ttl time.Duration) *store.Command {
	c := build(device, actor, "deploy", ttl, M{"deployment_id": deploymentID, "version": version}, func(c *pb.Command) {
		c.Action = &pb.Command_Deploy{Deploy: &pb.Deploy{DeploymentId: deploymentID, Manifest: manifest, Signature: sig,
			KeyId: keyID, HealthTimeoutMs: healthTimeoutMS}}
	})
	c.DeploymentID = &deploymentID
	return c
}

func Rollback(device, actor, deploymentID, reason string, ttl time.Duration) *store.Command {
	c := build(device, actor, "rollback", ttl, M{"deployment_id": deploymentID, "reason": reason}, func(c *pb.Command) {
		c.Action = &pb.Command_Rollback{Rollback: &pb.Rollback{DeploymentId: deploymentID, Reason: reason}}
	})
	c.DeploymentID = &deploymentID
	return c
}

var FaultKinds = map[string]pb.InjectFault_Kind{
	"process_kill": pb.InjectFault_PROCESS_KILL, "process_hang": pb.InjectFault_PROCESS_HANG,
	"network_loss": pb.InjectFault_NETWORK_LOSS, "network_delay": pb.InjectFault_NETWORK_DELAY,
	"cpu_stress": pb.InjectFault_CPU_STRESS, "memory_pressure": pb.InjectFault_MEMORY_PRESSURE,
	"sensor_disconnect": pb.InjectFault_SENSOR_DISCONNECT,
}

func InjectFault(x *store.Experiment, ttl time.Duration) *store.Command {
	c := build(x.Device(), x.CreatedBy, "inject_fault", ttl, M{"experiment_id": x.ID, "kind": x.Kind, "service": x.Service,
		"duration_ms": x.DurationMs, "magnitude": x.Magnitude}, func(c *pb.Command) {
		c.Action = &pb.Command_InjectFault{InjectFault: &pb.InjectFault{ExperimentId: x.ID, Kind: FaultKinds[x.Kind], Service: x.Service,
			DurationMs: x.DurationMs, Magnitude: uint32(x.Magnitude)}}
	})
	c.ExperimentID = &x.ID
	return c
}

func CancelFault(x *store.Experiment, actor string, ttl time.Duration) *store.Command {
	c := build(x.Device(), actor, "cancel_fault", ttl, M{"experiment_id": x.ID}, func(c *pb.Command) {
		c.Action = &pb.Command_CancelFault{CancelFault: &pb.CancelFault{ExperimentId: x.ID}}
	})
	c.ExperimentID = &x.ID
	return c
}
