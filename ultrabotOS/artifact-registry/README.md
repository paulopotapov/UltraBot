# Artifact registry

There is no separate service: the registry is part of the fleet server.

- `fleet-server/internal/release`: manifest rules, Ed25519 signatures, archive checks, deterministic packing
- `fleet-server/internal/api/releases.go`: upload, verify, compare, quarantine
- `fleet-server/internal/fleet`: `FetchArtifact`, the download for devices

Artifacts are stored by SHA-256 in `UBOS_DATA_DIR/artifacts`; everything else about a release is in PostgreSQL.
