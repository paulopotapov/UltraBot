# Fleet server: tools, images and libraries

Installed in the Codespace (nothing on the host computer):

| What | Version | Use | Licence |
| --- | --- | --- | --- |
| `protoc-gen-go` (`go install`) | 1.36.12 | generates `fleet-server/gen` | BSD-3-Clause |
| `protoc-gen-go-grpc` (`go install`) | 1.6.2 | generates `fleet-server/gen` | Apache-2.0 |
| `protoc` (already in the Codespace) | 35.1 | generates `fleet-server/gen` | BSD-3-Clause |
| image `postgres:16-alpine` | `sha256:e7642ac3…2c93` | test database, container `ubt-server-pg`, `127.0.0.1:55432` only | PostgreSQL |
| image `alpine:latest` (was already present) | | ran the server binary next to real agents in the manual check | MIT and others |

Direct Go dependencies, locked in `fleet-server/go.mod` and `go.sum`:

| Module | Version | Use | Licence |
| --- | --- | --- | --- |
| `google.golang.org/grpc` | 1.86.0 | device protocol | Apache-2.0 |
| `google.golang.org/protobuf` | 1.36.12 | messages | BSD-3-Clause |
| `github.com/jackc/pgx/v5` | 5.13.0 | PostgreSQL | MIT |
| `github.com/prometheus/client_golang` | 1.25.0 | metrics | Apache-2.0 |
| `golang.org/x/crypto` | 0.62.0 | argon2id | BSD-3-Clause |
| `github.com/google/uuid` | 1.6.0 | identifiers | BSD-3-Clause |

`frontend/node_modules/playwright` was used once, unchanged, to open every dashboard page against this server.
The manual check used containers `ubt-server-*`, a network `ubt-server-net` and `/tmp/ubt-server*`; all were removed.
Remove the test database with `docker rm -f ubt-server-pg`; its data is in memory only.
