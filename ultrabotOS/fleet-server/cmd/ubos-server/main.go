// Command ubos-server is the ultrabotOS fleet server.
package main

import (
	"context"
	"errors"
	"log/slog"
	"os"
	"os/signal"
	"syscall"

	"ultrabotos/fleet-server/internal/app"
)

func main() {
	level := slog.LevelInfo
	if os.Getenv("UBOS_LOG_LEVEL") == "debug" {
		level = slog.LevelDebug
	}
	slog.SetDefault(slog.New(slog.NewJSONHandler(os.Stderr, &slog.HandlerOptions{Level: level})))
	if err := run(); err != nil {
		if errors.Is(err, app.ErrInterrupted) {
			slog.Warn("stopping for a reliability experiment; the container runtime starts the server again")
			return
		}
		slog.Error("server stopped", "error", err)
		os.Exit(1)
	}
}

func run() error {
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	cfg, err := app.FromEnv()
	if err != nil {
		return err
	}
	a, err := app.New(ctx, cfg)
	if err != nil {
		if ctx.Err() != nil {
			return nil
		}
		return err
	}
	return a.Run(ctx)
}
