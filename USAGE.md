# Usage

## crescli commands

| Command | What it does |
|---------|--------------|
| `crescli install` | Create the state directory and a default `crescos.conf` (does not overwrite an existing config) |
| `crescli start` | Start the daemon in the background |
| `crescli stop` | Send `SIGTERM` and wait up to 5 seconds for it to exit |
| `crescli restart` | Stop, then start |
| `crescli reload` | Send `SIGHUP`: the daemon re-reads its config without restarting |
| `crescli status` | Show whether the daemon is running, plus the latest snapshot |
| `crescli check` | Run every check right now and print a report |
| `crescli logs [-n N]` | Show the last N log lines (default 20) |
| `crescli add-service <name> <host> <port>` | Append a service to the config and reload the daemon if it is running |

`crescli start` runs `crescosd` from your `PATH`, then falls back to `./crescosd`.

### Exit codes

| Command | Code | Meaning |
|---------|------|---------|
| `check` | 0 | Everything healthy |
| `check` | 1 | At least one threshold exceeded or service down |
| `status` | 0 | Daemon running |
| `status` | 3 | Daemon not running |

This makes `check` easy to use from cron or scripts:

```bash
crescli check || echo "unhealthy" | mail -s "host problem" you@example.com
```

## Example output

```
$ crescli check
Time      : 2026-12-10 08:12:52
Uptime    : 0d 0h 1m
CPU       :   2.0%
Memory    :   5.7%
Disk (/):  38.4%
Load avg  : 0.00 0.00 0.00
Services  :
  nginx          127.0.0.1:80    DOWN
  testweb        127.0.0.1:8099  UP      2.4 ms

UNHEALTHY
```

## Configuration

Config file: `<state dir>/crescos.conf`. Lines are `key=value`; `#` starts a comment.

| Key | Default | Description |
|-----|---------|-------------|
| `interval` | `30` | Seconds between checks |
| `fail_threshold` | `3` | Consecutive failed probes before a service is declared DOWN and an alert is sent |
| `cpu_warn` | `90` | CPU % alert threshold |
| `mem_warn` | `90` | Memory % alert threshold |
| `disk_warn` | `90` | Disk % alert threshold |
| `disk_path` | `/` | Filesystem to measure |
| `alert_cmd` | (none) | Shell command run on every alert; the message is in `$CRESOS_ALERT` |
| `service` | `nginx 127.0.0.1 80` | `service=<name> <host> <port>`, repeat for each service (max 32) |

Example:

```ini
interval=15
fail_threshold=2
cpu_warn=85
disk_path=/var
alert_cmd=curl -s -d "$CRESOS_ALERT" https://ntfy.sh/my-topic

service=nginx 127.0.0.1 80
service=api 127.0.0.1 3000
service=db 10.0.0.5 5432
```

After editing, apply it with `crescli reload`.

## Alerts

Every alert is written to the log as `[ALERT]` and, if `alert_cmd` is set, passed to that command. Alerts are edge-triggered, so you get one when a problem starts and not one per check.

| Event | Message |
|-------|---------|
| Service fails `fail_threshold` checks in a row | `DOWN: nginx (127.0.0.1:80) failed 3 consecutive checks` |
| Service comes back after being DOWN | `RECOVERED: nginx (127.0.0.1:80) is back up` |
| CPU, memory or disk reaches its limit | `CPU at 93.4% (limit 90%)` |

`alert_cmd` is run with `sh -c` and does not block the daemon. Examples:

```ini
alert_cmd=echo "$CRESOS_ALERT" | mail -s "CresOS alert" you@example.com
alert_cmd=curl -s -X POST -H 'Content-Type: application/json' -d "{\"text\":\"$CRESOS_ALERT\"}" https://hooks.slack.com/services/XXX
```

Test your command first:

```bash
CRESOS_ALERT="test message" sh -c 'your alert_cmd here'
```

## Running the daemon

### Directly

```bash
crescli start
crescli stop
```

### In the foreground (debugging)

```bash
./crescosd --foreground
```

Logs are also printed to stderr in this mode. Stop with `Ctrl+C`.

### With systemd

```bash
sudo make install
sudo systemctl daemon-reload
sudo systemctl enable --now crescosd
sudo systemctl status crescosd
```

The unit runs `crescosd --foreground` as root, so state lives in `/var/health_check`. Create the config there:

```bash
sudo crescli install
sudo crescli add-service myapp 127.0.0.1 3000
```

Use `sudo crescli ...` for all CLI commands against the systemd instance so they read the same directory.

## Signals

| Signal | Effect |
|--------|--------|
| `SIGTERM`, `SIGINT` | Clean shutdown, removes the pidfile |
| `SIGHUP` | Reload config (service state is kept for unchanged services) |

## Troubleshooting

- **`crescli start` says it failed:** run `./crescosd --foreground` to see the error, or check `crescli logs`.
- **`status` shows a different state than expected:** the CLI and daemon are probably using different state directories (root vs normal user). Set `CRESOS_DIR` for both.
- **nginx shows DOWN on a fresh install:** the default config watches `127.0.0.1:80`. Edit or remove that line in `crescos.conf`.
- **Service shows DOWN but it is running:** the check is a TCP connect to the exact host and port. Confirm the app listens on that address, not just `localhost` on a different interface.
- **Build errors mentioning unknown types like `config_t`:** `health.h` and `health.c` are mixed up; `health.h` should be about 2 KB and contain only declarations.
