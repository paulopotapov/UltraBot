CREATE TABLE users (
  username      text PRIMARY KEY,
  password_hash text NOT NULL,
  role          text NOT NULL CHECK (role IN ('viewer','operator','admin')),
  disabled      boolean NOT NULL DEFAULT false,
  created_at    timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE sessions (
  token_hash bytea PRIMARY KEY,
  username   text NOT NULL REFERENCES users ON DELETE CASCADE,
  kind       text NOT NULL CHECK (kind IN ('cookie','bearer')),
  created_at timestamptz NOT NULL DEFAULT now(),
  expires_at timestamptz NOT NULL
);

CREATE TABLE device_groups (
  name       text PRIMARY KEY,
  created_by text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now()
);
CREATE TABLE devices (
  id                 text PRIMARY KEY,
  display_name       text NOT NULL,
  group_name         text REFERENCES device_groups ON DELETE SET NULL,
  profile            text NOT NULL DEFAULT '',
  virtual            boolean NOT NULL,
  reported_virtual   boolean NOT NULL DEFAULT false,
  status             text NOT NULL DEFAULT 'never' CHECK (status IN ('online','offline','never')),
  health             text NOT NULL DEFAULT 'unknown' CHECK (health IN ('healthy','degraded','failed','unknown')),
  current_version    text NOT NULL DEFAULT '',
  previous_version   text NOT NULL DEFAULT '',
  installed_versions jsonb NOT NULL DEFAULT '[]',
  agent_version      text NOT NULL DEFAULT '',
  os                 text NOT NULL DEFAULT '',
  kernel             text NOT NULL DEFAULT '',
  arch               text NOT NULL DEFAULT '',
  boot_id            text NOT NULL DEFAULT '',
  boot_started_ms    bigint NOT NULL DEFAULT 0,
  last_seq           bigint NOT NULL DEFAULT 0,
  rtt_ms             double precision,
  telemetry          jsonb NOT NULL DEFAULT '{}',
  services           jsonb NOT NULL DEFAULT '[]',
  simulated          jsonb NOT NULL DEFAULT '[]',
  enrolled_at        timestamptz,
  last_seen_at       timestamptz,
  cert_serial        text NOT NULL DEFAULT '',
  cert_not_after     timestamptz,
  revoked_at         timestamptz
);
CREATE TABLE enrollment_tokens (
  token_hash bytea PRIMARY KEY,
  device_id  text NOT NULL,
  virtual    boolean NOT NULL,
  group_name text REFERENCES device_groups ON DELETE SET NULL,
  created_by text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  expires_at timestamptz NOT NULL,
  used_at    timestamptz
);

CREATE TABLE telemetry (
  device_id        text NOT NULL REFERENCES devices ON DELETE CASCADE,
  at               timestamptz NOT NULL,
  cpu_percent      double precision NOT NULL,
  mem_used_bytes   bigint NOT NULL,
  mem_limit_bytes  bigint NOT NULL,
  disk_used_bytes  bigint NOT NULL,
  disk_total_bytes bigint NOT NULL,
  rx_bps           double precision NOT NULL,
  tx_bps           double precision NOT NULL,
  rtt_ms           double precision,
  PRIMARY KEY (device_id, at)
);
CREATE INDEX telemetry_at ON telemetry (at);

CREATE TABLE releases (
  version           text PRIMARY KEY,
  name              text NOT NULL,
  notes             text NOT NULL,
  manifest          bytea NOT NULL,
  signature         bytea NOT NULL,
  key_id            text NOT NULL,
  signature_valid   boolean NOT NULL,
  verified_at       timestamptz NOT NULL DEFAULT now(),
  sha256            text NOT NULL,
  size              bigint NOT NULL,
  status            text NOT NULL DEFAULT 'available' CHECK (status IN ('available','quarantined')),
  quarantine_reason text NOT NULL DEFAULT '',
  uploaded_by       text NOT NULL,
  uploaded_at       timestamptz NOT NULL DEFAULT now()
);

CREATE TABLE deployments (
  id               uuid PRIMARY KEY,
  version          text NOT NULL REFERENCES releases,
  strategy         text NOT NULL CHECK (strategy IN ('canary','rolling')),
  state            text NOT NULL CHECK (state IN ('scheduled','running','paused','succeeded','failed','cancelled','rolling_back','rolled_back')),
  state_reason     text NOT NULL DEFAULT '',
  config           jsonb NOT NULL,
  created_by       text NOT NULL,
  created_at       timestamptz NOT NULL DEFAULT now(),
  scheduled_at     timestamptz,
  started_at       timestamptz,
  finished_at      timestamptz,
  cancel_requested boolean NOT NULL DEFAULT false,
  auto_rollback    boolean NOT NULL DEFAULT false,
  experiment_id    uuid
);
CREATE INDEX deployments_open ON deployments (created_at) WHERE state IN ('scheduled','running','paused','rolling_back');
CREATE TABLE deployment_targets (
  deployment_id       uuid NOT NULL REFERENCES deployments ON DELETE CASCADE,
  device_id           text NOT NULL REFERENCES devices,
  state               text NOT NULL DEFAULT 'pending' CHECK (state IN ('pending','dispatched','verifying','downloading','installing',
                      'switching','health_check','succeeded','rejected','rolling_back','rolled_back','failed','skipped')),
  wave                int NOT NULL,
  from_version        text NOT NULL DEFAULT '',
  attempts            int NOT NULL DEFAULT 0,
  attempt_base        int NOT NULL DEFAULT 0,
  message             text NOT NULL DEFAULT '',
  bytes_done          bigint NOT NULL DEFAULT 0,
  bytes_total         bigint NOT NULL DEFAULT 0,
  command_id          uuid,
  rollback_command_id uuid,
  last_update_ms      bigint NOT NULL DEFAULT 0,
  waiting_since       timestamptz,
  healthy_since       timestamptz,
  unhealthy_since     timestamptz,
  deadline_at         timestamptz,
  started_at          timestamptz,
  finished_at         timestamptz,
  active              boolean NOT NULL DEFAULT false,
  PRIMARY KEY (deployment_id, device_id)
);
-- The database itself guarantees that two active deployments never share a device.
CREATE UNIQUE INDEX deployment_targets_active ON deployment_targets (device_id) WHERE active;

CREATE TABLE experiments (
  id               uuid PRIMARY KEY,
  kind             text NOT NULL,
  device_id        text REFERENCES devices,
  service          text NOT NULL DEFAULT '',
  duration_ms      bigint NOT NULL,
  magnitude        int NOT NULL DEFAULT 0,
  state            text NOT NULL CHECK (state IN ('running','passed','failed','aborted')),
  expected         text NOT NULL,
  baseline         jsonb NOT NULL DEFAULT '{}',
  created_by       text NOT NULL,
  started_at       timestamptz NOT NULL DEFAULT now(),
  deadline_at      timestamptz NOT NULL,
  injected_at      timestamptz,
  detected_at      timestamptz,
  cleared_at       timestamptz,
  recovered_at     timestamptz,
  finished_at      timestamptz,
  detection_ms     bigint,
  recovery_ms      bigint,
  availability_pct double precision,
  outcome          text NOT NULL DEFAULT '',
  evidence         jsonb NOT NULL DEFAULT '[]',
  command_id       uuid,
  deployment_id    uuid REFERENCES deployments
);
CREATE UNIQUE INDEX experiments_one_per_device ON experiments (device_id) WHERE state = 'running';
CREATE INDEX experiments_started ON experiments (started_at);
ALTER TABLE deployments ADD FOREIGN KEY (experiment_id) REFERENCES experiments;

CREATE TABLE commands (
  id            uuid PRIMARY KEY,
  device_id     text NOT NULL REFERENCES devices,
  kind          text NOT NULL,
  params        jsonb NOT NULL,
  payload       bytea NOT NULL,
  state         text NOT NULL DEFAULT 'pending' CHECK (state IN ('pending','sent','accepted','succeeded','failed','rejected','expired')),
  message       text NOT NULL DEFAULT '',
  log_lines     jsonb NOT NULL DEFAULT '[]',
  created_by    text NOT NULL,
  created_at    timestamptz NOT NULL DEFAULT now(),
  expires_at    timestamptz NOT NULL,
  sent_at       timestamptz,
  last_sent_at  timestamptz,
  accepted_at   timestamptz,
  finished_at   timestamptz,
  attempts      int NOT NULL DEFAULT 0,
  deployment_id uuid REFERENCES deployments,
  experiment_id uuid REFERENCES experiments
);
CREATE INDEX commands_open ON commands (device_id, created_at) WHERE state IN ('pending','sent','accepted');
CREATE INDEX commands_created ON commands (created_at);

CREATE TABLE events (
  seq           bigserial PRIMARY KEY,
  id            text NOT NULL,
  device_id     text REFERENCES devices,
  at            timestamptz NOT NULL,
  received_at   timestamptz NOT NULL DEFAULT now(),
  kind          text NOT NULL,
  severity      text NOT NULL,
  service       text NOT NULL DEFAULT '',
  experiment_id text NOT NULL DEFAULT '',
  message       text NOT NULL DEFAULT '',
  attrs         jsonb NOT NULL DEFAULT '{}',
  source        text NOT NULL CHECK (source IN ('device','server')),
  UNIQUE NULLS NOT DISTINCT (device_id, id)
);
CREATE INDEX events_device_at ON events (device_id, at);
CREATE INDEX events_at ON events (at);

-- Transitions of the connection (subject '') and of each service. up is null when the state is unknown.
CREATE TABLE health_log (
  device_id text NOT NULL REFERENCES devices ON DELETE CASCADE,
  subject   text NOT NULL,
  at        timestamptz NOT NULL,
  up        boolean,
  PRIMARY KEY (device_id, subject, at)
);

CREATE TABLE audit (
  id        bigserial PRIMARY KEY,
  at        timestamptz NOT NULL DEFAULT now(),
  actor     text NOT NULL,
  role      text NOT NULL,
  action    text NOT NULL,
  target    text NOT NULL,
  outcome   text NOT NULL CHECK (outcome IN ('success','denied','refused','error')),
  remote_ip text NOT NULL,
  detail    text NOT NULL
);
CREATE INDEX audit_at ON audit (at);
CREATE FUNCTION audit_is_append_only() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
  RAISE EXCEPTION 'the audit log is append-only';
END $$;
CREATE TRIGGER audit_append_only BEFORE UPDATE OR DELETE OR TRUNCATE ON audit
  FOR EACH STATEMENT EXECUTE FUNCTION audit_is_append_only();
