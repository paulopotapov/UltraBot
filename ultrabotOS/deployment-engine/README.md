# Deployment engine

There is no separate service: the engine is `fleet-server/internal/deploy`. It keeps its whole state in PostgreSQL and moves each rollout by small
transactions, so the server can stop at any point and continue. The part on the device is `edge-agent/src/deployment.cpp`.
