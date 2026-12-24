-- Alerts and retention judge events by their arrival, because the clock of a device may be wrong.
CREATE INDEX events_received_at ON events (received_at);

-- A reserved device takes no new release. reserved_at is null for the others.
ALTER TABLE devices ADD reserved_reason text NOT NULL DEFAULT '', ADD reserved_by text NOT NULL DEFAULT '', ADD reserved_at timestamptz,
  ADD CHECK ((reserved_at IS NULL) = (reserved_reason = ''));
