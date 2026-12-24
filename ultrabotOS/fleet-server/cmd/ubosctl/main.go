// Command ubosctl packs releases and operates the fleet server.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"text/tabwriter"
	"time"
)

const usage = `usage: ubosctl [--server URL] [--ca-file FILE] [--token-file FILE] [--json] COMMAND

Releases, offline:
  keygen --out DIR
  pack --dir DIR --manifest-in FILE --key FILE --out DIR
  verify --dir DIR (--trusted-keys DIR | --pub FILE)

Fleet:
  login --username NAME [--password-file FILE]     the password is read from standard input without a file
  logout
  devices [ID]
  device revoke ID
  device reserve ID --reason TEXT                 it takes no new release until device unreserve
  device unreserve ID
  events [--device ID] [--kind KIND] [--limit N]
  alerts
  token create --device ID [--virtual=true] [--group NAME] [--ttl 1h] [--out FILE]
  release list | show V | upload --dir DIR | verify V | quarantine V [--reason TEXT] | release V
  deploy VERSION (--device ID... | --group NAME | --all) [--strategy canary|rolling] [--canary N] [--concurrency N]
         [--max-failures N] [--health-timeout 30s] [--soak 5s] [--max-retries N] [--offline-wait 1m] [--at TIME] [--force] [--wait]
  deployment list | show ID | wait ID | pause ID | resume ID | cancel ID | retry ID
  rollback DEPLOYMENT [--wait]
  service start|stop|restart|logs DEVICE SERVICE [--lines N] [--wait]
  experiment run KIND [--device ID] [--service NAME] [--duration 10s] [--magnitude N] [--wait]
  experiment list | show ID | abort ID | summary
  report audit|deployments|experiments|security [--format csv|json] [--out FILE]

Environment: UBOS_SERVER, UBOS_CA_FILE, UBOS_TOKEN_FILE. Durations are like 500ms, 30s, 5m.
`

type cli struct {
	ctx       context.Context
	out, err  io.Writer
	in        io.Reader
	server    string
	caFile    string
	tokenFile string
	json      bool
	timeout   time.Duration
}

var errUsage = errors.New("usage")

func main() {
	ctx, stop := signal.NotifyContext(context.Background(), syscall.SIGINT, syscall.SIGTERM)
	defer stop()
	os.Exit(run(ctx, os.Args[1:], os.Stdin, os.Stdout, os.Stderr))
}

func run(ctx context.Context, args []string, in io.Reader, out, errw io.Writer) int {
	c := &cli{ctx: ctx, out: out, err: errw, in: in, timeout: 15 * time.Minute}
	fs := c.flags("ubosctl")
	fs.Usage = func() { fmt.Fprint(errw, usage) }
	if err := fs.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	err := c.dispatch(fs.Args())
	switch {
	case err == nil:
		return 0
	case errors.Is(err, flag.ErrHelp):
		return 0
	case errors.Is(err, errUsage):
		fmt.Fprint(errw, usage)
		return 2
	}
	fmt.Fprintln(errw, "ubosctl:", err)
	return 1
}

func env(name, def string) string {
	if v := os.Getenv(name); v != "" {
		return v
	}
	return def
}

func defaultTokenFile() string {
	dir, err := os.UserConfigDir()
	if err != nil {
		return ".ubosctl-token"
	}
	return filepath.Join(dir, "ubosctl", "token")
}

// flags registers the global options too, so that they work before and after the command.
func (c *cli) flags(name string) *flag.FlagSet {
	fs := flag.NewFlagSet(name, flag.ContinueOnError)
	fs.SetOutput(c.err)
	keep := func(cur, def string) string {
		if cur != "" {
			return cur
		}
		return def
	}
	fs.StringVar(&c.server, "server", keep(c.server, env("UBOS_SERVER", "https://localhost:8443")), "server URL")
	fs.StringVar(&c.caFile, "ca-file", keep(c.caFile, env("UBOS_CA_FILE", "")), "CA certificate of the server")
	fs.StringVar(&c.tokenFile, "token-file", keep(c.tokenFile, env("UBOS_TOKEN_FILE", defaultTokenFile())), "file with the session token")
	fs.BoolVar(&c.json, "json", c.json, "print JSON")
	fs.DurationVar(&c.timeout, "timeout", c.timeout, "limit for --wait")
	return fs
}

// parse accepts flags and positional arguments in any order.
func parse(fs *flag.FlagSet, args []string, positional ...string) ([]string, error) {
	var pos []string
	for {
		if err := fs.Parse(args); err != nil {
			if errors.Is(err, flag.ErrHelp) {
				return nil, err
			}
			return nil, errUsage
		}
		args = fs.Args()
		if len(args) == 0 {
			break
		}
		pos, args = append(pos, args[0]), args[1:]
	}
	if len(pos) != len(positional) {
		return nil, fmt.Errorf("%s needs %d argument(s): %s", fs.Name(), len(positional), strings.Join(positional, " "))
	}
	return pos, nil
}

func (c *cli) dispatch(args []string) error {
	if len(args) == 0 {
		return errUsage
	}
	name, rest := args[0], args[1:]
	sub := func() (string, []string) {
		if len(rest) == 0 || strings.HasPrefix(rest[0], "-") {
			return "", rest
		}
		return rest[0], rest[1:]
	}
	switch name {
	case "help":
		fmt.Fprint(c.out, usage)
		return nil
	case "keygen":
		return c.keygen(rest)
	case "pack":
		return c.pack(rest)
	case "verify":
		return c.verify(rest)
	case "login":
		return c.login(rest)
	case "logout":
		return c.logout(rest)
	case "devices":
		return c.devices(rest)
	case "events":
		return c.events(rest)
	case "alerts":
		return c.alerts(rest)
	case "deploy":
		return c.deploy(rest)
	case "rollback":
		return c.rollback(rest)
	case "report":
		return c.report(rest)
	case "device":
		switch s, r := sub(); s {
		case "revoke":
			return c.post(r, "device revoke", "devices", "revoke")
		case "reserve", "unreserve":
			return c.reserve(s, r)
		}
	case "token":
		if s, r := sub(); s == "create" {
			return c.tokenCreate(r)
		}
	case "release":
		s, r := sub()
		return c.release(s, r)
	case "deployment":
		s, r := sub()
		return c.deployment(s, r)
	case "service":
		s, r := sub()
		return c.service(s, r)
	case "experiment":
		s, r := sub()
		return c.experiment(s, r)
	}
	return errUsage
}

// show prints the raw JSON answer, or the short form for people.
func (c *cli) show(raw json.RawMessage, short func(w io.Writer)) error {
	if c.json {
		fmt.Fprintln(c.out, strings.TrimSpace(string(raw)))
		return nil
	}
	tw := tabwriter.NewWriter(c.out, 0, 4, 2, ' ', 0)
	short(tw)
	return tw.Flush()
}

func orDash(s string) string {
	if s == "" {
		return "-"
	}
	return s
}

func deref[T any](p *T) string {
	if p == nil {
		return "-"
	}
	return fmt.Sprint(*p)
}
