# Build context: ultrabotOS/ (see server.Dockerfile.dockerignore).
FROM node:24-alpine@sha256:deb5d6677935319519001805859a80efb24b45a7e9e291f574809f3b938eba6f AS dashboard
WORKDIR /src/frontend
COPY frontend/package.json frontend/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY frontend/ ./
RUN npm run build

FROM golang:1.27-alpine@sha256:8a75a689dd0c842764e6df05ff6d8a06fd2c2824f3668352f747bef28e6b39fa AS server
WORKDIR /src/fleet-server
ENV CGO_ENABLED=0 GOFLAGS=-p=2
COPY fleet-server/go.mod fleet-server/go.sum ./
RUN go mod download
COPY fleet-server/ ./
RUN go build -trimpath -ldflags="-s -w" -o /out/ ./cmd/ubos-server ./cmd/ubosctl

FROM alpine:3.23@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2
# The uid matches the owner of the mounted 0600 secret files, so they need no wider mode.
ARG UBOS_UID=1000
RUN test "$UBOS_UID" -gt 0 \
 && adduser -D -H -u "$UBOS_UID" -s /sbin/nologin ubos \
 && install -d -o ubos -m 0700 /var/lib/ubos-server
COPY --from=server /out/ubos-server /out/ubosctl /usr/local/bin/
COPY --from=dashboard /src/frontend/dist /usr/share/ubos/dashboard
USER ubos
ENV UBOS_DATA_DIR=/var/lib/ubos-server UBOS_STATIC_DIR=/usr/share/ubos/dashboard
VOLUME /var/lib/ubos-server
EXPOSE 8443 7443 7444 9464
HEALTHCHECK --interval=5s --timeout=3s --start-period=30s --retries=3 \
  CMD wget -q -O /dev/null --no-check-certificate https://127.0.0.1:8443/healthz || exit 1
ENTRYPOINT ["/usr/local/bin/ubos-server"]
