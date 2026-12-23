-- A value that was not measured is null, never 0.
ALTER TABLE telemetry ALTER cpu_percent DROP NOT NULL, ALTER rx_bps DROP NOT NULL, ALTER tx_bps DROP NOT NULL;

-- Set while the devices of a deployment are to return to their previous version, also those that report later.
ALTER TABLE deployments ADD withdrawn boolean NOT NULL DEFAULT false;
UPDATE deployments SET withdrawn = true WHERE auto_rollback OR state IN ('rolling_back','rolled_back');

-- Recovery from a fault that lasts until its timer ends counts from that end, no longer from the detection.
UPDATE experiments SET recovery_ms = CASE WHEN recovered_at >= cleared_at THEN trunc(1000 * extract(epoch FROM recovered_at - cleared_at))::bigint END
  WHERE kind IN ('network_loss','network_delay','cpu_stress','memory_pressure','sensor_disconnect') AND state <> 'running';

-- Retention deletes a finished experiment or deployment together with what belongs to it.
ALTER TABLE deployments DROP CONSTRAINT deployments_experiment_id_fkey,
  ADD FOREIGN KEY (experiment_id) REFERENCES experiments ON DELETE CASCADE;
ALTER TABLE experiments DROP CONSTRAINT experiments_deployment_id_fkey,
  ADD FOREIGN KEY (deployment_id) REFERENCES deployments ON DELETE SET NULL;
ALTER TABLE commands DROP CONSTRAINT commands_deployment_id_fkey, DROP CONSTRAINT commands_experiment_id_fkey,
  ADD FOREIGN KEY (deployment_id) REFERENCES deployments ON DELETE CASCADE,
  ADD FOREIGN KEY (experiment_id) REFERENCES experiments ON DELETE CASCADE;
CREATE INDEX commands_deployment ON commands (deployment_id);
CREATE INDEX commands_experiment ON commands (experiment_id);
