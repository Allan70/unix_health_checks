# CresOS Health Check

A small health-check daemon (`crescosd`) and command line tool (`crescli`) for Linux, written in C with no dependencies beyond libc.

The daemon runs in the background, checks the machine and your services on an interval, writes a status snapshot, logs events, and raises alerts when something goes wrong or recovers.

## Features

- **System metrics:** CPU %, memory %, disk %, load average, uptime
- **Service availability:** TCP connect checks with latency (e.g. nginx and the projects it hosts)
- **Alerts:** on service DOWN (after N consecutive failures), on recovery, and when CPU, memory or disk cross a threshold
- **Pluggable notifications:** run any shell command on each alert (email, ntfy, Slack webhook, etc.)
- **Live reload:** change the config and run `crescli reload`, no restart needed
- **Proper daemon behaviour:** double fork, pidfile, signal handling, log rotation, systemd unit included

## Build

```bash
make
```

Requires `gcc` (or any C11 compiler) and `make`. Produces two binaries: `crescosd` and `crescli`.

To install system-wide (binaries to `/usr/local/bin`, systemd unit to `/etc/systemd/system`):

```bash
sudo make install
```

## Quick start

```bash
./crescli install                           # create state dir and default config
./crescli add-service myapp 127.0.0.1 3000  # watch a service
./crescli check                             # run all checks once
./crescli start                             # start the daemon
./crescli status                            # daemon state + latest snapshot
```

See [USAGE.md](USAGE.md) for every command, the config file, alerting and systemd.

## Project layout

| File | Purpose |
|------|---------|
| `main.c` | The daemon (`crescosd`): scheduling, alerting, logging, daemonization |
| `crescli.c` | The CLI (`crescli`): install, start/stop, status, check, logs |
| `health.c` / `health.h` | Shared code: config parsing, metrics, TCP probe, report formatting |
| `crescosd.service` | systemd unit |
| `Makefile` | Build and install |

## State directory

All runtime files live in one directory:

- `$CRESOS_DIR` if set
- otherwise `/var/health_check` when running as root
- otherwise `~/.local/state/crescos`

| File | Contents |
|------|----------|
| `crescos.conf` | Configuration |
| `status.txt` | Latest snapshot, rewritten every interval |
| `crescos.log` | Event log (rotated at 5 MB to `crescos.log.1`) |
| `crescosd.pid` | PID of the running daemon |

Run the CLI and the daemon as the same user, or set the same `CRESOS_DIR` for both, so they see the same files.

## Limitations and roadmap

- Service checks are TCP connect only (an HTTP status check would catch a server that accepts connections but returns errors).
- Threshold alerts fire once when crossed and are logged when back to normal. A single CPU sample can be noisy.
- Up to 32 services.
- Not yet implemented: intrusion detection (file integrity, failed logins, privilege escalation) and the passive firewall (blocking abusive IPs). Planned approach is to read `/var/log/auth.log` or integrate with `fail2ban` and `auditd` rather than doing packet inspection, to keep CPU use low.
