-- Alerts and retention judge events by their arrival, because the clock of a device may be wrong.
CREATE INDEX events_received_at ON events (received_at);
