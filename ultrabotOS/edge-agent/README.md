# Edge agent

`ubos-agent` runs on a device, keeps one outgoing mTLS session to the fleet server and supervises the services of the
installed release with the library in `../process-supervisor`. It opens no network port. `ubos-netfault` and `ubos-stress`
are helpers for lab faults and are only used when `agent.json` says `"virtual": true`.

```
ubos-agent [run] [--config /etc/ultrabotos/agent.json]
ubos-agent status        # one JSON object from /run/ultrabotos/agent.sock, read only
```

Formats and behaviour are defined in `../docs/CONTRACTS.md`. `agent.json` also accepts the optional
`network_interface` (default `eth0`), the target of lab network faults.

## Storage

The agent keeps 32 MiB of the disk free when it downloads and unpacks a release, because it cannot accept commands without
its own database. Only a damaged `agent.db` is replaced. With any other storage error the agent exits, and the container
restart policy starts it again. Events and command results that cannot be stored for the moment wait in memory.

## Privileges

The agent starts as uid 0 without the usual powers of root: drop all capabilities, add the ones below, and set
`no-new-privileges`. It reduces itself to this set at start-up, whatever it was given.

| Capability | Why | Without it |
| --- | --- | --- |
| `SETUID`, `SETGID` | start services as `service_user` | the agent refuses to start, or services cannot start |
| `KILL` | signal processes of another uid (stop, watchdog) | services cannot be stopped |
| `NET_ADMIN` | lab network faults only | `NETWORK_LOSS` and `NETWORK_DELAY` fail, all else works |

Do not give `NET_ADMIN` to a real device. On a virtual one the agent keeps it permitted but not effective, so only
`ubos-netfault` can use it. `CHOWN`, `DAC_OVERRIDE` and `FOWNER` are not needed.

Services run with their own uid and gid, no capabilities and `no_new_privs`. `identity/` is `0700` root, so they cannot
read the device key. Without root, services run as the agent's own user and that separation does not exist.

## Build and test

```
cmake -S . -B build -G Ninja && ninja -C build -j2
ctest --test-dir build -j4                 # includes a fake fleet server with real TLS
cmake -S . -B build-asan -G Ninja -DUBOS_SANITIZE=address,undefined
cmake -S . -B build-tsan -G Ninja -DUBOS_SANITIZE=thread
tests/container_check.sh build             # privileges and network faults, needs Docker and a build without sanitizers
./lint.sh build                            # cppcheck and clang-tidy
```

`UBOS_BUILD_TESTS=OFF` builds only the programs; `cmake --install` puts them into `bin/`.
