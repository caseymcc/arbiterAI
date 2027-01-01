# ArbiterAI Server

Standalone HTTP server that wraps the ArbiterAI library, providing an OpenAI-compatible chat completions API, model management, runtime configuration, telemetry, and a live dashboard.

## Table of Contents

1. [Overview](#1-overview)
2. [Running the Server](#2-running-the-server)
3. [API Reference](#3-api-reference)
   - [OpenAI-Compatible Endpoints](#31-openai-compatible-endpoints)
     - [Read-only prompt cache lookup](#post-v1cachelookup)
   - [Model Management](#32-model-management)
   - [Model Config Injection](#33-model-config-injection)
   - [Telemetry](#34-telemetry)
   - [Storage Management](#35-storage-management)
   - [Logs](#36-logs)
   - [Health, Version & Updates](#37-health-version--updates)
   - [Dashboard](#38-dashboard)
4. [Configuration Persistence](#4-configuration-persistence)
5. [Error Format](#5-error-format)

---

## 1. Overview

`arbiterAI-server` is a separate CMake target that links against the core `arbiterai` library. It uses [cpp-httplib](https://github.com/yhirose/cpp-httplib) for HTTP serving — this keeps `cpp-httplib` as a dependency of the server only, not the core library.

The server supports:

- **OpenAI-compatible API** — Drop-in replacement for `/v1/chat/completions`, `/v1/models`, and `/v1/embeddings`
- **Streaming** — Server-Sent Events (SSE) for real-time token delivery
- **Model lifecycle management** — Load, unload, pin, and download models at runtime
- **Runtime model config injection** — Add, update, or remove model configurations via REST without restarting
- **Storage management** — Track downloaded model files, set hot ready / protected flags, configure automated cleanup, monitor disk usage and download progress with speed and ETA
- **Telemetry** — System snapshots, inference history, swap history, active scheduler jobs, and hardware info
- **Live dashboard** — A WebAssembly app at `/dashboard` (Overview, Storage and Config tabs, and the server log), embedded in the server binary
- **Browser-origin policy and CORS** — Same-origin dashboard access works by default; other browser origins require an explicit server-wide allowlist

---

## 2. Running the Server

```bash
# From inside the Docker container
./build/linux_x64_debug/arbiterAI-server [options]
```

### CLI Options

| Option | Description |
|--------|-------------|
| `-c, --config <path>` | Path to server configuration JSON file (**required**, except with `--version` / `--help`) |
| `--self-test` | With `-c`: check that the server would start, then exit (see below) |
| `--version` | Print `arbiterAI-server <version>` and the llama.cpp build, exit `0` |
| `-h, --help` | Print usage |

#### Self-test

`arbiterAI-server --self-test -c <config>` runs the normal startup up to, but not including, `listen()`:
it parses the config file, loads the model configs (`ArbiterAI::initialize`) and detects hardware. It
exits `0` and prints `self-test passed: …` when a real start would get that far, or exits non-zero with
the reason on stderr: `1` for a missing config file, invalid JSON or no loadable model config; a value of
the wrong type (`"port": "abc"`) aborts with the JSON library's message, as a real start would. The
`startup_models` entries are parsed too, but not loaded.

It is safe to run next to a live server, in that server's working directory:

- **No config synchronization.** A normal start clones or fetches the
  [`arbiterAI_config`](https://github.com/caseymcc/arbiterAI_config) repository into
  the selected cache (default `./arbiterAI_config` in the working directory), except
  gitfile-backed submodules/worktrees, which are always read-only. The self-test
  turns sync off (`ModelManager::setConfigSync(false)`) even with
  `remote_config.enabled=true`: it reads the selected existing checkout as it is, and if there is none it
  skips the remote configs and relies on `model_config_paths` alone. It never clones, fetches or checks out.
- **Nothing else is written.** No log files (output goes to stderr only), no `models_dir`,
  `injected_config_dir` or log directory is created, and the storage manager is not initialized.
- **No port and no background work.** It loads no models, starts no scheduler or cleanup timer and binds no port.

### Configuration File

All server settings are defined in a JSON configuration file. See [`examples/server_config.json`](../examples/server_config.json) for a complete example.

```json
{
    "host": "0.0.0.0",
    "port": 8080,
    "allowed_origins": [],
    "max_request_body_mb": 32,
    "model_config_paths": ["config"],
    "remote_config": {
        "enabled": true,
        "url": "https://github.com/caseymcc/arbiterAI_config.git",
        "local_path": "",
        "version": "main"
    },
    "models_dir": "/models",
    "default_model": "",
    "default_variant": "",
    "startup_defaults": {
      "cpu": {"model": "", "variant": ""},
      "cuda": {"model": "", "variant": ""},
      "vulkan": {"model": "", "variant": ""}
    },
    "override_path": "",
    "ram_budget_mb": 0,
    "session_cache_ram_mb": 0,
    "max_concurrent_downloads": 2,
    "storage": {
        "limit": "0",
        "cleanup_enabled": true,
        "cleanup_max_age_days": 30,
        "cleanup_interval_hours": 24
    },
    "hardware": {
        "vram_overrides": {
            "0": 32000
        },
        "default_backend_priority": ["vulkan"]
    },
    "logging": {
        "level": "info",
        "directory": "",
        "rotate_hour": 0,
        "retain_days": 7
    },
    "updates": {
        "check": true,
        "interval_hours": 24,
        "drain_timeout_s": 60
    }
}
```

#### Configuration Reference

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `host` | `string` | `"0.0.0.0"` | Bind address |
| `port` | `int` | `8080` | HTTP port |
| `allowed_origins` | `string[]` | `[]` | Trusted full HTTP(S) browser origins across all routes, including admin APIs. Requires restart; see Browser origins and CORS below. |
| `max_request_body_mb` | positive integer | `32` | Complete HTTP request body cap; one MB is 1024 × 1024 bytes. Requires restart; see Request limits below. |
| `model_config_paths` | `string[]` | `["config"]` | Additional local config directories (`models/`, `backends/gpu_backends.json`, `connections.json`) |
| `remote_config` | `object` | See below | Remote config source, independent of local paths |
| `models_dir` | `string` | `"/models"` | Directory for downloaded model files |
| `default_model` | `string` | `""` | Model to load on startup |
| `default_variant` | `string` | `""` | Default quantization variant (e.g., `Q4_K_M`) |
| `startup_models` | `object[]` | — | Models loaded at startup: `model`, optional `variant`, `context_size`, `runtime_options`, `devices` (GPU indices from `/api/hardware`), `locked` (lock the model once loaded; see `POST /api/models/:name/lock`). They load in the background after the server starts, showing state `Loading` until ready; an empty list loads nothing. `qwen-tts` and `parakeet` models can be listed too and take only `model`; otherwise they load on their first request. Takes precedence over `startup_defaults`. |
| `startup_defaults` | `object` | `{}` | Per-accelerator startup defaults used on restart. Keys: `cpu`, `cuda`, `vulkan`, each with `model` and optional `variant`. If unset, the server falls back to `default_model` / `default_variant`. |
| `override_path` | `string` | `""` | Path to write runtime model config overrides |
| `ram_budget_mb` | `int` | `0` | Ready-model RAM budget in MB (`0` = auto 50%) |
| `session_cache_ram_mb` | `int` | `0` | Shared host-RAM allowance for displaced completed text sessions and portable message-prefix checkpoints, in MiB (1,048,576 bytes). `0` = off. Nonnegative JSON integer; conversion must fit `size_t`. Applies at startup; `PUT /api/server/config` (the dashboard's Config tab, **Server settings** card) saves a new value and applies it at once. Independent of Ready-model weights. |
| `max_concurrent_downloads` | `int` | `2` | Maximum simultaneous model downloads |

#### Editing settings on a running server

`GET /api/server/config` lists the settings above that the dashboard can edit as `settings`, one entry
each: `key` (a dotted path in the file, e.g. `storage.limit`), `group`, `label`, `type` (`integer`, `text`,
`flag` or `choice`), `default`, `value` (the file's, or the default), `minimum`/`maximum` (integers),
`choices`, `applies` (`now` or `restart`), `in_use` (what the running server uses, as text) and
`restart_pending` (a restart setting whose file value differs from the one the server started with).

`PUT /api/server/config` with `{"settings": {"port": 8081, "storage.limit": "500G"}}` validates every
entry first (an unknown key or an invalid value is a 400 naming the key, and nothing is saved), writes
them to the file, keeping its other keys, and applies the `now` settings at once:

| Applies at once | After a restart |
|-----------------|-----------------|
| `session_cache_ram_mb`, `ram_budget_mb` (`0`: half the RAM), `max_concurrent_downloads`, `storage.limit`, `storage.cleanup_enabled`, `storage.cleanup_max_age_days`, `storage.cleanup_interval_hours`, `logging.level` | `host`, `port`, `max_request_body_mb`, `models_dir`, `logging.directory`, `logging.rotate_hour`, `logging.retain_days` |

Paths and lists that can lock the dashboard out or point the server elsewhere (`allowed_origins`,
`model_config_paths`, `remote_config`, `override_path`, `injected_config_dir`) stay file-only.
The dashboard's Config tab shows this list as the **Server settings** card.

**`remote_config` object** (optional):

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `enabled` | `bool` | `true` | Synchronize the selected cache; false permits existing cache reads only |
| `url` | `string` | `"https://github.com/caseymcc/arbiterAI_config.git"` | Git remote URL |
| `local_path` | `string` | `""` | Cache root; empty resolves to `cwd/arbiterAI_config` at initialization |
| `version` | `string` | `"main"` | Branch, tag or commit to select during synchronization |

Omitting the object or individual fields retains these defaults. Relative paths
resolve from the server's working directory. The cache contains
`configs/defaults/models/` and `configs/defaults/backends/gpu_backends.json`;
it is independent of `model_config_paths`. Startup diagnostics name the selected
URL, path, version and effective sync setting.

A regular-file `<local_path>/.git` identifies a submodule/worktree: initialization
and every refresh skip all Git operations and use cached JSON read-only.
Dirty files, HEAD, index and refs are preserved. Standalone `.git`-directory
caches still synchronize and force-checkout the selected version.
With `enabled=false`, an absent cache creates nothing; an existing cache can be
read without Git work or writes, including on reinitialization. `--self-test`
always disables sync regardless of this object.

For entirely local defaults, set `enabled=false`, select an absent cache, and
put models and GPU rules under a directory in `model_config_paths`. Models load
from the cache, then local paths in array order, then overrides; later model
definitions win. GPU rules load from the cache first, then each valid local
`backends/gpu_backends.json` replaces the entire rule set in array order.
Reinitialization clears stale rules. `connections.json` remains loaded from
the caller's local paths.

**`storage` object:**

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `limit` | `string` | `"0"` | Max storage for model files (e.g., `"50G"`, `"500M"`). `"0"` = all free disk. |
| `cleanup_enabled` | `bool` | `true` | Enable automated storage cleanup |
| `cleanup_max_age_days` | `int` | `30` | Days since last use before cleanup candidacy |
| `cleanup_interval_hours` | `int` | `24` | Hours between automated cleanup runs |

**`hardware` object:**

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `vram_overrides` | `object` | `{}` | GPU index → VRAM MB overrides (e.g., `{"0": 32000}`) |
| `default_backend_priority` | `string[]` | `[]` | Default GPU backend preference for models without their own `backend_priority` (e.g., `["vulkan"]`). Empty = all backends. |

**`logging` object:**

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `level` | `string` | `"info"` | Log level (`trace`, `debug`, `info`, `warn`, `error`) |
| `directory` | `string` | `""` | Directory for log files (empty = console only) |
| `rotate_hour` | `int` | `0` | Hour of day (0–23) to rotate log files |
| `retain_days` | `int` | `7` | Number of daily log files to keep |

**`mastermind_quiet` object** (optional, off by default):

Holds local compute while a [master-mind](https://github.com/caseymcc/master-mind) worker on the same host
is in quiet mode (perf runs). The server polls the worker's host lock socket (`lock_status`) and watches only
resources of kind `quiet`; the other locks (`gpu`, `mem_gb`, ...) are ignored. While quiet mode is held (or
requested, see `pause_on_pending`), local inference waits: queued requests stay queued, a running generation
pauses between tokens with its KV cache intact, and loaded models stay resident. Cloud providers are not held.
Streaming clients receive `: status: paused - ...` keepalive comments while held. If the socket can't be
read, nothing is held.

Startup models are held too: if quiet mode is on when the server starts, it comes up and serves right away
and loads its startup models once quiet mode ends. The section is re-read whenever the config file changes
on disk, so enabling, disabling or retuning it takes effect without a restart.

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `enabled` | `bool` | `false` | Watch the master-mind quiet lock |
| `socket` | `string` | `"/run/mastermind/locks.sock"` | Worker host lock socket (worker.yaml `host_lock_socket`); mount it into the container |
| `poll_interval_ms` | `int` | `1000` | How often to poll the socket |
| `pause_on_pending` | `bool` | `true` | Pause as soon as quiet mode is requested, so the host is already idle when it is granted (master-mind only drains its own agent locks, not arbiterAI) |

**`updates` object:**

| Field | Type | Default | Description |
|-------|------|---------|-------------|
| `check` | `bool` | `true` | Check GitHub Releases for a newer server release, at startup and then every `interval_hours` (see [`GET /api/update`](#get-apiupdate)) |
| `interval_hours` | `int` | `24` | Hours between checks (1–8760) |
| `allow_apply` | `bool` | `true` | Allow installing the latest release from the dashboard (see `can_apply` in [`GET /api/update`](#get-apiupdate)). Read from the file only: `PUT /api/server/config` refuses it |
| `auto_apply` | `bool` | `false` | Install a new release on its own, when every condition under [Auto-update](#auto-update) holds |
| `auto_apply_scope` | `string` | `"patch"` | Which releases auto-update installs: `"patch"` (same major.minor), `"minor"` (same major) or `"major"` (any) |
| `auto_apply_delay_hours` | `int` | `24` | Hours a release must have been published before auto-update installs it (0–8760) |
| `auto_apply_window` | `string` | `""` | `"HH:MM-HH:MM"` in local time (may wrap past midnight, e.g. `"23:00-05:00"`) when auto-update may install; empty: any time |
| `idle_minutes` | `int` | `10` | Minutes with no HTTP request, scheduler job or download before auto-update installs (0–1440) |
| `drain_timeout_s` | `int` | `60` | Seconds a graceful stop waits for in-flight work (see [Stopping the Server](#stopping-the-server)) |

`check`, `interval_hours`, `auto_apply`, `auto_apply_scope`, `auto_apply_delay_hours`,
`auto_apply_window` and `idle_minutes` can be changed without a restart through
`PUT /api/server/config`, e.g. `{"updates": {"check": false, "interval_hours": 6}}`: the change is
saved to the config file and applied at once (auto-update reads it at its next check, within
15 s). Only these keys are accepted (`drain_timeout_s` is read from the file at startup); a request that sets `allow_apply` is refused with 400; any other keys already in the file's
`updates` block are kept as they are. `GET /api/server/config` returns the current values as
`updates`. An invalid `updates` block in the file is ignored at startup with a warning: the defaults apply, except that `allow_apply` and `auto_apply` are off, so a typo in any key cannot turn installing back on. `apply_blocked_reason` then names the invalid key. Fixing the block over `PUT /api/server/config` does not turn apply back on: `allow_apply` is read from the file at startup, so apply stays off, and the reason says so, until the server restarts.

#### Browser origins and CORS

`allowed_origins` defaults to `[]`: other browser origins receive no CORS approval,
and untrusted cross-origin writes are refused before handlers, drain accounting or
request-body processing. This applies across the server, including `/api/*`,
update apply/rollback, `/v1/*` inference endpoints and future routes.

**Migrating a browser UI hosted elsewhere:** add the UI's full origin to the
top-level server configuration and restart the server. For example:

```json
"allowed_origins": ["https://chat.example.test", "http://localhost:3000", "https://[2001:db8::1]:8443"]
```

An origin consists of the scheme, host and effective port. Scheme and host
comparisons ignore case; `https://chat.example.test:443` matches
`https://chat.example.test`, while `http://chat.example.test` and
`https://chat.example.test:8443` are different origins. Entries must be HTTP(S)
origins without credentials, paths (including a trailing `/`), query strings or
fragments. `null`, partial wildcards such as `https://*.example.test`, and
non-string entries are invalid. Invalid configuration fails startup, including
`--self-test`, even if the array also contains `"*"`.

The same policy applies to every method and path:

1. `GET`, `HEAD` and `OPTIONS` are exempt from the write guard.
2. For every other method, a matching allowlisted `Origin` or wildcard mode
   permits the request.
3. Otherwise, if `Sec-Fetch-Site` is present, only `same-origin` and `none`
   pass. `same-site`, `cross-site`, empty and unknown values are refused,
   even if `Origin` matches `Host`.
4. Only when `Sec-Fetch-Site` is absent, a present `Origin` must have the same
   host and effective port as `Host`. If `Host` omits its port, the Origin
   scheme's default port is used. Empty, malformed, multiple or opaque/null
   origins cannot establish this match.
5. Requests with neither header pass unchanged.

An absent `Origin` cannot match an allowlist entry. A refusal returns HTTP `403`
with the OpenAI-shaped JSON error `type: invalid_request_error`,
`code: cross_origin_request`, `param: null` and an explanatory message. Refused
writes still return `403` while the server is draining.

The bundled dashboard uses relative requests and needs no allowlist entry.
`Sec-Fetch-Site: same-origin` takes precedence over Origin/Host comparison,
so same-origin dashboard requests still work behind a TLS proxy that rewrites
`Host`. Forwarded headers do not establish additional trusted origins. Native
SDKs, CLI tools, scripts and proxies sending neither browser header continue
to work. This policy adds no custom-header, JSON-only or nonempty-body
requirement; existing multipart uploads and bodyless POST/PUT/DELETE actions
remain supported subject to the existing request limits.

For an allowlisted request Origin, responses reflect that validated Origin in
`Access-Control-Allow-Origin` and add `Origin` to `Vary`, preserving existing
tokens. Unlisted or absent origins receive no CORS approval, including on the
`204` OPTIONS response. Approved preflights allow
`GET, HEAD, POST, PUT, PATCH, OPTIONS, DELETE`, headers `Content-Type, Authorization`,
and a max age of 86400 seconds. CORS credentials are not enabled.

The standalone entry `"*"` explicitly restores legacy permissiveness:
`"allowed_origins": ["*"]` disables the write restriction, including for requests
with only Fetch Metadata, and emits `Access-Control-Allow-Origin: *`.
It produces a startup warning after logging is initialized. Use explicit origins
to trust selected browser UIs instead. Changes to this setting require a restart;
existing config-save operations preserve it, but there is no dashboard editor
or live reload for it.

**Security limits:** the server still has no authentication. Direct clients able
to reach the port remain trusted. Approved origins get server-wide access,
including admin routes; this is not a per-route permission system. DNS rebinding
is not addressed.

#### Request limits

`max_request_body_mb` bounds the complete serialized HTTP entity on every method
and path, including `GET /health` and unknown routes. Exactly the cap is allowed;
a declared body above it is discarded with bounded memory and returns `413`,
with `error.type="invalid_request_error"`, `error.code="request_too_large"` and
a message naming the configured byte limit and `max_request_body_mb`.

Every `Transfer-Encoding` header is refused with `411` / `length_required`.
PATCH without `Content-Length` is also refused with `411` / `length_required`,
even for an empty body. Send finite bodies with `Content-Length` (use `0` for
an empty PATCH). `Content-Encoding` supports only
`identity` (case-insensitive, with surrounding whitespace allowed); other
encodings return `415` / `unsupported_content_encoding`. These refusals use
the same error type, happen before reading a body, and close the connection.
Multipart and JSON Content-Type values, bodyless REST actions, `Accept-Encoding`,
and compressed responses remain supported.

The cap includes multipart boundaries and form fields, plus JSON and base64
overhead. A 32 MiB file plus multipart overhead can exceed a 32 MiB request cap.
Raise `max_request_body_mb` and restart for longer audio uploads, allowing room
for the entire entity. This HTTP cap is separate from the existing 20 MiB
per-image encoded-data limit (the image bytes after base64 decoding).

The setting is validated at startup and by `--self-test`, before model loading
or listening. An explicit value must be a positive JSON integer whose byte
conversion fits the server's size type. Zero, negatives, booleans, strings,
fractions, null, and overflow fail with a diagnostic naming the setting.
Changes take effect after restart.

### Stopping the Server

On `SIGTERM` or `SIGINT` (`systemctl stop`, `docker stop`, Ctrl-C) the server drains before it exits:

1. New requests that pass the browser-origin guard get `503` with `Retry-After` and the error code `server_shutting_down`; refused cross-origin writes get `403` first.
2. In-flight requests (streamed responses until their last chunk is written), scheduler jobs and model downloads get up to `updates.drain_timeout_s` to finish.
3. The server stops listening, stops the inference scheduler, unloads every model, logs `shutdown complete` and exits `0`.

A second signal exits at once (`128+signal`). A signal that arrives before the server is listening (while it clones `arbiterAI_config`, loads startup models or runs `--self-test`) also exits at once, with `128+signal`: there is nothing to drain yet. If requests are still running 5 seconds after the drain timeout, the server logs that and exits `1` without unloading models; downloads still running then are abandoned.

A stop also stops self-update. An apply that reaches the swap after the stop is cancelled (`.update/` is removed), and so is a rollback that has not swapped yet. One that is moving directories is let finish before the server exits, so `bin/` is never left half moved. An apply still downloading, verifying or self-testing is not waited for: the process exits around it, and the `.update/` it leaves is cleared by the next apply. The stop itself does not mark its release failed: a self-test that the stop's signal ends (systemd sends it to the whole cgroup; the self-test is then either killed by `SIGTERM`/`SIGINT` or, like any server not yet listening, exits `128+signal`, e.g. 143) is recorded in `update-history.json` (if it lands before the process exits) as an attempt whose `last_error` says "the server is stopping", but the version is not added to `failed`, so auto-update tries it again after the next start. Such a self-test end waits up to 5 s for the server's stop to reach the updater before it counts against the release; any other end (another signal, another exit status) counts at once. A stop that comes while the server drains to restart into an update wins: the server exits instead of `execv`ing, and the supervisor starts the new install, in probation, the next time it starts the service.

### Examples

```bash
# Start with a config file
./arbiterAI-server --config /etc/arbiterai/server_config.json

# Short form
./arbiterAI-server -c server_config.json

# Check a config (or a new binary) without starting the server
./arbiterAI-server --self-test -c server_config.json

./arbiterAI-server --version
```

### Running as a service

The release tarball (`arbiterAI-server-vX.Y.Z-linux-x64.tar.gz`) ships two supported ways to run the
server, each of which restarts it when it crashes:

- **systemd**: `share/arbiterAI/systemd/arbiterai-server.service`, with the example config
  `share/arbiterAI/examples/server.systemd.json`.
- **Docker**: the image `ghcr.io/caseymcc/arbiterai-server:vX.Y.Z` / `:latest`, built from the tarball by
  [`docker/server.Dockerfile`](../docker/server.Dockerfile), run with
  [`docker/compose.yaml`](../docker/compose.yaml) (also in the tarball as `share/arbiterAI/docker/compose.yaml`)
  and the example config `share/arbiterAI/examples/server.docker.json`. The image's release sits
  in `/opt/arbiterAI-dist`; the server runs from the install volume `/opt/arbiterAI`, which the
  entrypoint (`share/arbiterAI/docker/entrypoint.sh`, under tini) brings up to the image with
  `arbiterAI-server --seed /opt/arbiterAI` before every start. `--seed <root>` first rolls back a
  version that crashed during its probation, then copies the image into an empty root, or swaps a
  newer image in (with `bin.prev` and a probation of its own) unless that version is in `failed`,
  and otherwise leaves the root alone. A newer image that cannot be copied in (a full volume, say)
  leaves the root's own version running (`Seed: kept vA, cannot install vB: …` on stderr). So an update from the dashboard survives a new container,
  `docker compose pull` of a newer image still updates, and an older image never downgrades.

The install steps are in the tarball's README ([`packaging/server/README.md`](../packaging/server/README.md)):
"Running under systemd" and "Running under Docker". Both declare their restart policy to the server
with `ARBITERAI_SUPERVISOR` (`systemd` / `docker`).

To build the tarball and the image from a checkout instead of a release:

```bash
./runDocker.sh ./build.sh release
./runDocker.sh ./scripts/packageServer.sh build/linux_x64_release "$(./scripts/version.sh get)" dist
docker build -f docker/server.Dockerfile --build-arg VERSION="$(./scripts/version.sh get)" \
    -t ghcr.io/caseymcc/arbiterai-server:latest dist
./scripts/checkServerImage.sh ghcr.io/caseymcc/arbiterai-server:latest "$(./scripts/version.sh get)"
```

`scripts/checkServerImage.sh` is the image check CI runs on every PR: `--version`, `--self-test` on a
read-only `/config`, a start followed by a clean `docker stop`, a crash that the restart policy
recovers, and an install volume that is seeded on the first start (with tini as PID 1 and apply
allowed under `supervisor: docker`) and kept by the next container.

#### Checking a service install by hand

These are the checks for a new install (or a change to the unit, the image or the drain). They need a
host with systemd or Docker.

**systemd** (clean Ubuntu 24.04 host, following the README's "Running under systemd" steps):

1. The server starts:
   ```bash
   systemctl status arbiterai-server          # active (running)
   curl -s localhost:8080/health              # {"status":"ok",...}
   ```
2. A stop drains and exits cleanly, well within `TimeoutStopSec=120`:
   ```bash
   time systemctl stop arbiterai-server
   journalctl -u arbiterai-server -n 20 | grep "shutdown complete"
   systemctl show arbiterai-server -p ExecMainStatus -p Result   # ExecMainStatus=0, Result=success
   ```
3. A crash is restarted after `RestartSec=5`:
   ```bash
   systemctl start arbiterai-server
   OLD=$(systemctl show -p MainPID --value arbiterai-server)
   kill -SEGV "$OLD"
   sleep 8
   journalctl -u arbiterai-server -n 200 | grep "FATAL SIGNAL"
   systemctl show arbiterai-server -p MainPID -p NRestarts       # a new MainPID, NRestarts=1
   curl -s localhost:8080/health
   ```

**Docker Compose** (following the README's "Running under Docker" steps):

1. `docker compose up -d`, then `curl -s localhost:8080/health` answers.
2. A stop is clean, not Docker's SIGKILL after 10 s:
   ```bash
   time docker compose stop                    # a second or two, not 10 s
   docker inspect -f '{{.State.ExitCode}}' "$(docker compose ps -aq arbiterai-server)"   # 0
   docker compose logs arbiterai-server | grep "shutdown complete"
   ```
3. A crash of the server restarts the container. Signal the server itself: `docker kill -s SEGV`
   signals PID 1, which is `tini`; tini does not forward synchronous signals such as SIGSEGV, and as
   PID 1 it ignores them, so nothing happens.
   ```bash
   docker compose start
   docker compose exec arbiterai-server sh -c \
       'for p in /proc/[0-9]*; do [ "$(cat $p/comm)" = arbiterAI-serve ] && kill -SEGV ${p#/proc/}; done; true'
   sleep 5
   docker inspect -f '{{.RestartCount}}' "$(docker compose ps -q arbiterai-server)"   # 1
   docker compose logs arbiterai-server | grep "FATAL SIGNAL"
   curl -s localhost:8080/health
   ```
4. A GPU is detected, on an NVIDIA or an AMD/Intel host: uncomment the matching GPU block in
   `compose.yaml`, `docker compose up -d` again, then
   ```bash
   curl -s localhost:8080/api/hardware        # "gpus" lists the card, with its VRAM
   ```

#### Checking self-update by hand

These need two published releases: **A**, one with self-update, and a newer **B** (say `0.1.20`
and `0.1.21`). Replace `A` and `B` in the commands. `POST /api/update/check` makes the server see B
at once instead of at its next daily check. Each check below says what to look for.

**systemd** (A installed from its tarball as in the README's "Running under systemd"):

1. The Update button installs B in place, with no restart that systemd sees:
   ```bash
   curl -s -X POST localhost:8080/api/update/check | jq '{latest, can_apply, supervisor}'   # "B", true, "systemd"
   PID=$(systemctl show -p MainPID --value arbiterai-server)
   # dashboard: Update to vB, then OK in the dialog (or: curl -X POST localhost:8080/api/update/apply -d '{"version":"B"}')
   until [ "$(curl -s localhost:8080/api/version | jq -r .version)" = B ]; do sleep 1; done
   systemctl show -p MainPID -p NRestarts arbiterai-server   # MainPID=$PID, NRestarts=0
   curl -s localhost:8080/api/update | jq '{current, prev_version, rollback_available}'      # "B", "A", true
   journalctl -u arbiterai-server -n 300 | grep -E "Update:|Restarting as"
   ```
   The dashboard page reloads by itself and shows "Updated from vA" under the header.
2. A crash during probation, the first 60 s after the restart, is rolled back. Do step 3 first:
   apply only installs a version newer than the running one, so B can be installed again only once
   A runs (the button still offers B then, though auto-update skips it).
   ```bash
   curl -s -X POST localhost:8080/api/update/apply -d '{"version":"B"}'
   until [ "$(curl -s localhost:8080/api/version | jq -r .version)" = B ]; do sleep 1; done
   kill -SEGV "$(systemctl show -p MainPID --value arbiterai-server)"     # within 60 s
   sleep 10
   curl -s localhost:8080/api/version | jq -r .version                      # A
   curl -s localhost:8080/api/update | jq '{update_error, auto}'           # "vB failed to start, rolled back"
   ls /opt/arbiterAI                                                        # no bin.prev, no update-state.json
   ```
3. Roll back by hand. After a good update has run for a minute, "Roll back to vA" under the header,
   or the command below. The PID stays the same, as in step 1.
   ```bash
   curl -s -X POST localhost:8080/api/update/rollback
   ```
4. A clean restart during probation keeps B: `systemctl restart arbiterai-server` within 60 s of an
   update, and `/api/version` still says B afterwards.

**Docker Compose** (as in the README's "Running under Docker", with
`image: ghcr.io/caseymcc/arbiterai-server:vA` in `compose.yaml`):

1. The first start seeds the install volume, and the Update button installs B there:
   ```bash
   docker compose up -d
   docker compose logs arbiterai-server | grep "Seed: installed vA"
   curl -s -X POST localhost:8080/api/update/check | jq '{latest, can_apply, supervisor}'   # "B", true, "docker"
   # dashboard: Update to vB, OK
   until [ "$(curl -s localhost:8080/api/version | jq -r .version)" = B ]; do sleep 1; done
   docker inspect -f '{{.RestartCount}}' "$(docker compose ps -q arbiterai-server)"            # 0
   docker compose exec arbiterai-server cat /proc/1/comm                                      # tini
   ```
2. The volume survives a new container: `docker compose down && docker compose up -d`, then
   `/api/version` says B and the logs say `Seed: kept vB (the image has vA)`.
3. A crash during probation is rolled back on the restart Docker does (install B again first, as for
   systemd, then within 60 s):
   ```bash
   docker compose exec arbiterai-server sh -c \
       'for p in /proc/[0-9]*; do [ "$(cat $p/comm)" = arbiterAI-serve ] && kill -SEGV ${p#/proc/}; done; true'
   sleep 10
   curl -s localhost:8080/api/version | jq -r .version                      # A
   curl -s localhost:8080/api/update | jq .update_error                     # "vB failed to start, rolled back"
   ```
4. `docker compose pull` of a newer image updates the volume. Start from an empty volume on A
   (`docker compose down`, `docker volume rm <project>_install`, `docker compose up -d`), then
   change the image tag to `vB` (or `latest`):
   ```bash
   docker compose pull && docker compose up -d
   docker compose logs arbiterai-server | grep "Seed: updated vA to vB"
   curl -s localhost:8080/api/version | jq -r .version                      # B
   ```
   Going back to `vA` in `compose.yaml` leaves the volume on B (`Seed: kept vB`). Deleting the
   volume resets it.

---

## 3. API Reference

All endpoints return JSON. Request bodies must be `Content-Type: application/json`.

### 3.1 OpenAI-Compatible Endpoints

These endpoints follow the [OpenAI API specification](https://platform.openai.com/docs/api-reference) so existing OpenAI client libraries can be used as-is by pointing them at the server's base URL.

#### `POST /v1/chat/completions`

Create a chat completion. Supports both streaming and non-streaming modes.

**Request body:**

```json
{
  "model": "gpt-4",
  "messages": [
    {"role": "system", "content": "You are a helpful assistant."},
    {"role": "user", "content": "Hello!"}
  ],
  "temperature": 0.7,
  "max_tokens": 1024,
  "stream": false,
  "top_p": 1.0,
  "seed": 42,
  "presence_penalty": 0.0,
  "frequency_penalty": 0.0,
  "stop": ["\n"],
  "tools": [
    {
      "type": "function",
      "function": {
        "name": "get_weather",
        "description": "Get current weather",
        "parameters": {
          "type": "object",
          "properties": {
            "location": {"type": "string"}
          },
          "required": ["location"]
        }
      }
    }
  ],
  "tool_choice": "auto"
}
```

**Per-request thinking** (local template inference, ordinary and streaming):

```json
{
  "model": "my-local-qwen3",
  "messages": [{"role": "user", "content": "What is 17 * 23?"}],
  "chat_template_kwargs": {"enable_thinking": false}
}
```

`chat_template_kwargs.enable_thinking` is an optional boolean extension. It controls prompt rendering
and the reasoning-budget sampler before generation; hiding `reasoning_content` is not the mechanism.

| Request value | Effective reasoning budget |
|---------------|----------------------------|
| Omitted | The model's configured `runtime_options.reasoning_budget`, including its unlimited default |
| `false` | Zero, regardless of the configured budget |
| `true` | Configured zero becomes unlimited; a positive cap is preserved; an unlimited default stays unlimited |

`false` disables the reasoning phase and returns the final answer in `message.content` or SSE
`delta.content`, without nonempty reasoning content or exposed reasoning/control tags. If a template
already opens a reasoning block, the sampler may generate structural closing tokens; those count as
completion tokens but are not answer content or a reasoning phase. `true` permits reasoning; it does not
guarantee a reasoning block on every answer. `max_tokens` must still allow room for the answer.

Explicit overrides require the local `llama` provider, the normal template/parser path (no explicit
`api_format`), and a loaded template with both a verified `enable_thinking` switch and usable reasoning
sampler tags. Qwen3's supported template is an example. Unknown templates, fallback ChatML, and templates
without this capability, including the known non-reasoning Qwen2.5 template, reject both explicit values.
Missing parser tags alone never establish that an unfamiliar model cannot reason. Cloud/remote providers
and explicit `api_format: "harmony"` or `"think_tags"` also reject overrides. Omission preserves their
existing behavior. The same rule covers local multimodal requests.

Unsupported overrides return HTTP 400 with `type: "invalid_request_error"` and
`param: "chat_template_kwargs.enable_thinking"`. Provider/format checks precede requested-variant loading;
template checks may load the model, but finish before generation or a streaming 200/SSE headers, even
when preparation takes longer than two seconds.

When present, `chat_template_kwargs` must be an object and `enable_thinking` must be a JSON boolean.
Strings, numbers, arrays, objects and `null` are invalid member values. Invalid containers use
`param: "chat_template_kwargs"`; invalid members use `param: "chat_template_kwargs.enable_thinking"`.
These type checks return the same 400 envelope before variant loading, dispatch or SSE setup.
Missing kwargs, `{}`, or kwargs without `enable_thinking` leave the override unset. Other keyword names
retain their existing handling; this extension does not forward arbitrary template kwargs or add a
top-level `enable_thinking` alias.

The resolved budget belongs to the request, including queued/streaming work. Alternating false, true
and omitted requests does not change active runtime options or reload the model to apply the control.
Response-cache keys distinguish all three states; KV reuse compares the rendered prompt and generation
prefix, so a changed thinking prompt cannot reuse incompatible prompt state.

**Request priority** (ordinary and streaming):

`priority` is an optional JSON integer in [-2147483648, 2147483647]. Lower signed values receive earlier
handling locally; absence is effective 0. Use absence or explicit 0 for interactive work, 10 for background
work, or a negative value such as -5 for a higher rank. The rank covers the whole text request, including
its own prefill; the server does not infer urgency from whether a request is prefilling or generating.
Numeric gaps are ranks, not weights.

```json
{"model":"my-local-model","messages":[{"role":"user","content":"Explain this result."}]}
```
```json
{"model":"my-local-model","priority":0,"stream":true,"messages":[{"role":"user","content":"Explain this result."}]}
```
```json
{"model":"my-local-model","priority":10,"messages":[{"role":"user","content":"Summarize this archive."}]}
```
```json
{"model":"my-local-model","priority":-5,"messages":[{"role":"user","content":"Handle this urgent request."}]}
```

Fractions, floating-point spellings such as `0.0` or `1e1`, booleans, strings, `null` and out-of-range
integers return HTTP 400 with `type: invalid_request_error` and `param: priority`. This check precedes
model-variant loading, scheduling and SSE headers in both modes.

For the OpenAI-compatible provider, the outgoing request contains `priority` only when explicitly supplied,
including explicit 0; absence stays absent. Backend support varies and a server may reject this extension.
Forwarding to vLLM does not enable its priority scheduling; that must be configured on the remote server.
Remote scheduling and fairness belong to that backend, with no universal cloud priority guarantee.
The local policy is described under [Request priority and fairness](#request-priority-and-fairness).

**Non-streaming response** (`stream: false` or omitted):

```json
{
  "id": "chatcmpl-abc123...",
  "object": "chat.completion",
  "created": 1711000000,
  "model": "gpt-4",
  "choices": [
    {
      "index": 0,
      "message": {
        "role": "assistant",
        "content": "Hello! How can I help?"
      },
      "finish_reason": "stop"
    }
  ],
  "usage": {
    "prompt_tokens": 12,
    "completion_tokens": 8,
    "total_tokens": 20
  }
}
```

A local model's response also carries llama-server's `timings` (`cache_n`, `prompt_n`, `prompt_ms`, `prompt_per_second`,
`predicted_n`, `predicted_ms`, `predicted_per_second`), streaming in the chunk with the `finish_reason`. `cache_n` is the
prompt cells `cache_prompt` actually reused from resident or restored sequence state, `prompt_n` those processed, and `prompt_per_second`
counts only those; `usage.prompt_tokens` is the whole prompt. In `/api/stats`, each request's `prompt_tokens_per_second`
likewise counts the processed tokens (`cached_prompt_tokens` gives the rest), and the average prompt speed leaves out
the requests that reused cached tokens. When it
speculated, `usage` adds `draft_tokens` and `draft_accepted_tokens`, and `timings` adds `draft_n` and
`draft_n_accepted`: the tokens drafted and those the model kept.

Successful non-streaming local scheduler responses also include the integer
`usage.prompt_tokens_details.cached_tokens`, equal to the same response's `timings.cache_n`.
Known zero reuse is reported explicitly as `"cached_tokens": 0`, including a cold prompt or a request
with `cache_prompt: false`. Cached tokens are already part of `usage.prompt_tokens`; they are neither
subtracted from the prompt count nor added again to `total_tokens`. For example, a local response
with 100 prompt tokens, 60 cached tokens and 5 completion tokens contains:

```json
{
  "usage": {
    "prompt_tokens": 100,
    "completion_tokens": 5,
    "total_tokens": 105,
    "prompt_tokens_details": {
      "cached_tokens": 60
    }
  },
  "timings": {
    "cache_n": 60,
    "prompt_n": 40,
    "predicted_n": 5
  }
}
```

This excerpt omits the other response and timing fields. The server adds this cache detail only
from a completed local scheduler measurement; it does not invent cache counts for remote providers
or for a local stream whose final metadata has not been published.

**Streaming response** (`stream: true`):

Returns `text/event-stream` with Server-Sent Events. Each event is a `data:` line containing a JSON chunk:

```
data: {"id":"chatcmpl-abc123...","object":"chat.completion.chunk","created":1711000000,"model":"gpt-4","choices":[{"index":0,"delta":{"role":"assistant","content":"Hello"},"finish_reason":null}]}

data: {"id":"chatcmpl-abc123...","object":"chat.completion.chunk","created":1711000000,"model":"gpt-4","choices":[{"index":0,"delta":{"content":"!"},"finish_reason":null}]}

data: {"id":"chatcmpl-abc123...","object":"chat.completion.chunk","created":1711000000,"model":"gpt-4","choices":[{"index":0,"delta":{},"finish_reason":"stop"}]}

data: [DONE]
```

If `stream_options.include_usage` is `true`, a final chunk with usage statistics and `"choices": []`
is included after the chunk with `finish_reason` and before `[DONE]`. For a completed local scheduler
request, its `usage.prompt_tokens_details.cached_tokens` equals `timings.cache_n` in that preceding
finish chunk, including explicit zero reuse. The full-prompt counts and totals follow the local example
above. Omitting `stream_options` or `include_usage`, or setting `include_usage: false`, emits no usage chunk.

**Warm a local text prompt without generating:**

Explicit `"max_tokens": 0` on a local llama.cpp text model renders the full prompt and completes its
inference-state lookup/prefill, then returns without sampling. Tools, chat-template inputs, reasoning
configuration and any assistant generation prefix still participate in rendering. This includes Harmony;
zero does not expand into its usual positive generation budget. No content, reasoning, tool calls or
speculative reply tokens are generated. Image/multimodal retention guarantees are outside this contract.

```bash
curl http://localhost:8080/v1/chat/completions \
  -H 'Content-Type: application/json' \
  -d '{
    "model": "your-local-model",
    "messages": [{"role": "user", "content": "Explain this function: ..."}],
    "max_tokens": 0
  }'
```

Use a configured local text model name. `"max_completion_tokens": 0` is an equivalent alias;
`max_tokens` takes precedence when both fields are present. Omitted and positive limits retain normal
generation behavior. Negative explicit limits and zero on unsupported providers return HTTP 400
(`invalid_request_error`) before provider dispatch or successful SSE headers, including when an old
completion-response cache entry exists.

A successful non-streaming warm response uses the normal completion envelope, with an assistant
message whose `content` is `""`, no reasoning or tool calls, and `finish_reason: "length"`.
`usage.prompt_tokens` counts the entire rendered prompt, `completion_tokens` is 0, and `total_tokens`
equals `prompt_tokens`. `timings.cache_n` counts reused prompt tokens; `timings.prompt_n` counts the
remaining prompt tokens processed, and `predicted_n` is 0. Prompt cache details follow the rules above.
These counts describe actual inference work; loading a model, tokenizing, or returning an old empty
response does not establish warming.

With `"stream": true`, the stream contains protocol metadata (including the assistant role), the final
`"length"` status and local timings, then `[DONE]`. There are no generated content, reasoning or tool-call
deltas. Add `"stream_options": {"include_usage": true}` for the usual final usage chunk with empty
`choices` and zero completion tokens. The final success status follows successful prompt processing
and resident-state retention. Prompt/template validation, context limits, cancellation, timeout and unload
errors still follow the ordinary request lifecycle; failure does not acknowledge successful warming.

Warming bypasses completion-response cache reads and writes. It instead leaves reusable inference
state in the model's current resident slot, on a best-effort basis, and releases that slot for other
requests. To benefit, submit a later generating request with the same model variant, adapters and
rendered prompt prefix, leaving `cache_prompt` enabled (the local default). Message order, tools,
template inputs, reasoning settings and generation-prefix inputs can change that prefix. A changed
prompt can reuse its compatible shared portion; incompatible model or adapter state is not reused.
Tail re-decode or checkpoint rollback can require processing some tokens again, so full reuse and a
zero-work generation start are not guaranteed. `cache_prompt: false` forces fresh prefill for that request.

The caller chooses when to submit a warm request, for example while preparing other work or to re-warm
an idle conversation. It uses normal scheduling and inference capacity. Set `"priority": 10` explicitly
for background warming; absence remains effective 0 and warming is never classified as background
automatically. Priority does not reserve admission. Completion does not pin or reserve a slot.
Replacement, unloading or restart can discard the state, and later generation then performs correct
cold prefill. No durable checkpoint or disk persistence is promised.

**Image input (vision models):**

`content` may be an array of content parts. Text parts are concatenated; image parts are passed to the
model's vision encoder:

```json
{
  "model": "Qwen3-VL-32B-Thinking",
  "messages": [
    {"role": "user", "content": [
      {"type": "text", "text": "What is in this image?"},
      {"type": "image_url", "image_url": {"url": "data:image/png;base64,iVBORw0KGgo..."}}
    ]}
  ],
  "max_tokens": 256
}
```

- Both `{"type": "image_url", "image_url": {"url": "..."}}` and the Responses-API spelling
  `{"type": "input_image", "image_url": "..."}` are accepted. `detail` is accepted and ignored.
- Only `data:` URIs are decoded. Remote `http(s)` image URLs are **not** fetched (server-side fetching
  of client-supplied URLs is an SSRF surface) and return `400 invalid_request_error`.
- Only PNG and JPEG are accepted, recognized by file bytes rather than the declared image MIME type.
  GIF and BMP support is intentionally removed, along with all other formats.
- Each image may contain at most 20 MiB of encoded file bytes **after base64 decoding**; this is not
  a limit on decoded RGB pixels. Each side must be positive and at most 8192 pixels. Across the complete
  request (all messages/history), at most 32 images and 67,108,864 declared pixels (8192×8192) are allowed.
- Invalid image bytes, metadata or limits return HTTP 400 (`invalid_request_error`, `invalid_content`,
  `param: messages`) before variant loading, queueing or starting SSE, for both streaming and ordinary
  requests. Diagnostics number images from 1 across all messages. Header validation does not guarantee
  that the complete bitmap will decode.
- Header checks require a llama-enabled build. Llama-disabled servers retain modality-only checking
  after data-URI parsing, including `unsupported_content` for text-only models.
- Sending an otherwise valid image to a model that does not declare `"image"` in `input_modalities` returns
  `400 invalid_request_error` with code `unsupported_content`.
- Image tokens count toward `usage.prompt_tokens`. A single image can be well over a thousand tokens on
  models with dynamic resolution (e.g. Qwen3-VL).
- Prompt-prefix KV reuse (`cache_prompt`) covers images too: the cells of an image are reused only for the
  same image.
- `runtime_options.image_min_tokens` / `image_max_tokens` bound how many tokens an image expands to.
  llama.cpp recommends a floor of 1024 for Qwen-VL grounding accuracy; raising the floor raises both
  accuracy and prompt cost.

**Reasoning models:**

Models configured with `api_format: "think_tags"` (Qwen3 Thinking, DeepSeek-R1 distills) wrap their
chain-of-thought in `<think>…</think>`. The server splits it out so `content` holds only the answer:

```json
{"message": {"role": "assistant",
             "content": "The image has red on the left and blue on the right.",
             "reasoning_content": "So, let's look at the image. It's split into..."}}
```

When streaming, reasoning arrives as `delta.reasoning_content` and the answer as `delta.content`, so a
client can render or hide the thinking as it comes in. `api_format: "harmony"` (gpt-oss) splits its
analysis channel the same way.

**Notes:**

- `max_tokens` and `max_completion_tokens` are both accepted; `max_tokens` wins when both are supplied.
  Explicit zero warms supported local text prompts as described above; negative limits are invalid.
- `finish_reason` is `"length"` when the output stopped at `max_tokens` (local models, streaming and not), `"stop"` at the end of the answer or a `stop` sequence, and `"tool_calls"` when the model called tools.
- Sampling on local models: see *Sampling fields* below.
- Structured output on local models: see *Structured output* below.
- Reasoning and tool calls on local models: see *Local models: chat template, reasoning and tool calls* below.
- `n`, `logprobs` and `user` are accepted but ignored.
- Tool calling follows the OpenAI `tools` array format; for local models see below.

**Sampling fields.** Local (llama) models take llama-server's sampling fields, by llama-server's names; cloud
providers ignore the ones they do not support. A field the request leaves out comes from the model's
`runtime_options.sampling` (see *The options* under `POST /api/models/:name/load`), else from the GGUF's
`general.sampling.*` metadata (temperature, top_k, top_p, min_p, xtc_probability, xtc_threshold,
repeat_penalty, repeat_last_n, mirostat, mirostat_tau, mirostat_eta and the sampler order, as llama.cpp reads
them), else from llama.cpp's default below. A llama-only field (`top_k` … `samplers`) of the wrong type, or
outside the range or valid values `GET /api/runtime-options` lists for it, is refused with 400; a GGUF value
outside the range is left out.

| Field | Default | Effect | Honoured by |
|-------|---------|--------|-------------|
| `temperature` | 0.8 | 0 (or less) decodes greedily. With none from the request, the config or the GGUF, local models sample at 0.8, as llama-server does. | all |
| `top_p` | 0.95 | Keep the likeliest tokens whose probabilities add up to P; 1 is off. | all |
| `presence_penalty`, `frequency_penalty` | 0 | Penalties on the last `repeat_last_n` tokens: once per token, and per occurrence. | llama, OpenAI, DeepSeek, OpenRouter |
| `seed` | random | The same seed and request give the same completion. | llama |
| `logit_bias` | none | `{"<token id>": bias}` (OpenAI's map form); -100 bans a token. A key that is not a token id is refused with 400; an id outside the model's vocabulary is ignored. | llama |
| `top_k` | 40 | Keep the K likeliest tokens; 0 keeps all. | llama |
| `min_p` | 0.05 | Drop tokens less likely than P times the likeliest; 0 is off. | llama |
| `typical_p` | 1 | Locally typical sampling; 1 is off. | llama |
| `top_n_sigma` | -1 | Keep the tokens within n standard deviations of the top logit; -1 is off. | llama |
| `min_keep` | 0 | The fewest tokens each sampler keeps. | llama |
| `repeat_penalty` | 1 | Penalty on the tokens of the last `repeat_last_n`; 1 is off. | llama |
| `repeat_last_n` | 64 | The window of the penalties; 0 is off, -1 the model's training context, which is also the most it takes. | llama |
| `ignore_eos` | `false` | Ban the end-of-generation tokens: the output runs to `max_tokens`. | llama |
| `dry_multiplier`, `dry_base`, `dry_allowed_length`, `dry_penalty_last_n` | 0, 1.75, 2, 64 | DRY ("don't repeat yourself"): a penalty of multiplier × base^(length − allowed length) on tokens that extend a repeated sequence; multiplier 0 is off; window -1 is the training context, which is also the most it takes. | llama |
| `dry_sequence_breakers` | `["\n", ":", "\"", "*"]` | Strings that end a repeated sequence for DRY. | llama |
| `xtc_probability`, `xtc_threshold` | 0, 0.1 | XTC ("exclude top choices"): with this probability, drop the tokens above the threshold but the least likely of them; probability 0 is off. | llama |
| `mirostat`, `mirostat_tau`, `mirostat_eta` | 0, 5, 0.1 | Mirostat 1 or 2 (0 off) with its target entropy and learning rate; it replaces top_k, top_p, min_p, typical_p and XTC. | llama |
| `dynatemp_range`, `dynatemp_exponent` | 0, 1 | Dynamic temperature: varies by up to the range with the entropy; 0 is off. | llama |
| `samplers` | `["penalties", "dry", "top_n_sigma", "top_k", "typ_p", "top_p", "min_p", "xtc", "temperature"]` | The chain, in order; a sampler left out does not run. Names outside this list are refused with 400. A seeded random pick always ends the chain, so an order without `temperature` samples at temperature 1, not greedily. | llama |

**`cache_prompt`** (local models; llama-server's field and default): `true` unless the request gives `false`.
An actually restorable common prefix from an idle resident slot or the opt-in
[host session cache](#shared-host-session-cache) avoids prefill; `timings.cache_n`
counts actual reused cells. At least one prompt token is decoded for fresh logits.
With `false` the whole prompt is processed, bypassing both reuse paths and portable
boundary publication. Assignment may still admit a previously completed outgoing text session.

**`prompt_cache_key`** is an optional string naming a cached conversation for local
soft affinity. When the body field is absent, the server uses the
`x-session-affinity` HTTP header (header names are case-insensitive). Key values
are opaque and case-sensitive. An explicitly empty body string disables affinity
and ignores the header; an empty fallback header also disables affinity. With
neither input, no key is generated. The effective key has a **256-byte** local
limit, measured after JSON decoding. A body field of any other type, including
null, or an oversized effective key returns an OpenAI-shaped HTTP 400 before
variant loading or scheduling. An ignored fallback is not validated. Keys are
kept out of ordinary request logs and provide no tenant isolation.

For example, send the name in the JSON body:

```sh
curl http://localhost:8080/v1/chat/completions \
  -H 'Content-Type: application/json' \
  -d '{"model":"my-local-model","prompt_cache_key":"task-1095","messages":[{"role":"user","content":"Continue our investigation."}]}'
```

Or use the fallback header with no body key:

```sh
curl http://localhost:8080/v1/chat/completions \
  -H 'Content-Type: application/json' \
  -H 'x-session-affinity: task-1095' \
  -d '{"model":"my-local-model","messages":[{"role":"user","content":"Continue our investigation."}]}'
```

Both forms work with streaming and non-streaming requests. A body containing
`"prompt_cache_key":""` ignores even a nonempty or oversized fallback header.
Continue sending the full conversation history; a key does not supply missing messages.

<a id="prompt-cache-affinity"></a>
**Local selection and soft protection.** A name prefers its valid idle resident
conversation entry, or a usable retained host entry when the
[shared cache](#shared-host-session-cache) is enabled. Host restoration can move
the conversation to another execution slot; slot numbers are locations, not
session identities. Token/image identity, LoRA identity/scales, context and
target/draft/rollback compatibility still determine which cells can be reused.
An unusable named host prefix causes no restore. Missing, incompatible or failed
candidates fall back to ordinary compatible-prefix selection or cold prefill;
only cells actually retained or restored count in `timings.cache_n`.

A successful keyed inference gives its surviving entry **300 seconds (five
minutes)** of soft protection, measured from completion with a monotonic clock.
Configure the load-time model runtime option
`prompt_cache_affinity_protection_seconds` with an integer ≥ 0. For example:

```sh
curl -X POST http://localhost:8080/api/models/my-local-model/load \
  -H 'Content-Type: application/json' \
  -d '{"runtime_options":{"prompt_cache_affinity_protection_seconds":300}}'
```

The same option can be set in a model config's `runtime_options`. It applies when
the engine is constructed, including Ready promotion; reload to change a running
engine. **Zero removes protection while keeping named lookup.** Expiry removes
the eviction preference, leaving a valid entry and its name usable. Admission,
save, restore, relocation and duplicate copies preserve the original successful-use
time. Failed/cancelled requests and completed-response cache hits grant no new
protection. `cache_prompt:false` bypasses named lookup and both reuse paths and
grants no new protection; overwriting an entry still invalidates its old location
unless an eligible copy survived in the shared cache.

When the preferred slot is busy, work uses another eligible idle slot immediately;
only exhaustion of all execution slots uses the existing queue. Otherwise,
destination selection first considers unprotected idle capacity, so another
conversation's common-prefix advantage cannot displace a protected entry while
unprotected capacity is available. If all idle destinations are protected, the
least recently used protected one is reclaimed. Shared byte-pressure eviction
likewise chooses eligible unprotected entries first, then protected entries by
the cache's LRU order, respecting pins and the existing cap.

Concurrent requests may use the same key. Among successful requests with valid
surviving entries, the newer engine-assigned request order wins future preference,
regardless of completion order. A failed newer request cannot erase a separate
valid entry by sharing its name. Copies have one preferred binding and do not
multiply protection. Names expire with their last valid copy or engine/context
generation: unload, Ready transition, reload, model/variant/context replacement
and runtime reset do not preserve them.

Shared caching can keep more warm text conversations than execution slots,
within `session_cache_ram_mb`; with it off, affinity is resident-only. Keys cannot
recreate evicted or incompatible tokens, allocate or reserve capacity, bypass a
memory cap, keep a model loaded, or guarantee retention, hits or fair residency.
Common prefixes remain available to unkeyed requests and other names; affinity
provides no tenant isolation. Keep keys out of ordinary logs.

The OpenAI provider forwards a supplied effective key as JSON `prompt_cache_key`
in both call modes, including an explicit empty string; absence omits it. The
ingress `x-session-affinity` header is never relayed as a header. Other cloud
providers gain no field. Local protection settings make no promise about cloud
cache duration. In C++, `ChatConfig::promptCacheKey` supplies a default and a
present `CompletionRequest::prompt_cache_key` overrides it, including `""` to
disable affinity. The client's internal session ID never supplies a key
automatically; see [the library contract](developer.md#named-prompt-cache-affinity).
Completed-response cache identity ignores the key, so a response-cache hit neither
creates nor refreshes local KV affinity.

**Message-level `cache_checkpoint`** is an optional boolean hint for local
portable text prefixes:

```json
{
  "model": "local-model",
  "messages": [
    {"role": "system", "content": "Shared instructions"},
    {"role": "user", "content": "Stable project guidelines", "cache_checkpoint": true},
    {"role": "user", "content": "The changing task"}
  ]
}
```

True means “consider a checkpoint after this message”; omitted/false means no
explicit mark. The initial system block is considered automatically. The caller
chooses whether to mark the first user message; the server never marks it
automatically. Marks are metadata only and cannot add prompt text or control
tokens, reorder messages, or affect sampling or total prompt usage. Only verified
whole-prompt token boundaries in supported text renderings may be used;
unmappable hints must be skipped explicitly.

A final-message mark is accepted but requests no extra portable snapshot or forced
prefill split, including with an appended assistant generation header. In a later
request that message may become internal and then be considered normally.
Coincident endpoints coalesce; a mark does not promise hybrid rollback to prompt end.
The maximum is 16 true marks per complete request, including final messages;
automatic system boundaries and false values do not count.
Null, numbers, strings, arrays, objects and excess true marks return HTTP 400
before variant loading, queueing or SSE, with `error.code` equal to
`invalid_cache_checkpoint` and `error.param` identifying the zero-based
`messages[i].cache_checkpoint` field.

With the shared RAM allowance below enabled, successful prefill captures complete
state at verified nonterminal endpoints before processing the changing suffix.
The automatic endpoint is the end of the initial consecutive system-message block
when another message follows. The example's explicit first-user mark adds the
guidelines endpoint. Identical compatible entries are detected before another
split/copy. Unmarked requests can reuse previously captured entries.

Mapping audits the exact effective full template source and the actual sanitized
rendering, tools and generation header, then resolves through the complete
prompt's token pieces. Supported sources are the audited Simple ChatML and pinned
Qwen2.5/Qwen3/Qwen3.5/Qwen4 templates, including effective `tool_use` selection.
Custom/unsupported sources, Harmony's custom renderer, ambiguous delimiters,
content parts, endpoints inside grouped tool-result turns, failed token-piece
round trips and byte boundaries inside a token are skipped. Debug logs identify
`messages[i]` and the skip reason; there is no per-hint HTTP status or guarantee
of a hit. Template rendering errors remain ordinary errors. `think_tags` retains
the prepared endpoints. See [mapping support](portable-prefix-mapping.md).

<a id="shared-host-session-cache"></a>
**Shared host session cache.** Add an explicit allowance to the server's startup
configuration to retain displaced completed text sessions and portable prompt
boundaries in the same RAM-only cache:

```json
{
  "host": "127.0.0.1",
  "port": 8080,
  "session_cache_ram_mb": 512
}
```

`session_cache_ram_mb` is a nonnegative JSON integer in **MiB (1,048,576 bytes)**;
absence or `0` means **off**. Negative values, booleans, floating-point values
(including `0.0`), strings, null and byte-conversion overflow are rejected before
initialization/listening, including in `--self-test`. `PUT /api/server/config` with
`{"session_cache_ram_mb": 512}` saves a new allowance to the file and applies it at once (a smaller cap
evicts down to it); the same rules reject an invalid value with 400. `GET /api/server/config` returns
the file's `session_cache_ram_mb` and the running cache as `session_cache` (the `/api/stats` fields). It is one shared cap across loaded local engines, allocated on demand,
independent of `ram_budget_mb` for Ready-model weights (whose zero means automatic).
The embedded library's byte setter can change the cap live.

No session identifier or additional slot is required. Keep sending the full message
history with `cache_prompt` omitted or true: with sufficient allowance,
A → unrelated B → continue A can restore A after B reused its slot. Assignment
prefers a usable [named entry](#prompt-cache-affinity) when supplied; otherwise it
compares compatible idle resident and host candidates by reachable prefix length
within the soft-protection destination policy, verifies tokens after hash lookup,
and prefers resident state on ties.
Published boundaries can restore into another idle slot while the original slot
is busy or after it is overwritten, without retaining the source KV.
Only the uncached suffix is prefilled. `timings.cache_n`, `timings.prompt_n` and
cached-prompt telemetry describe actual reused/fresh cells, including restoration.

Before replacement or partial resident truncation, the cache can save successful
completed text state, including decoded generated tokens, full target/draft/MTP
state and existing rollback anchors. The last emitted but undecoded token is
prefilled on the next turn. Failed/cancelled/unfinished work cannot publish a
completed-session entry, including confirmed prefixes that remain available for
resident reuse. A fully successful portable snapshot captured before a later
suffix fails remains eligible.
Image-derived sessions remain eligible for resident reuse only. Embeddings save
eligible completed text sessions before their exclusive sequence clear.
Loaded engine generation fixes the model/context and target/speculative
configuration; effective ordered LoRA identities and scales must match.
Changed tools, guidelines, templates or rendering options never authorize reuse
beyond their first actual token mismatch. Hybrid/recurrent/limited-window prefixes
require reachable saved state or an existing rollback anchor; a matching token
record alone is insufficient. Portable hybrid entries save attention KV through
`[0,N)` and recurrent state at N. A later completed hybrid session cannot invent
an earlier boundary. At least one incoming prompt token must still decode for
logits; identical/shorter prompts use an earlier eligible state or prefill safely.
Cheap per-slot partial checkpoints remain separate.

Complete separate-draft and hybrid MTP state restoration is supported where the
underlying configuration supports speculation. All five n-gram proposers rebuild
from the incoming prompt and target-verify proposals. Unsupported hybrid
separate-draft/ngram configurations explicitly disable speculation before
inference and restore target-only boundaries. Executed separate-draft coverage
uses independent contexts with compatible same weights; see the
[speculative coverage and limits](portable-prefix-regression-matrix.md).

Admission and successful host use update LRU order. The cap includes snapshots,
draft/drafter and rollback buffers, tokens, adapters, metadata (including affinity
key bytes and ownership/protection bookkeeping) and chunk index.
Preflight reservations cover full payloads and serializer/restore workspace before
allocation; an incoming entry is pinned against eviction without a full payload
copy. Oversized or budget-rejected entries are skipped. Temporary restored
records/checkpoints become ordinary resident buffers on publication. A live library
cap reduction evicts unpinned entries immediately; already-charged pins/reservations
may temporarily exceed the new cap until released, without new admissions increasing
the excess. Allocator overhead, fixed control objects, resident engine/model/device
storage and context-bounded llama.cpp metadata/backend transfer scratch are outside
this cap; it does not bound process RSS. See the
[full accounting contract](developer.md#shared-host-session-cache).

Save failures leave ordinary inference available. A failed target/draft/anchor
restore clears only its idle destination and reuse bookkeeping, then tries another
candidate or cold prefill. Active neighbors keep their state. Entries belong to
one engine/context generation: unload, eviction, Ready, reload, backend reset and
shutdown invalidate them; Ready promotion and process restart start empty.
There is no disk/restart/cross-reload persistence, cross-process transfer,
automatic allowance selection or mid-response sampler/RNG recovery.
Portable capture covers text only; image/audio positions are outside its contract.

Inspect [`GET /api/stats`](#get-apistats)'s `session_cache` for actual retained/peak
bytes, host hits/misses, evictions and failures. The
[benchmark](session-cache-benchmark.md) measured a 16K continuation on one attention
model; snapshots with draft/recurrent anchors can be much larger. Size the allowance
from observations for your workload; no universal bytes/token or latency is promised.
The [portable-prefix review](portable-prefix-review.md) links contracts, regression
and falsification evidence, and measured 22K-system/8K-marked-guidelines workloads
with first-save, warm restore and shared-cap pressure results and reproduction.

Cancellation (including a client disconnect) keeps the slot's confirmed prefix while its backend state
remains valid: previously reused cells, successfully decoded prompt cells and committed generated tokens.
Undecoded prompt suffixes, a sampled token still waiting to be decoded and unverified speculative guesses
are excluded. A matching retry can reuse this prefix while the loaded model and compatible slot survive;
at least one prompt cell is decoded for fresh
logits. This is opportunistic KV reuse: the retry starts a new sampler and reply, rather than resuming an
incomplete message.

Context-full and other errors known to leave the relevant state intact can keep the confirmed prefix.
An uncertain or partially mutating decode failure, or an opaque draft/image failure, invalidates the
affected record and checkpoints. Reuse requires the same producing LoRA adapters and scales, complete
matching images, and compatible target/draft state. M-RoPE keeps only text before the first image.
Models with limited rollback, or a shortened MTP boundary, may resume from an earlier applicable checkpoint;
otherwise they process the full prompt again. Reuse is therefore not guaranteed after cancellation or error.

Resident records are overwritten by slot reuse and embeddings; with the host cache
enabled, eligible completed text sessions can be saved before either operation.
Unload/reload, backend reset or an ArbiterAI restart discards both forms of reuse.
Restarting a master-mind client/worker can benefit only if ArbiterAI and the loaded
context stayed alive with a compatible resident record or host entry. `timings.cache_n`, the existing reuse logs
and inference telemetry show how much the next request actually reused.

`stop` and `max_tokens` are the usual OpenAI fields. `seed` and `logit_bias` are not forwarded to cloud
providers.

**`lora`** (local models; llama-server's field): `[{"id": 0, "scale": 1.0}, …]`, the scales of the model's LoRA
adapters (its config's `lora_adapters`, by index; `GET /api/models/:name/lora` lists the ids) for this request
only. Adapters the list leaves out get 0, so `[]` turns them all off; without the field the request takes the
model's current scales. An `id` that is not one of the model's adapters, or an entry that is not
`{id: integer, scale: number}`, is refused with 400. Cloud providers ignore it.
Scales must be finite and within the inclusive float range
[-3.4028234663852886e38, 3.4028234663852886e38]; negative and fractional scales are allowed.
An invalid scale returns 400 with the adapter id, supplied value and range requirement.

```bash
curl -X POST http://localhost:8080/v1/chat/completions -H 'Content-Type: application/json' \
  -d '{"model": "stories15m-moe", "temperature": 0, "lora": [{"id": 0, "scale": 1.0}],
       "messages": [{"role": "user", "content": "Once upon a time"}]}'
```

Requests with different adapter sets never share a decode batch. Under mixed-priority text contention,
the priority/fairness anchor chooses its adapter set; otherwise the slot whose last decode is oldest
chooses the set, so sets take turns. `cache_prompt`
reuses a slot's cells only for a request with the set that made them. Reused cells can still move the greedy
text of a request with an adapter a few tokens in (its last prompt token is decoded alone), as with any KV reuse.

**Speculative fields.** A local model loaded with `runtime_options.speculative` takes llama-server's per-request
fields; others ignore them. Each must be an integer ≥ 0 (else 400).

| Field | Effect |
|-------|--------|
| `speculative.n_max` | The most tokens a draft holds for this request; at most the load-time `n_max`. 0 turns speculation off for the request. |
| `speculative.n_min` | A shorter draft is not checked. |

`speculative.p_min` is refused with 400 (`param: speculative.p_min`): llama.cpp's drafters read it only when the
model loads, so it is set in `runtime_options.speculative.p_min`.

**Local models: chat template, reasoning and tool calls.** A local (llama) model's prompt is rendered by its
own jinja chat template (the GGUF's `tokenizer.chat_template`, or the config's `runtime_options.chat_template`;
ChatML when it has none), through llama.cpp's `common_chat`, as llama-server does with `--jinja`. The same
template's parser reads the reply while it streams:

- **`reasoning_content`.** A reasoning block (Qwen3's `<think>…</think>`, gpt-oss's analysis channel, …) goes to
  `message.reasoning_content`, and while streaming to `delta.reasoning_content` chunks, before the `content`
  ones. `content` is only the answer.
- **`tools`** are rendered into the prompt in the template's own format, and a call comes back in
  `message.tool_calls` with its `arguments` as JSON text and an id (`call_…`, minted when the format has none),
  with `finish_reason: "tool_calls"`. `reasoning_content` is kept next to `tool_calls`. While streaming, a call's
  first chunk carries `delta.tool_calls[0]` with `index`, `id`, `type` and `function.name`, and the following
  chunks `function.arguments` fragments, which join to the call's JSON.
- **`tool_choice`:** `"auto"` (default) lets the model choose. `"none"` leaves the tools out of the prompt, so the
  model answers in text. `"required"` makes the reply unable to end without a call; as in llama-server, the model
  may write some content first. A tool's name, or `{"type": "function", "function": {"name": ...}}`, gives only
  that tool to choose. A name that matches no tool, or is not a string, is refused with 400. The calls are constrained by a grammar
  built from the tools' parameter schemas.
- **`max_tokens`** counts every generated token, reasoning included, as in llama-server (and OpenAI's
  `max_completion_tokens`). A reasoning model given a small `max_tokens` can stop before its answer
  (`finish_reason: "length"`, empty `content`); `runtime_options.reasoning_budget` caps the reasoning instead.
- **`api_format`** in the model config is an override for a model whose template is missing or wrong:
  `"harmony"` keeps ArbiterAI's own harmony prompt and parser for gpt-oss (and gives such a model eight times
  a positive `max_tokens`, at least 16384, so reasoning does not eat the answer's budget; explicit zero
  remains zero for warming); `"think_tags"` keeps the
  template's prompt but splits the reply on `<think>` tags, without tools or structured output. Without
  `api_format`, gpt-oss-20b gives the same `reasoning_content` and `tool_calls` through its own template.

**Images (vision models).** A user message's `content` may be an array of parts that mixes text and images,
streaming or not:

```json
{"role": "user", "content": [
  {"type": "text", "text": "What is in this image?"},
  {"type": "image_url", "image_url": {"url": "data:image/png;base64,iVBORw0KGgo..."}}
]}
```

The Responses-API spelling `{"type": "input_image", "image_url": "data:image/jpeg;base64,..."}` is accepted
too. An image must be a base64 `data:` URI of an image MIME type containing **PNG or JPEG bytes**.
The actual format is recognized by magic bytes: a different `image/*` declaration does not override it.
GIF/BMP compatibility is intentionally removed; audio, video and other image formats are refused.
The 20 MiB per-image cap counts encoded file bytes after base64 decoding, not decoded RGB pixels.
Each declared side must be positive and at most 8192 pixels. The complete request, including every
message/history image, may contain at most 32 images and 67,108,864 declared pixels (8192×8192 total).
Headers are validated before any full bitmap decode. It goes to a local (llama) model whose config lists `"image"` in
`input_modalities` and whose variant has an `mmproj`: the projector (libmtmd) encodes it in place of the part,
and the prompt is rendered by the model's chat template as for text (reasoning, tools and structured output
apply). Invalid images in both streaming and ordinary requests are refused with HTTP 400 before variant
loading or scheduler submission; no SSE stream starts. The error has `type: invalid_request_error` and
`param: messages`. These header checks require a llama-enabled build; llama-disabled servers retain
modality-only checking after data-URI parsing. Image indices below start at 1 across all messages. Refusals:

| Request | `code` | message |
|---------|--------|---------|
| an `http(s)` (or any non-`data:`) image URL; it is never fetched by the server | `invalid_content` | `only data: image URLs are supported (remote image URLs are not fetched)` |
| an otherwise valid image to a model without `"image"` in `input_modalities` (cloud models included) | `unsupported_content` | `Model 'm' does not accept image input (its input_modalities has no "image")` |
| an image over 20 MiB of encoded file bytes after base64 decoding | `invalid_content` | `image exceeds the maximum accepted size of 20 MB` |
| an image side over 8192 pixels | `invalid_content` | `Image #1 dimensions 8193×1 exceed the 8192 pixel limit per side` |
| total declared pixels over 67,108,864 | `invalid_content` | `Image #2 exceeds the request total of 67108864 declared image pixels` |
| more than 32 images across all messages | `invalid_content` | `Image #33 exceeds the request limit of 32 images` |
| bytes other than PNG/JPEG, regardless of the declared image MIME type | `invalid_content` | `Image #1 has unsupported format: only PNG or JPEG image bytes are allowed` |
| invalid/truncated headers or nonpositive dimensions | `invalid_content` | `Image #1 has invalid PNG/JPEG image metadata (missing or invalid dimensions)` |
| a `data:` URI that is not base64, not an image type, malformed or empty | `invalid_content` | says which |

Passing header validation does not guarantee a complete bitmap: an image that the projector cannot decode
is refused with 400 when the request reaches the model.
`cache_prompt` keeps an image's KV cells only for the same image (the record holds its SHA-256): a request with
the same text and another image reuses at most the text before the image. `usage.prompt_tokens` counts the image's tokens.

**Structured output.** On local (llama) models these fields become a grammar the sampler follows, as in
llama-server; cloud providers ignore them.

| Field | Effect |
|-------|--------|
| `response_format: {"type": "json_object"}` | The answer is a JSON object (`{"type": "json_object", "schema": {...}}` also takes a schema). |
| `response_format: {"type": "json_schema", "json_schema": {"name": ..., "schema": {...}}}` | The answer is JSON that follows the schema (llama.cpp's json-schema-to-grammar: types, `enum`, `required`, `minimum`/`maximum`, `pattern`, …). |
| `response_format: {"type": "text"}` | No constraint (the default). |
| `json_schema` | llama-server's field: a JSON schema, as `response_format` `json_schema`; `{}` is any object. |
| `grammar` | A GBNF grammar the answer follows as written, e.g. `root ::= "yes" \| "no"`. It applies from the first token, so a thinking model does not think. |

The template's grammar lets a thinking model reason first (in `reasoning_content`); the answer in `content` is
what follows the schema. Refused with 400: a `response_format` type other than these three (or not a string),
a schema with a `grammar`, either with `tools` (unless `tool_choice` is `"none"`), and a `grammar` that does not
parse.

#### `POST /v1/cache/lookup`

Observe reuse for a proposed local text/tool conversation without executing it. Send the same conversation
and prompt/compatibility fields you intend to send to `/v1/chat/completions`. The endpoint returns one
JSON observation, including when `stream:true` is supplied; it never starts SSE or schedules generation.

```bash
curl http://localhost:8080/v1/cache/lookup \
  -H 'Content-Type: application/json' \
  -d '{
    "model": "my-local-model:Q4_K_M",
    "messages": [{"role": "user", "content": "What is the weather in Paris?"}],
    "tools": [{
      "type": "function",
      "function": {
        "name": "weather",
        "description": "Get current weather",
        "parameters": {
          "type": "object",
          "properties": {"city": {"type": "string"}},
          "required": ["city"]
        }
      }
    }],
    "tool_choice": {"type": "function", "function": {"name": "weather"}},
    "cache_prompt": true
  }'
```

`model` and a nonempty `messages` array are required. `model:variant` restricts inspection to that valid
resident quantization; the bare name accepts the currently resident variant. Lookup never loads or
switches variants. Assistant `tool_calls`, tool-result `tool_call_id`, and message `name` use completion's
format. String and object `tool_choice` are accepted. Supply identical fields for a meaningful comparison:

| Fields | Lookup behavior |
|---|---|
| `tools`, `tool_choice`, `messages` | Render with generation's chat template/format, including Harmony and tool messages |
| `lora` | Same `[{ "id": 0, "scale": 0.5 }]` form and loaded adapter IDs as completion; absent uses current scales, explicit list sets omitted adapters to zero |
| `cache_prompt` | Defaults to true; false reports known zero reuse for an otherwise supported loaded request, even when every slot is busy |
| `prompt_cache_key` / `x-session-affinity` header | Same typed key validation, body-over-header precedence, named resident/host preference and soft-protected destinations as completion; lookup never publishes or refreshes affinity |
| `stop` | String or array, as for completion |
| `grammar`, `response_format`, `json_schema` | Shared parsing and loaded prompt/output-constraint validation |
| `chat_template_kwargs.enable_thinking` | Same typed boolean override and effective reasoning budget as completion for supported local templates |
| `speculative.n_max`, `speculative.n_min` | Same per-request fields/validation as completion; `speculative.p_min` remains load-time only and is rejected per request |
| `max_tokens` / `max_completion_tokens`, sampling fields, `priority`, `stream` | Shared request parsing/validation; no output, queue rank or reservation is created |

Active reasoning settings, control-token stripping, template and adapter defaults are resolved as for
generation. Images and other non-text content remain visible to capability checking and return
`unsupported`; they are never silently treated as a text-only cache hit. Cloud and non-chat providers,
and local lookup in a build without llama support, are also unsupported. No remote credentials or call
are required. Malformed requests use HTTP 400; unknown model or variant uses 404, with the normal
[OpenAI error envelope](#5-error-format). Common origin checks and request-body limits still apply.

All observation states use **HTTP 200**:

| `status` | Counts and meaning |
|---|---|
| `estimated` | Known prompt/reusable/remaining counts, including misses. Remaining equals prompt minus reusable. An identical prompt still processes its final prompt token. |
| `not_loaded` | Known local model is unloaded/Ready, or a valid requested variant differs from the resident one. Known zero resident reuse; prompt and remaining may be null. |
| `unsupported` | Provider, mode, modality or build is outside supported scope; all counts are null. |
| `indeterminate` | No reliable current candidate, for example all slots busy, a transition, changing snapshots or unavailable host workspace. Reusable/remaining are null; prompt may be known. |

The result has these fields:

| Field | Meaning |
|---|---|
| `model`, `requested_variant`, `resident_variant` | Bare catalog name, requested variant (empty means current), optional observed resident variant |
| `status`, `reason` | State and diagnostic reason |
| `incarnation`, `snapshot_version`, `captured_at_ms` | Optional engine identity, version within it, and immutable observation capture time (Unix milliseconds) |
| `host_revision` | Optional revision of existing shared host-cache metadata consulted |
| `prompt_tokens`, `estimated_reusable_tokens`, `remaining_prompt_tokens` | Counts of rendered/tokenized prompt tokens, reusable prefix and remaining prefill; null is unknown, zero is known |
| `source` | `none`, `resident` or `host`; `host` refers only to entries in the existing, explicitly configured shared host session cache |
| `slot_id` | Optional logical destination slot, including for host restoration; does not identify GPU placement or a host entry |

For example, an available resident prefix:

```json
{
  "model": "my-local-model",
  "requested_variant": "Q4_K_M",
  "resident_variant": "Q4_K_M",
  "status": "estimated",
  "reason": "prefix_reusable",
  "incarnation": "opaque-engine-identity-1",
  "snapshot_version": 42,
  "host_revision": 0,
  "captured_at_ms": 1797724800000,
  "prompt_tokens": 100,
  "estimated_reusable_tokens": 60,
  "remaining_prompt_tokens": 40,
  "source": "resident",
  "slot_id": 1
}
```

A loaded miss instead reports `estimated`, `reason:"cache_miss"`, reuse 0 and remaining equal to prompt.
Explicit `cache_prompt:false` uses `reason:"cache_disabled"` and no selected slot. These examples show the
other states; identities, times and counts are illustrative:

```json
{
  "model": "my-local-model",
  "requested_variant": "Q8_0",
  "resident_variant": "Q4_K_M",
  "status": "not_loaded",
  "reason": "variant_not_loaded",
  "incarnation": null,
  "snapshot_version": null,
  "host_revision": null,
  "captured_at_ms": null,
  "prompt_tokens": null,
  "estimated_reusable_tokens": 0,
  "remaining_prompt_tokens": null,
  "source": "none",
  "slot_id": null
}
```

```json
{
  "model": "my-cloud-model",
  "requested_variant": "",
  "resident_variant": null,
  "status": "unsupported",
  "reason": "unsupported_provider",
  "incarnation": null,
  "snapshot_version": null,
  "host_revision": null,
  "captured_at_ms": null,
  "prompt_tokens": null,
  "estimated_reusable_tokens": null,
  "remaining_prompt_tokens": null,
  "source": "none",
  "slot_id": null
}
```

```json
{
  "model": "my-local-model",
  "requested_variant": "",
  "resident_variant": "Q4_K_M",
  "status": "indeterminate",
  "reason": "all_slots_busy",
  "incarnation": "opaque-engine-identity-1",
  "snapshot_version": 43,
  "host_revision": null,
  "captured_at_ms": 1797724800100,
  "prompt_tokens": 100,
  "estimated_reusable_tokens": null,
  "remaining_prompt_tokens": null,
  "source": "none",
  "slot_id": null
}
```

Reasons also identify unsupported modality/mode/build and runtime/config/engine transitions. Treat the
status as the primary contract. Compare versions only within an `incarnation`: unload/reload and server
restart change that identity. Capture time describes publication, not polling time, expiry or warmth.
An unchanged observation retains its version and timestamp.

Lookup only prepares the prompt and reads coherent immutable metadata. It does not download/load/promote,
prefill/generate, warm, restore, evict, reserve a slot, change recency or storage/cost/cache accounting, or
consult the completed-response cache. It does not wait for generations to finish. No raw cached prompt,
tokens, checkpoints or public cache keys are disclosed. The logical slot is selected by the same policy
as generation, including LoRA, draft synchronization, rollback/checkpoint bounds and, when enabled, existing
host candidates. See the [architecture and lifetime rules](developer.md#read-only-cache-observations-and-lifetime).

Results are **point-in-time advisory estimates, without reservation or guarantee**. Under stable
model/cache/config state, an available candidate and successful restore/erase, the same completion's
`timings.cache_n` equals `estimated_reusable_tokens` and `timings.prompt_n` equals `remaining_prompt_tokens`.
Queued work, other requests, embeddings, live settings, unload/reload and restoration/erase failure can
change eventual reuse; generation can fall back to cold prefill. Callers may compare continuation and
fresh-start requests using these observations, but their scheduling policy remains outside ArbiterAI.

#### `GET /v1/models`

List the loaded models.

**Response:**

```json
{
  "object": "list",
  "data": [
    {
      "id": "Qwen3-VL-32B-Thinking",
      "object": "model",
      "created": 1711000000,
      "owned_by": "arbiterai",
      "context_length": 65536,
      "max_completion_tokens": 32768,
      "input_modalities": ["text", "image"]
    }
  ]
}
```

`input_modalities` is the model config's, `["text"]` when it sets none; `GET /v1/models/:id` has it too.

#### `GET /v1/models/:id`

Get information about a specific model.

**Response (200):**

```json
{
  "id": "gpt-4",
  "object": "model",
  "created": 1711000000,
  "owned_by": "openai",
  "input_modalities": ["text"],
  "capabilities": {"vision": false}
}
```

**Response (404):**

```json
{
  "error": {
    "message": "Model 'unknown' not found",
    "type": "not_found_error",
    "param": null,
    "code": null
  }
}
```

#### `POST /v1/embeddings`

Generate embeddings for input text.

**Request body:**

```json
{
  "model": "text-embedding-ada-002",
  "input": "Hello, world!"
}
```

**Response:**

```json
{
  "object": "list",
  "data": [
    {
      "object": "embedding",
      "index": 0,
      "embedding": [0.0023, -0.0091, ...]
    }
  ],
  "model": "text-embedding-ada-002",
  "usage": {
    "prompt_tokens": 4,
    "total_tokens": 4
  }
}
```

---

#### `POST /v1/audio/transcriptions`

Transcribe speech with a model of mode `transcription`. Multipart form fields:

| Field | Required | Description |
|-------|----------|-------------|
| `model` | yes | A model of mode `transcription` |
| `file` | yes | The recording; local engines take a 16-bit PCM WAV of any sample rate |
| `response_format` | no | `json` (default), `text`, `verbose_json` (segments and word times), `srt` or `vtt` |
| `language` | no | Language hint; `parakeet` ignores it |

```bash
curl http://localhost:8080/v1/audio/transcriptions -F model=parakeet-tdt-0.6b-v2 -F file=@recording.wav
```

`parakeet` runs on the first GPU, or on the CPU when the server's environment has `PARAKEET_DEVICE=cpu`. It
transcribes audio longer than a minute in parts, which it cuts at quiet moments.

---

#### `POST /v1/audio/speech`

Synthesize speech with a model of mode `speech`. The reply is the audio itself.

```json
{
  "model": "qwen3-tts-1.7b",
  "input": "The build is finished.",
  "voice": "casey",
  "response_format": "wav"
}
```

Local engines return WAV; `qwen-tts` also returns `pcm` (24 kHz mono, 16-bit little-endian). `speed` is ignored
by `qwen-tts`. An unknown voice is a 400. When `voice` is absent or `alloy` (the OpenAI default), `qwen-tts`
uses the saved voice called `default` if there is one; otherwise a base model picks a voice itself and a
custom-voice model uses its first speaker.

#### `POST /v1/audio/voices`

Clone a voice from a recording, for a `qwen-tts` **base** model. Multipart form fields:

| Field | Required | Description |
|-------|----------|-------------|
| `model` | yes | The speech model |
| `name` | yes | 1-64 letters, digits, `-` or `_`. An existing voice of that name is replaced |
| `file` | yes | 16-bit PCM WAV of one speaker, 1 to 60 seconds, any sample rate |
| `transcript` | no | The exact words of the clip |

```bash
curl http://localhost:8080/v1/audio/voices -F model=qwen3-tts-1.7b -F name=casey \
  -F file=@casey.wav -F "transcript=The words spoken in the recording."
```

Give the transcript: with it the model continues the recording and copies the way of speaking; without it only the
timbre is copied. It must match the recording, or speech can run on past the end of the text. Output length is
bounded by the length of the text, and the server logs a warning when the bound is reached.

Voices are saved as `voices/<name>.wav` and `voices/<name>.txt` beside the model file, so they survive restarts and
are shared by the models in that directory. Files copied there by hand work too.
Only clone a voice with its owner's permission.

#### `GET /v1/audio/voices?model=<model>`

```json
{"object": "list", "data": [{"name": "casey", "cloned": true, "transcript": "The words spoken in the recording."}]}
```

The speakers of a custom-voice model are listed once the model is loaded.

#### `DELETE /v1/audio/voices/:name?model=<model>`

Delete a cloned voice; 404 when there is none of that name. Providers that cannot clone voices answer the three
voice endpoints with 501.

---

### 3.2 Model Management

Manage the runtime lifecycle of models — loading into VRAM, unloading, pinning for quick reload, and downloading.

#### `GET /api/models`

List all available models with hardware fit information for local models.

**Response:**

```json
{
  "models": [
    {
      "model": "qwen2.5-7b-instruct",
      "variant": "Q4_K_M",
      "can_run": true,
      "max_context_size": 32768,
      "limiting_factor": "vram",
      "estimated_vram_mb": 5120,
      "gpu_indices": [0]
    },
    {
      "model": "gpt-4",
      "variant": "",
      "can_run": true,
      "max_context_size": 0,
      "limiting_factor": "",
      "estimated_vram_mb": 0,
      "gpu_indices": []
    }
  ]
}
```

#### `GET /api/models/loaded`

List currently loaded or tracked models.

**Response:**

```json
{
  "models": [
    {
      "model": "qwen2.5-7b-instruct",
      "variant": "Q4_K_M",
      "state": "Loaded",
      "vram_usage_mb": 5120,
      "ram_usage_mb": 0,
      "estimated_vram_mb": 5120,
      "context_size": 4096,
      "gpu_indices": [0],
      "pinned": false,
      "locked": false,
      "scheduling": {
        "capacity": 2,
        "busy_slots": 1,
        "waiting_requests": 0,
        "estimated_wait_ms": 0
      },
      "slots": [
        {"id": 0, "state": "generating", "job_id": 113, "tokens_used": 1650},
        {"id": 1, "state": "idle", "job_id": null, "tokens_used": 310}
      ],
      "lora_adapters": [
        {"id": 0, "name": "shakespeare", "scale": 1.0}
      ]
    }
  ]
}
```

Model states: `Unloaded`, `Downloading`, `Ready`, `Loaded`, `Unloading`.

`slots` (a loaded local model; `n_parallel` of them) contains copied engine observations.
The legacy state/job/token fields retain their last-decode semantics:

| Field | Description |
|-------|-------------|
| `id` | The slot (its llama.cpp sequence). |
| `state` | `idle`, `prefill` (its prompt is being decoded) or `generating`. |
| `job_id` | The `/api/scheduler/jobs` job on the slot; `null` when idle or for a library request (`ArbiterAI::completion`). |
| `tokens_used` | The slot's current position while busy; once idle, its retained record-cell count for `cache_prompt`, including a confirmed prefix after cancellation or a safe error. Model positions can differ from record-cell counts for images/M-RoPE. |
| `checkpoints` | Bounded resident checkpoint summary below, or `null` when unavailable. |
| `reuse` | Confirmed current-engine/slot event measures below, or `null` when unavailable. |

`checkpoints` contains `applicable` and `enabled` booleans, `max_per_slot` (the configured
checkpoint count limit for **each slot**), `count`, and `payload_bytes`. Count and payload
bytes are exact nonnegative JSON integers, updated on published engine lifecycle changes.
Payload bytes sum serialized target context,
draft context and drafter vectors; they are not exact allocator usage, total process RAM,
live device KV/recurrent allocations, or a second charge for host snapshots' embedded anchors.
`applicable=false` means this engine does not need limited-rollback checkpoints.
`applicable=true, enabled=false` means checkpointing is disabled by its count limit.
An enabled empty summary has `count=0, payload_bytes=0`.

`reuse` contains `resident`, `host_session` and `checkpoint`, each with exact integer
`events` and nullable `last_success_age_ms` (elapsed whole milliseconds, calculated at
response serialization, including while idle). Zero events with null age means **Never used**.
A positive count with null age means age is unavailable; do not invent a timestamp.
`resident` counts admitted starts with a validated resident prompt prefix. `checkpoint`
is the subset that successfully restores a resident checkpoint, including final target/draft
validation. Do not add these overlapping measures. `host_session` counts confirmed host
restores at the shared hit boundary, including a restore followed by cancellation; transferred
host rollback anchors do not also count as resident checkpoint restores. Failed attempts,
candidate inspection and polling do not count.

These event counts belong to the current engine incarnation, not individual saved objects.
Invalidation clears retained checkpoint metadata but preserves its event history; recreation
starts fresh. Ready/unloaded entries have no live slot summaries. The shared `session_cache`
history in `/api/stats` survives unload, Ready and shutdown until runtime reset or process exit.
Its ten fields and byte accounting are unchanged. A zero shared host cap disables only host
snapshots, independently of resident prompt reuse and checkpointing.

Older APIs can omit these fields; missing/null metadata is **Unavailable**, never an implied
zero. Unsupported models without slot telemetry have no live summary. Consumers must rebuild
current-engine totals from each successful response and identify partial totals when any
displayed live slot lacks checkpoint metadata. Count limits remain per slot, not a combined
capacity. Telemetry reads copy published scalars; they do not inspect live llama memory,
serialize payloads or change cache policy.

Host snapshots and resident checkpoints have **No TTL**. Host snapshots are capacity/LRU
managed and invalidated with their engine generation. Resident checkpoints are pruned/replaced
as prompt state or count limits change and cleared on invalidation. Configured affinity
protection is a soft replacement preference, not guaranteed retention or expiry. See
[session-cache-server.md](session-cache-server.md) for shared host accounting and event semantics.

`lora_adapters` (a loaded local model with adapters): each adapter's `id` (its index in the config's
`lora_adapters`, the `id` of a request's `lora`), `name` and current `scale` (see `GET /api/models/:name/lora`).

`GET /api/stats` uses the same serialization for its `models` entries, including `scheduling`.
The endpoints observe the runtime when called; observations fetched at different times need not match.

**Local chat scheduling pressure**

`scheduling` is present for local llama chat models with a live execution engine. Unsupported
providers/modalities, provider-managed entries and entries without a live engine omit the entire
object. An unsupported request cost profile can still have counts; only its delayed-start estimate
is unknown.

| Field | Type / unit | Meaning |
|-------|-------------|---------|
| `capacity` | Nonnegative integer, slots | Actual slot count of this live engine. |
| `busy_slots` | Nonnegative integer, slots | Slots occupied by requests in preparation/prefill or generation. Tokenization does not occupy a slot. |
| `waiting_requests` | Nonnegative integer, requests | Accepted work for this model that has not acquired a slot: scheduler Queued, Tokenizing and WaitingAccelerator work, plus submitted engine work, including direct library requests. |
| `estimated_wait_ms` | Nonnegative integer, milliseconds, or `null` | Advisory additional delay until a hypothetical request joining the **back of the current model execution queue** can acquire a slot and start prefill. |

The estimate excludes the hypothetical request's own tokenization, model loading, prefill and
generation. It is neither time to first token nor completion time. Earlier scheduler stages
contribute to `waiting_requests`, but their tokenization delay and future engine arrival order
are not predicted. Thus waiting demand can be positive while the execution-start estimate is zero.
The scheduler's accelerator `queue_position` is not a position in this per-model execution queue.

Each `scheduling` object is one coherent lifecycle observation: a request transfers from scheduler
ownership to engine waiting without a gap or double count, then atomically leaves waiting and
occupies a slot at acquisition. Work waiting for compute, including a selected request that has not
yet acquired a slot, remains waiting. Running requests are not waiting; cancelled/terminal requests
leave waiting demand, and occupied slots remain busy until released. Direct library work is observed only after submission
through `SlotEngine::submit`/`run`, including requests with no scheduler job ID.
Both streaming and non-streaming requests share this accounting with other clients and library users.

Counts describe the current engine generation. Unload removes the summary; replacement/reload
starts cold history and excludes the old engine's submitted/running work. Still-accepted earlier
scheduler work remains model-owned and counts against a replacement until handed off or ended.
The legacy `slots` list retains its last-decode semantics, including `job_id` and retained
`tokens_used`; it is sampled separately and need not agree with `scheduling` at a transition.
Use `scheduling`, rather than counting legacy slot states, to observe admission pressure.

**Estimator parameters and limits**

Successful scheduler and library requests supply slot acquisition-to-release durations, including
preparation, prefill and generation. Queue-to-slot latency, failures, cancellations, rejections
and withdrawals do not supply normal service samples. History holds at most **32** successful
samples; a delayed-start prediction requires at least **3** comparable samples completed within
**60 monotonic seconds**. Their arithmetic mean is `S` milliseconds.

Comparison requires the same engine generation/configuration, effective request priority,
exact prompt token count, output-token ceiling and resolved sampling settings (random seed excluded). Historical peak
occupied slots must equal `min(capacity, busy_slots + execution_waiting + 1)`, so solo measurements
do not predict saturated continuous batching. An incompatible request profile invalidates history
and in-flight samples. Equal-priority execution requests have FIFO admission; mixed priorities
invalidate history because their priority/fairness batching costs are not modelled.
An enabled shared host session cache also has no supported delayed-start profile, even
with `cache_prompt: false`, because exporting displaced records adds variable preparation
work. Changing its RAM cap invalidates history and in-flight samples, including an
enable/disable cycle between polls; setting the same cap preserves them. Profiles of
already submitted waiting requests are also invalidated, including requests selected
for admission but still waiting for compute. These requests keep their demand counts
and execute normally, but cannot train delayed-start history; rebuilding history requires
fresh submissions under supported settings.
Cache-prompt reuse, LoRA, multimodal input, speculative decoding, prefill
yielding, grammars, reasoning-budget sampling and sampling profiles over 8192 bytes currently have
no supported delayed-start cost profile. Prompt content and actual output lengths can still vary.

The estimator assigns each free slot availability zero and each busy slot the residual
`max(1 ms, S / 4, S - active_age)`. In execution admission order, each queued request takes the
earliest available slot and moves its availability forward by `S`. The hypothetical request's
estimate is the earliest remaining availability, rounded up to an integer millisecond.
This accounts for parallel slots and queued waves; even an active request older than `S` retains
a positive residual. When simulation is needed, at most **256** execution-waiting requests are
simulated; larger queues or nonfinite/out-of-range predictions return `null`.

An unblocked engine with enough immediately usable free slots for all execution-waiting work
and the hypothetical request returns **zero without history**. Otherwise insufficient, stale or
incompatible history returns **`null`**, never zero. A closed ComputeGate (including quiet mode)
overrides even idle zero. Queued/in-flight exclusive tasks, observed compute-lock contention and
other active local engines also make estimates unknown. Pauses, exclusive work and observed
shared compute invalidate prior/interrupted service samples; reload or incompatible execution
settings require fresh history. Concurrent engines are conservatively treated as sharing compute,
including CPU engines or engines on different devices. External device users remain unobserved.
See [the estimator implementation notes](modelScheduling.md) for lifecycle and lock ordering.

Examples below show model-entry fragments. The busy example assumes comparable `S = 100 ms`
samples at peak occupancy four and four active requests aged 25 ms; the predicted wait is
75 ms even with two requests ahead, because four slots are predicted to become available in parallel.

| Situation | Model-entry fragment |
|-----------|----------------------|
| Idle, immediately usable; history may be empty | `{"scheduling":{"capacity":4,"busy_slots":0,"waiting_requests":0,"estimated_wait_ms":0}}` |
| Four busy, two execution-waiting, comparable history | `{"scheduling":{"capacity":4,"busy_slots":4,"waiting_requests":2,"estimated_wait_ms":75}}` |
| Same pressure, cold/insufficient history | `{"scheduling":{"capacity":4,"busy_slots":4,"waiting_requests":2,"estimated_wait_ms":null}}` |
| Two earlier-stage scheduler requests, no execution backlog | `{"scheduling":{"capacity":4,"busy_slots":0,"waiting_requests":2,"estimated_wait_ms":0}}` |
| Paused, even with idle slots | `{"scheduling":{"capacity":4,"busy_slots":0,"waiting_requests":2,"estimated_wait_ms":null}}` |
| Unsupported provider; `scheduling` omitted | `{"model":"gpt-4","provider":"openai"}` |

Polling reserves no capacity and is not a latency promise. Capacity is an execution slot count,
not a suggested client concurrency limit or a throughput guarantee. Multiple models sharing a
GPU do not have independent throughput capacities. Counts remain available when the estimator
cannot describe the workload.

Measured llama.cpp allocations appear in `device_allocations`, keyed by the actual backend
name (for example `Vulkan0`, `CUDA0` or `CPU`). Each entry contains:

| Field | Description |
|-------|-------------|
| `device_name` | The backend name, preserving CPU as a separate backend. |
| `model_buffer_mb` | Sum of the backend's model buffers. |
| `kv_cache_buffer_mb` | Sum of its KV buffers, including full-attention and sliding-window caches. |
| `rs_buffer_mb` | Sum of its recurrent-state buffers; zero for a model without recurrent state. |
| `compute_buffer_mb` | Its latest scheduler compute reservation (replaces earlier reservations). |
| `total_mb` | Model + KV + recurrent state + compute, excluding mapped and pinned host memory. |

Sizes are integer MiB, rounded per buffer record before summing. Cache summary lines are
excluded. Backend names containing `Host` (such as `Vulkan_Host` or `CUDA_Host`) represent
pinned host buffers and are excluded for every buffer kind. `CPU_Mapped` model buffers
are summed separately in `cpu_mapped_buffer_mb`, outside `device_allocations` and device
totals. `graph_splits` reports the latest graph split count. Allocations describe the
current load only and are omitted when none were captured.

The dashboard VRAM tooltip shows these measured components, including recurrent state
only when positive. The main VRAM cell continues to show `estimated_vram_mb`; measured
allocation reporting does not change estimates or placement.

#### `POST /api/models/:name/load`

Load a model into VRAM for inference. `qwen-tts` and `parakeet` models load too, and ignore every parameter below.

**Query parameters:**

| Parameter | Description |
|-----------|-------------|
| `variant` | Quantization variant (e.g., `Q4_K_M`). Omit to reuse saved selection intent, or auto-select on the first load. |
| `context` | Context size. Omit to reuse saved intent; on the first load use `default_context`, or else the largest that fits. |

**Request body (optional, JSON; takes precedence over the query string):** `variant`, `context` (or `context_size`), `devices` (array of GPU indices), `locked` (boolean) and `runtime_options` (object). `GET /api/runtime-options` lists the options: each entry has `name`, `label` (a short display name), `type`, `default`, `description`, `apply` (`load` or `live`) and, where they apply, `valid_values`, `minimum` and `maximum`. An option that is not listed, or a value of the wrong type or outside its values or range, is refused with 400 (`code: invalid_runtime_option`). A `runtime_options` value given here overrides the same key in the model config's `runtime_options`, and a key that is absent falls back to the config.

If the model is already loaded with the same settings this is a no-op. If the request asks for a
different variant, context size, load-time runtime options or devices, the model is unloaded and reloaded
with them; if that reload fails, the previous settings are restored and the error is returned. The live
options (`reasoning_budget`, `sampling`) apply from the next request without a reload.

The runtime remembers each successful load request separately from model allocations. Unload, LRU
evictions and backend recovery retain it, so inference automatically replays the requested variant,
context, devices and runtime override. Omitted variant/context/devices inherit saved intent; a
`model:variant` chat preload selects that variant while retaining the other settings. Auto/default
intent stays automatic: fresh loads fit current hardware and merge the CURRENT model config with the
saved override. Config edits to fields without an override therefore apply on the next fresh load.
The requested context is retained even when the allocated context is clamped to fit.

This REST endpoint supplies an explicit options object: keys supplied in `runtime_options` override
config, and omitted keys use config defaults; `{}` (also an omitted options object here) clears the
saved override. Library `loadModel(..., nullptr)` and inference ensure-loaded calls instead reuse the
saved override; a non-null pointer replaces it, including an empty object to select defaults.
Live-only changes update saved Live fields too, including Default, while retaining load-time intent.

A `202` (`ModelDownloading`) records the accepted load request before download completion, including
when it joins or queues behind another download. Failure retains that request for deterministic retry,
without choosing a different missing variant. A standalone download does not replace successful load
settings. Other failed or refused loads preserve the last accepted request. This memory lasts only
within the process; reset, successful config deletion or actual deletion of a recorded variant file
clears it. Deleting an unrelated variant or refusing a deletion preserves it; partial deletion clears
it if a recorded file actually disappeared.

A locked model refuses a reload with other settings (409, `model_locked`) unless the call gives `locked`:
then it is reloaded, and left locked (`true`) or unlocked (`false`) once loaded. If that load fails, the lock
stays as it was. `GET /api/models/loaded` shows it as `locked`.

**The options** (`GET /api/runtime-options` is the authority; the schema's `runtime_options` and the dashboard's Config tab are built from the same registry, `src/arbiterAI/runtimeOptions.cpp`). All but `reasoning_budget` and the `sampling` object apply at load:

| Option | Type | Default | Effect (llama.cpp flag) |
|--------|------|---------|-------------------------|
| `flash_attn` | boolean | llama.cpp's `auto` | Flash attention on/off (`-fa`). |
| `kv_cache_type_k`, `kv_cache_type_v` | `f32`, `f16`, `bf16`, `f8_e4m3`, `q8_0`, `q4_0`, `q4_1`, `iq4_nl`, `q5_0`, `q5_1` | `f16` | KV cache types (`-ctk`/`-ctv`), b12977's list. A type the GPU cannot write (`f8_e4m3` on Vulkan, which would make llama.cpp abort the process) is refused at load with `unsupported_option`; with `no_kv_offload` it loads, the cache on the CPU. |
| `n_gpu_layers` | integer ≥ 0 | 99 (all) | Layers offloaded (`-ngl`): llama.cpp counts the output layer as one more layer after the last and offloads the last N, so the output layer is on the GPU whenever N ≥ 1 and every layer is with N above the layer count. |
| `load_mode` | `auto`, `none`, `mmap`, `mlock`, `mmap_mlock`, `direct_io` | `auto` (`none` on a unified-memory GPU) | How the file is loaded (`--load-mode`). |
| `lazy_mode` | `auto`, `on`, `off` | `auto` | On-demand reading of the tensors the architecture marks, such as Qwen4's engram (per-layer n-gram embedding) table (`--lazy-mode`): `on` reads their rows through the page cache as tokens need them (needs mmap), `off` reads them whole into RAM at load, `auto` is `on` for such tensors over 4 GiB. Keep the table's file on an SSD with `on`, or use `off` when it sits on a spinning disk and the RAM holds it. |
| `no_mmap` | boolean | unset | Alias of `load_mode`: `true` is `none`, `false` is `mmap`; `load_mode` wins when both are set. |
| `n_batch`, `n_ubatch` | integer ≥ 1 | 2048, 512 | Logical and physical batch sizes (`-b`/`-ub`). |
| `n_threads`, `n_threads_batch` | integer ≥ 1 | all CPU cores | Threads for generation and for prompt processing (`-t`/`-tb`). |
| `no_kv_offload` | boolean | `false` | Keep the KV cache and KQV ops on the CPU (`-nkvo`). |
| `split_mode` | `none`, `layer`, `row`, `tensor` | `layer` | How the model is split across GPUs (`-sm`). |
| `tensor_split` | array of numbers ≥ 0 | even | Share of the model per GPU (`-ts`), e.g. `[3, 1]`. |
| `main_gpu` | integer ≥ 0 | 0 | The GPU for the whole model with `split_mode: none`, or for KV and intermediate results with `row` (`-mg`). |
| `override_tensor` | string | none | Tensor buffer overrides (`-ot`): `<tensor name pattern>=<buffer type>`, comma-separated. Patterns are regexes searched in the tensor name; buffer types are the devices' (`CPU`, `Vulkan0`, `CUDA0`, …). An unknown buffer type, an entry without `=` or a pattern that is not a valid regex is refused at load with `unsupported_option`. |
| `cpu_moe` | boolean | `false` | Keep the Mixture-of-Experts weights of every layer on the CPU (`--cpu-moe`). |
| `n_cpu_moe` | integer ≥ 0 | 0 | Keep those of the first N layers on the CPU (`--n-cpu-moe`). |
| `chat_template` | string | the GGUF's, else ChatML | A jinja chat template that replaces the GGUF's (`--chat-template`): it renders the prompt and parses reasoning and tool calls (see `POST /v1/chat/completions`). One that does not compile refuses the load. |
| `mmproj_use_gpu` | boolean | `true` | Vision models: the projector (the variant's `mmproj`) on the GPU; `false` runs the image encoder on the CPU (`--no-mmproj-offload`). |
| `image_min_tokens`, `image_max_tokens` | integer ≥ 1 | the mmproj's | Vision models with dynamic resolution: the fewest and most tokens an image is encoded to (`--image-min-tokens`/`--image-max-tokens`). Qwen-VL wants 1024 or more for grounding and OCR. |
| `swa_full` | boolean | llama.cpp's default | Full-size sliding-window attention cache (`--swa-full`). |
| `n_parallel` | integer ≥ 1 | 1 | Slots: how many requests the model serves at once (`-np`). See *Parallel slots* below. |
| `prefill_yield` | integer 0 to 90 | 0 (off) | Load-time collective share of accounted step time for compatible generators/shorter prompts beside an eligible long text prefill, with equal active priorities. Cooperative budgeting, not a wall-clock reservation. Mixed-priority text fairness takes precedence, including at 0. See *Parallel slots* and *Cold text prefills* below. |
| `ctx_checkpoints` | integer ≥ 0 | 32 | Context checkpoints per slot (`--ctx-checkpoints`) for models whose memory cannot drop the end of a sequence: hybrid and recurrent ones (Qwen3.5 and later, Mamba, LFM2) and SWA ones without `swa_full`. With `cache_prompt` the prefill saves the state the memory cannot roll back, `n_ubatch` + 4 and 4 tokens before the prompt's end and every `checkpoint_min_step` tokens before that, in RAM (one recurrent state each, tens of MiB on a 35B model); a request that shares only part of the slot's cells resumes from the newest checkpoint inside the shared prefix instead of decoding its whole prompt again. 0: off. |
| `checkpoint_min_step` | integer ≥ 1 | 8192 | The fewest prompt tokens between two checkpoints in the middle of a prompt (`--checkpoint-min-step`). |
| `prompt_cache_affinity_protection_seconds` | integer ≥ 0 | 300 | Load-time soft retention preference after successful keyed local inference. `0` keeps named lookup with no extra protection. Applies to fresh engines and Ready promotion; see [prompt cache affinity](#prompt-cache-affinity). |
| `kv_unified` | boolean | llama.cpp's default (off) | With `n_parallel` > 1, one KV buffer the slots share (`-kvu`) instead of a fixed share per slot. |
| `vulkan_no_host_visible_vram` | boolean | `false` | Vulkan: skip the host-visible (BAR) heap, device-local memory only. |
| `reasoning_budget` | integer ≥ -1 | unlimited | Live: see below. |
| `sampling` | object | none | Live: the model's defaults of the request's sampling fields, by the same names (`{"temperature": 0.6, "top_k": 20}`); see *Sampling fields* under `POST /v1/chat/completions`. Catalog entries carry `"group": "sampling"`. |
| `speculative` | object | off | Load-time: speculative decoding (`--spec-*`); see *Speculative decoding* below. Catalog entries carry `"group": "speculative"`. |

`override_tensor`, `cpu_moe` and `n_cpu_moe` are applied in that order. The server log lists the tensors they moved (`Model 'gpt-oss-20b': 144 tensors on overridden buffer types: blk.0.ffn_gate_exps.weight (134 MiB mxfp4) -> Vulkan_Host, …`; a CPU override lands in the GPU backend's pinned host buffer) and the load line prints every effective setting (`ngl=99, load_mode=none, split_mode=layer, …, tensor_overrides=[…], n_batch=2048, …, type_k=f16, …`) and `runtime_options={…}`. Measured on gpt-oss-20b Q4_K_M: the GPU model buffer is 10694 MiB, 5840 MiB with `n_cpu_moe: 12` and 987 MiB with `cpu_moe: true`.

**The fit check and weights kept off the GPU.** With `cpu_moe`, `n_cpu_moe`, an `override_tensor` entry to a `CPU…` buffer type or an `n_gpu_layers` that leaves layers off the GPU, the load's fit check reads the variant's GGUF tensor tables (no weights are read) and places each tensor as llama.cpp does: the VRAM needed is the weights left on the GPU plus the variant's overhead (`min_vram_mb` less the weights), and the moved weights must fit in free RAM. Before the file is downloaded, free VRAM and RAM together are compared with `min_vram_mb` (not for `n_gpu_layers` alone: its effect takes the file's layer count); the check after the download then applies. On a unified-memory GPU the moved weights take the same memory, so they do not make a model fit. The log shows the result (`Fit check of 'm' variant 'Q4_K_M' with weights off the GPU (from the GGUF tensor table): needs 5437 MiB of VRAM and 6851 MiB of RAM for the moved weights: fits`).

**Vision models.** A variant's `mmproj` (the projector GGUF) downloads with the variant, its bytes in the
variant's download progress, and loads beside the model; a projector that fails to load fails the model's load.
The log shows it: `Model 'm' projector loaded: <path> (on the GPU, image tokens 1024..the mmproj's, M-RoPE yes)`.
The fit check adds the projector's `file_size_mb` to `min_vram_mb` when it is on the GPU (or on a unified-memory
GPU), so `min_vram_mb` counts the model alone.

**Context.** A load that gives no `context` uses the model config's `default_context` when it has one; otherwise the largest context that fits the free VRAM, capped by the model's training context.

**Parallel slots.** A local model loaded with `n_parallel: N` serves N requests at once, each on a slot of its own (a sequence of one llama.cpp context), from the server and the library alike; more requests wait in its queue for a free slot. The slots share each decode step: the prompt chunks of the slots in prefill and one token of every generating slot go into one batch of at most `n_batch` tokens, and each slot samples and streams its own reply. Requests to different models still take turns on the GPU, step by step.

- `context` (`context_size`) stays the context of **one** request: the KV cache holds `context × n_parallel` tokens (llama.cpp's `n_ctx`), and `context_size` in the responses is the per-slot context. The fit check counts every slot: each slot past the first adds its KV at the config's `base_context` to `min_vram_mb`, and the largest context offered is the one every slot can hold.
- A request never takes more than its context, with `kv_unified` too: a prompt larger than it fails at once, and a reply that fills it ends with an error on its own slot while the other slots go on.
- With equal active priorities, a long prompt can fill every step, and the other slots then get one token (or one draft) per step until it is done. With `prefill_yield` above zero, a text prefill with at least 2048 uncached cells remaining yields when a compatible slot is generating or another compatible prefill has at most a quarter as much work left. Eligible prefills split a nominal collective 512-token piece budget, bounded by batch capacity, and alternate with the other compatible work. Classification uses remaining work, not conversation length. This applies with spare slots too; it does not require full occupancy. Mixed-priority text contention uses the policy below instead.
- A client that disconnects frees its slot at the next step, retaining its confirmed prefix as described under `cache_prompt`; a waiting request selected by the priority/fairness cycle can take that slot. Cancelling a queued request changes no occupied or idle slot record. A cancellation or context-full error on one slot leaves healthy neighbouring slots progressing.
- `cache_prompt` keeps a record of each slot's confirmed cells. A usable [named entry](#prompt-cache-affinity) takes preference. Otherwise, selection considers unprotected idle destinations first, reclaiming the oldest protected idle slot if necessary. Within that policy, with the host cache off, a request goes to a compatible idle continuation slot, else an empty slot, else the oldest idle slot. With the [host cache](#shared-host-session-cache) enabled, the longest actually restorable resident/host prefix wins; a host entry restores into an eligible empty or oldest idle slot. A busy preferred slot never blocks another idle slot. An image is evaluated into its slot's sequence, and its record includes the image's SHA-256, so another image never reuses its cells.
- Idle status eventually shows the retained record-cell count after completion. The completion callback sees the published record, but `/api/models/loaded` and `/api/stats` may still show the previous step's slot status until the engine publishes its next snapshot.
- With `n_parallel` 1 (the default) a request that reuses nothing clears the resident KV memory, so its reply does not depend on the one before; with several slots a slot is cleared alone, and a long reply at `temperature: 0` may differ slightly from the one-slot reply (the cells land elsewhere in the cache).
- Measured on Qwen2.5-1.5B-Instruct Q4_K_M (Radeon 8060S, Vulkan), 8 concurrent requests of 128 tokens: 159 tokens/s in total with `n_parallel` 1, 358 with 4.

**Cold text prefills.** To give ongoing local generators a larger collective share beside an unavoidable
cold text prompt, choose the existing load-time setting `prefill_yield: 50`, accepting a longer cold
start. For example, the load request's `runtime_options` can include:

```json
{"n_parallel": 4, "prefill_yield": 50}
```

The default remains 0, which disables this yielding heuristic. Values 1–90 select a fixed percentage;
50 budgets half of the accounted step time for the other compatible work collectively, not half per request.
Shares above 50 remain supported and allocate more accounted time to that group, with a further
prefill trade-off. This is a model load option shared by embedded and HTTP callers through SlotEngine;
apply a change on the next load, not as a sampling field or per-request priority.

Budgeting is cooperative between completed steps. An eligible prefill piece adds timing debt
proportional to `prefill_yield / (100 - prefill_yield)`; steps serving the other group repay it.
The accounting covers batch assembly, decode and synchronization, ending before sampling/delivery.
It does not reserve an instantaneous percentage of wall time, interrupt an in-flight backend operation,
or bound delivery gaps. Eligibility is reevaluated between steps. When no eligible prefill remains
(including the final tail below 2048 cells or retirement of its last compatible competitor), debt resets;
a lone prefill proceeds without yield waits. The configured percentage itself stays fixed throughout.
There is no adaptive option. Image evaluation, different adapter sets and different model engines
have no latency guarantee from this text setting.

Task #1110's four-slot Qwen3.5-0.8B Q8_0/Vulkan observations used three 4096-token generators and a
zero-cache 120000-token cold request, with speculation and checkpoints off. The initial fixed-50
bursts were 1.892–1.955× their corresponding no-cold baselines, versus 3.918–3.971× at fixed 25.
Later fixed-50 trials missed the ≤2× per-generator target, reaching 2.219×, 2.004× and 5.804×.
All jobs requested quiet, but this shared host ignored that lock. The target remains **unproven**;
the user waived performance testing for acceptance here. Missing quiet does not establish a cause.
The initial sustained observations also show the cold-start cost of 50 versus 25: mean TTFT +53.4%,
completion +53.0%, wall-prefill throughput −34.8%. These observations are not a prediction or guarantee
for another workload. A proposed adaptive boost to 50 would have the same share during full contention;
the evidence does not justify adding it or establish that it would fix the misses.

The [opt-in benchmark and exact replay commands](cold-prefill-benchmark.md) retain per-stream
timestamps, gaps, returning-turn/cache diagnostics and contention entry/exit/lone progress.
See the [reference observations](cold-prefill-reference-results.md),
[later diagnostics](cold-prefill-diagnostics-results.md),
[replication](cold-prefill-replication-results.md) and
[acceptance disposition](cold-prefill-disposition.md) for settings, all trials, costs and limitations.
Model-backed [lifecycle coverage](cold-prefill-lifecycle-test-evidence.md) exercises completion,
cancellation, unload and Ready-to-Loaded recreation with speculation off/on; it establishes functional
behavior rather than a performance threshold. Long-context timing remains opt-in.
The [final verification record](cold-prefill-final-verification.md) records the completed build,
functional checks and named skips.

**Speculative decoding.** `runtime_options.speculative` lets a proposer guess the next tokens of a reply, and
the model checks the guesses in one batch, as llama-server's `--spec-*` (llama.cpp's `common_speculative`). The
model keeps the guesses its own sampler picks and its first own token after them, so the reply is the one it
writes alone (at `temperature: 0`, the same text), sooner when the guesses hold. Each slot speculates on its own.

| Option | Type | Default | Effect (llama.cpp flag) |
|--------|------|---------|-------------------------|
| `types` | array of `none`, `draft`, `mtp`, `ngram_simple`, `ngram_map_k`, `ngram_map_k4v`, `ngram_mod`, `ngram_cache` | `["none"]` | The proposers (`--spec-type`). Each step the first that has a guess proposes, n-gram types before `draft` and `mtp`. The n-gram types look the guess up in the request's own tokens (code edits, repetitive text); `draft` runs `draft_model`; `mtp` the model's own multi-token-prediction layers. `draft` and `mtp` together are refused. |
| `draft_model` | string | none | `draft`: the model config whose model drafts (`-md`). |
| `draft_variant` | string | its default | `draft`: the variant of `draft_model`. |
| `draft_n_gpu_layers` | integer ≥ 0 | the model's `n_gpu_layers` | `draft`: the draft model's offloaded layers (`-ngld`). |
| `cache_type_k` | KV cache type | `mtp`: `kv_cache_type_k`; `draft`: `f16` | The key type of the draft context's KV cache (`-ctkd`). The MTP cache grows with the context like the model's (about 2.5 MiB per 1K tokens on Qwen4 at f16). |
| `cache_type_v` | KV cache type | `mtp`: `kv_cache_type_v`; `draft`: `f16` | The value type of the draft context's KV cache (`-ctvd`). |
| `n_max` | integer ≥ 0 | 3 | The most tokens drafted in one step (`--spec-draft-n-max`); `draft` and `mtp` only, the n-gram types draft as much as their match holds. |
| `n_min` | integer ≥ 0 | 0 | A shorter draft is not checked (`--spec-draft-n-min`); `draft` and `mtp` only. |
| `p_min` | number 0–1 | 0 | Drafting stops at a token the drafter is less sure of (`--spec-draft-p-min`); `draft` and `mtp` only. |

- **`draft`.** The draft model is another entry of the model configs: it downloads with the model (from a load or
  `POST /api/models/:name/download`), is stored under its own name (and kept by cleanup while its model is loaded),
  and loads beside the model on the same devices. The fit check adds its variant's `min_vram_mb` to the model's,
  and its `context_scaling.vram_per_1k_context_mb` to each slot's cost per 1K context tokens (the draft context
  has as many cells as the model's), which lowers the largest context offered (both 0 with `draft_n_gpu_layers:
  0`); the log says so (`Fit check of 'm' variant 'Q4_K_M' counts its draft model 'd' variant 'Q8_0': 1000 MiB of
  VRAM at the target's base context, plus 112 MiB per 1K context tokens per slot`). It must share the model's
  vocabulary: otherwise the load fails with `draft_vocab_mismatch`. A `draft_model` that is not a llama model config fails it
  with `unsupported_option`.
- **`mtp`** loads the model with its MTP layers (`load_mtp`) and drafts on an MTP context beside it. A GGUF without
  them (`common_speculative_types_from_gguf`, else `<arch>.nextn_predict_layers`, for a split GGUF whose first
  file lacks the MTP tensors) fails the load before the weights load, with `unsupported_option`:
  `Model 'm' has no MTP (multi-token prediction) layers: speculative type mtp needs a GGUF with them`. On a
  hybrid model (Qwen3.5) the context keeps `n_rs_seq` recurrent states per slot to drop a rejected draft, so
  drafts are at most that long. The other types are switched off with a warning on recurrent and hybrid models.
- Requests with images are not speculated. Grammars (`json_schema`, `response_format`, `grammar`, tool calls)
  check the drafted tokens as they do the model's own.
- **Per request**, `speculative.n_max` (at most the load-time `n_max`: the context is sized for it) and
  `speculative.n_min` override the options, by llama-server's names; see *Speculative fields* under
  `POST /v1/chat/completions`.
- The load log shows the proposers (`[llama] speculative decoding: ngram-cache (at most 8 tokens drafted per
  step)`), and each request what it kept (`[llama] slot 0: speculative decoding kept 68 of 84 drafted tokens`).
  The counts are in the response's `usage` and `timings` and in `GET /api/stats/history`.
- With `n_parallel` > 1 every slot speculates. On a GPU whose kernels depend on the batch size (Vulkan), a model's
  `temperature: 0` reply can change with the number of requests at once, with or without speculation.

Measured on a Radeon 8060S (Vulkan, b12977) with one request: the generation tokens/s of a code edit (rename a
variable in a 9-line Python function and reply with the function, 80 to 200 tokens), the median of 3 runs. Each
reply is the same text as without speculation (`LlamaSpeculativeTest.BenchGenerationSpeedWithAndWithoutSpeculation`).

| Model | Types | Without | With | Kept of drafted |
|-------|-------|---------|------|-----------------|
| Qwen2.5-1.5B-Instruct Q4_K_M | `ngram_cache` | 162.6 | 285.7 (1.76×) | 68 of 84 |
| | `ngram_mod` | 162.6 | 237.3 (1.46×) | 35 of 64 |
| | `ngram_map_k4v` | 161.9 | 178.6 (1.10×) | 13 of 13 |
| | `ngram_map_k` | 162.1 | 177.4 (1.09×) | 13 of 13 |
| | `ngram_simple` | 161.7 | 141.8 (0.88×) | 15 of 192 |
| Qwen3-8B Q4_K_M, drafted by Qwen3-0.6B Q8_0 | `draft` | 41.7 | 55.2 (1.32×) | 130 of 206 |
| Qwen3-1.7B Q8_0, drafted by Qwen3-0.6B Q8_0 | `draft` | 100.7 | 80.7 (0.80×) | 130 of 209 |
| Qwen3.5-0.8B Q8_0 | `mtp` | 163.3 | 213.2 (1.31×) | 139 of 182 |

`ngram_simple` drafts upstream's 48-token continuations of a 12-token match, which a short edit rarely
continues. A draft model pays off when it is much cheaper than the model: on this GPU Qwen3-0.6B costs about
60% of Qwen3-1.7B per token, but a seventh of Qwen3-8B.

**Runtime options on a loaded model.** Changing load-time options (`apply: load` in the catalog) reloads the model. Busy or locked models refuse a settings reload; failed reloads attempt to restore the previous settings and return the error. Same-settings calls keep the resident model. Registry Live fields (`reasoning_budget` and `sampling`) apply from the next request without reloading; omitting a Live field from an explicit override returns it to the config's value. A request already generating keeps the values it started with. Pinned `Ready` promotion recreates the context with its retained settings.

**`reasoning_budget`** limits the reasoning block (`<think>` on the Qwen3 family) of local llama.cpp models, through llama.cpp's reasoning-budget sampler, as llama-server's `--reasoning-budget`. The tags come from the model's chat template:

| Value | Effect |
|-------|--------|
| unset or `-1` | No limit. |
| `0` | Thinking off: the template renders its thinking-off prompt (`enable_thinking` false; Qwen3's closes an empty `<think>` block), and a block that opens anyway is closed at once, so `reasoning_content` is empty. |
| `N` > 0 | After N tokens inside the block (at the next complete UTF-8 character) the end tag is forced and the model goes on to its answer. `reasoning_content` holds the N tokens; the forced end tag counts as completion tokens. |

A template whose generation prompt already opens the block counts from the first generated token. For models whose template has no reasoning block (Llama 3, Mistral, Qwen2.5, …) and for `api_format: harmony` models (gpt-oss, which keep `Reasoning: high`), it does nothing, whatever its value. Loading an `api_format: harmony` model with the option set logs once that it is ignored.

```bash
curl -X POST http://localhost:8080/api/models/qwen3-8b/load \
  -H 'Content-Type: application/json' \
  -d '{"runtime_options": {"reasoning_budget": 1024}}'
```

**Response (200):** `{"status": "loaded", "model": "qwen2.5-7b-instruct", "context_size": 65536, "max_context_size": 262144}`
— `context_size` is what was actually allocated, which can be lower than requested when it does not fit. Also carries the model's active `runtime_options` (which `GET /api/models/loaded` also shows).

**Response (202):** `{"status": "downloading", "model": "qwen2.5-7b-instruct"}` — model file is being downloaded.

**Response (409):** The model is running inference and can't be reloaded with new settings until the request finishes.

**Response (400):** Model load failed. The response includes structured error details so callers can programmatically react to the failure.

```json
{
  "error": {
    "message": "Model architecture is not supported by this llama.cpp build",
    "type": "invalid_request_error",
    "code": "model_load_error",
    "param": "model",
    "details": {
      "model": "qwen3.5-27b",
      "variant": "Q4_K_M",
      "context_requested": 4096,
      "error_code": "model_load_error",
      "reason": "unsupported_arch",
      "recoverable": false,
      "action": "update_server",
      "suggestion": "Update the server to a newer version that supports this model architecture, or use a different model.",
      "llama_log": "llama_model_load: error loading model architecture: unknown model architecture: 'qwen35'\nllama_model_load_from_file_impl: failed to load model"
    }
  }
}
```

**`details.reason` values:**

| Reason | Description | Recoverable |
|--------|-------------|-------------|
| `file_not_found` | GGUF file does not exist at the expected path | Yes |
| `file_corrupt` | GGUF header invalid, bad magic, or file truncated | Yes |
| `insufficient_vram` | Not enough GPU memory to load model at requested context | Yes |
| `insufficient_ram` | Not enough system RAM | Yes |
| `context_too_large` | Requested context size exceeds model or hardware limits | Yes |
| `unsupported_arch` | Model architecture not supported by this llama.cpp build | No |
| `unsupported_option` | A runtime option the devices cannot honour (a KV cache type the GPU cannot write), that is malformed (`override_tensor`'s buffer type or syntax), or that the model cannot use (`speculative.draft_model` that is not a llama model config, `mtp` on a GGUF without MTP layers); `action: change_runtime_options` | No |
| `draft_vocab_mismatch` | `speculative.draft_model` does not share the model's vocabulary (llama.cpp's `common_speculative_are_compatible`); `action: change_runtime_options` | No |
| `backend_error` | Generic llama.cpp internal error | No |
| `unknown` | Could not classify the failure | No |

**`details.action` values:**

| Action | Description |
|--------|-------------|
| `redownload` | Re-download the model file (file missing) |
| `delete_and_redownload` | Delete the corrupt file, then re-download |
| `reduce_context` | Retry with a smaller context size |
| `use_smaller_variant` | Try a smaller quantization variant |
| `update_server` | Update the server to a newer version |
| `check_logs` | Inspect the `llama_log` field or server logs for details |
| `change_runtime_options` | Change the runtime option `summary` names |

**`details.recoverable`** is `true` when the caller can take an automated action (re-download, reduce context, switch variant) to resolve the failure. When `false`, human intervention or a server update is required.

**Response (507):** Insufficient storage — the model file won't fit within the configured storage limit. Includes `available_bytes`, `required_bytes`, and `storage_limit_bytes` for programmatic decision-making.

#### Request priority and fairness

Local tokenizer selection and each model's slot admission use independent repeating cycles: three choices
by (lowest effective priority, arrival order at that stage), then one of the oldest valid waiting job
regardless of priority. Equal ranks are FIFO, including absent priority versus explicit 0. Successful
service/admission consumes one choice, including each admission when several slots free together;
cancelled/invalid jobs and failed admissions consume none. New arrivals do not reset the cycle; idle queues
may reset. Job selection precedes cache-aware idle-slot selection and never bypasses adapter/KV
compatibility. Resources are not left idle to preserve a ratio.

The oldest valid waiting job gets a turn within four actual selections. A valid job with `W` older waiting
jobs is selected within `4*(W+1)` selections while that stage offers service.

Within a model, runnable active text requests with different effective priorities use a separate
three-priority-turns/one-fairness-turn cycle. Priority turns choose (lowest priority, least recent useful
service, slot-admission order). Fairness turns choose (least recent useful service, slot-admission order)
regardless of rank. New admissions start behind requests already awaiting fairness. Only productive turns
count, and compatible peers served in a batch also receive useful-service stamps. Completion, cancellation,
unload and slot reuse clear the request's service state.
Fairness turns also include runnable multimodal slots so a different adapter set can continue making
progress; priority turns rank only text requests.

The selected request anchors the batch: choose its LoRA set first and reserve useful capacity for at least
one prefill token or a decode opportunity before peers or speculative drafts. Different LoRA sets take
separate compatible turns. While this policy is active, a turn adds at most `min(512, n_batch)` text prefill
tokens **across the whole batch**; priority turns exclude lower-priority prefill peers. Compatible batching
and speculation preserve that cap and anchor service. With `S` slots, each continuously runnable active
text request receives useful service within `4*S` productive model turns under sustained mixed-priority
contention.

Mixed-priority fairness takes precedence over the time-debt `prefill_yield` heuristic even at
`prefill_yield: 0`. When active priorities become equal, existing batching and configured `prefill_yield`
behavior resume, without the mixed-priority aggregate cap. The cycle and 512-token cap are fixed defaults,
not additional configuration knobs.

Scheduling is cooperative between work units: an ongoing tokenization or GPU operation is never
interrupted. Urgent arrivals wait for a free slot when all are occupied; priority does not evict requests
or reserve slots. Bounds count service opportunities while runnable, excluding pauses, loading, waiting
for a slot and another model using the GPU. Three-to-one concerns selections, not GPU time, token
throughput, priority-gap weighting, a 75/25 latency guarantee or a wall-clock SLA. There is no cross-model
priority arbitration or embedding/audio/image priority guarantee.

#### `POST /api/models/:name/unload`

Unload a model from VRAM. Pinned models move to `Ready` state instead. The saved load request survives both unload and eviction; the next inference reloads it with current config defaults merged with its saved overrides.

**Response (200):** `{"status": "unloaded", "model": "qwen2.5-7b-instruct"}`

**Response (409):** the model is locked (`code: model_locked`); unlock it first.

#### `POST /api/models/:name/pin`

Pin a model to keep it in RAM for quick reload after eviction from VRAM. Pinning only changes which model gives way:

- **Eviction:** a pinned model is not evicted to make room for another model.
- **Unload:** an explicit unload (or a swap) moves it to `Ready`, its weights kept in RAM.
- **Other loads:** it does not stop them. A model that does not fit on the GPU beside it loads on the CPU instead. To refuse such loads, lock the model.

**Response (200):** `{"status": "pinned", "model": "qwen2.5-7b-instruct"}`

#### `POST /api/models/:name/unpin`

Unpin a model, allowing LRU eviction.

**Response (200):** `{"status": "unpinned", "model": "qwen2.5-7b-instruct"}`

#### `POST /api/models/:name/lock`

Lock a loaded model so it stays loaded until it is unlocked. While it is locked:

- **Removal is refused** (409, `code: model_locked`): unload, eviction, `swapModel`, a load call that would reload it with other settings, and deleting its config or files. A load call with its current settings still applies the live options (`reasoning_budget`, `sampling`).
- **A model that does not fit on the GPU beside it fails to load,** instead of falling back to the CPU or being placed on named devices that cannot hold it. This holds for a load call and for a chat request that would load the model.

A request refused because of a lock gets HTTP 409, in OpenAI's error format. `code` is `model_locked`, and `available_models` lists the models loaded now (`GET /v1/models` lists them too):

```json
{"error": {"message": "Model 'Qwen3.6-35B-A3B' does not fit on the GPU beside the locked model 'Qwen4-35B-A3B'; available models: Qwen4-35B-A3B",
           "type": "invalid_request_error", "param": "model", "code": "model_locked",
           "available_models": ["Qwen4-35B-A3B"]}}
```

A streaming request gets this status too when the refusal comes within its first 2 s, which it does unless the scheduler is busy loading another model.

`locked: true` on a `startup_models` entry locks the model once it loads at startup. The dashboard's Loaded Models table has Lock and Unlock buttons, and each startup model on its Config tab a Lock checkbox; that entry's Save & Load reloads the model with the entry's settings even when it is locked, and leaves it locked as the checkbox says.

**Response (200):** `{"status": "locked", "model": "Qwen4-35B-A3B"}`. **400** `model_not_loaded` when the model is not loaded; **404** when it is not tracked.

#### `POST /api/models/:name/unlock`

Unlock a locked model.

**Response (200):** `{"status": "unlocked", "model": "Qwen4-35B-A3B"}`

#### `POST /api/models/:name/download`

Initiate a model download. The quantization variant may be given as a query parameter
(`?variant=Q4_K_M`) or in a JSON body (`{"variant": "Q4_K_M"}`); omitting it auto-selects the best
fitting variant.

Files of 64 MB or more are fetched over up to 8 ranged connections in parallel when the host supports
range requests — hosts commonly throttle per connection, so this is several times faster than a single
stream. The transfer falls back to one stream when ranges aren't supported.

A model downloads one variant at a time. Requesting another variant while one is downloading queues it
(the response is `202 downloading`); it starts when the current download finishes or fails.

**Response (200):** `{"status": "already_available", "model": "..."}` — already downloaded.

**Response (202):** `{"status": "downloading", "model": "..."}` — download started.

**Response (507):** Insufficient storage. Same format as the load endpoint.

#### `DELETE /api/models/:name/download`

Cancel an in-flight download. The transfer aborts, the partial file is removed, and the model returns to
`Unloaded`.

**Response (200):**

```json
{"status": "cancelled", "model": "Qwen3-VL-32B-Thinking"}
```

**Response (404)** — no download is active for that model:

```json
{"error": {"message": "No active download for model 'x'", "type": "not_found_error",
           "param": "model", "code": "no_active_download"}}
```

#### `GET /api/models/:name/download`

Get download status for a model. Includes speed and ETA when download is active.

**Response:**

```json
{
  "model": "qwen2.5-7b-instruct",
  "state": "Downloading",
  "bytes_downloaded": 1250000000,
  "total_bytes": 4680000000,
  "percent_complete": 26.7,
  "speed_mbps": 85.3,
  "eta_seconds": 38
}
```

When not downloading:

```json
{
  "model": "qwen2.5-7b-instruct",
  "state": "Loaded"
}
```

#### `GET /api/models/:name/lora`

The model's LoRA adapters (its config's `lora_adapters`) with their current scales.

**Response (200):**

```json
{
  "model": "stories15m-moe",
  "loaded": true,
  "adapters": [
    {"id": 0, "name": "shakespeare", "filename": "moe_shakespeare15M.gguf", "default_scale": 1.0, "scale": 0.5,
     "path": "/models/moe_shakespeare15M.gguf"}
  ]
}
```

While the model is loaded (`loaded`), the list is the adapters it loaded, whose ids requests use, even when the
config has changed since (the config's adapters apply from the next load); `default_scale` is the config's
entry for the same file. Otherwise it is the config's `lora_adapters`. `scale` is the scale requests get unless
they give their own: the loaded model's (`POST` below), else the config's `default_scale`; `path` is only there
while the model is loaded. A model without adapters lists none.
**Response (404):** the model is not in the catalog.

#### `POST /api/models/:name/lora`

Set a loaded model's adapter scales live, without a reload (llama-server's `POST /lora-adapters`). The body is
`[{"id": 0, "scale": 0.5}, …]` (or the same list under `"lora"`); adapters it leaves out get 0. The scales hold
until the model unloads (a pinned model's move to `Ready` keeps them); a reload starts from the config's again.
A request's `lora` field still wins for that request.
Scales must be finite and within the inclusive float range
[-3.4028234663852886e38, 3.4028234663852886e38]; negative and fractional scales are allowed.
An invalid scale returns 400 with the adapter id, supplied value and range requirement, leaving all live
scales unchanged.

```bash
curl -X POST http://localhost:8080/api/models/stories15m-moe/lora -H 'Content-Type: application/json' \
  -d '[{"id": 0, "scale": 0.5}]'
```

**Response (200):** the `GET` body with the new scales. **Response (400):** a body that is not such a list, or an
`id` that is not one of the model's adapters, or a scale outside the finite float range.
**Response (404):** not in the catalog. **Response (409):** the
model is not loaded.

---

### 3.3 Model Config Injection

Add, update, retrieve, or remove model configurations at runtime without restarting the server. All config injection endpoints use the same JSON format as model config files.

#### `POST /api/models/config` — Add Model(s)

Add one or more new model configurations. Fails if any model already exists (atomic — no partial adds).

**Single model request:**

```json
{
  "model": "gpt-4o-mini",
  "provider": "openai",
  "ranking": 80,
  "max_tokens": 16384,
  "context_window": 128000,
  "pricing": {
    "prompt_token_cost": 0.00015,
    "completion_token_cost": 0.0006
  }
}
```

**Bulk request:**

```json
{
  "models": [
    {
      "model": "gpt-4o-mini",
      "provider": "openai",
      "ranking": 80
    },
    {
      "model": "my-local-model",
      "provider": "llama",
      "file_path": "/models/custom.gguf"
    }
  ]
}
```

**Response (201):** `{"added": ["gpt-4o-mini", "my-local-model"]}`

**Response (409):** Model already exists. No models are added.

**Response (400):** Validation error (missing required fields).

**Supported model config fields:**

| Field | Required | Description |
|-------|----------|-------------|
| `model` | Yes | Unique model identifier |
| `provider` | Yes | Provider type (`openai`, `anthropic`, `deepseek`, `openrouter`, `llama`, `mock`) |
| `ranking` | No | Preference order 0–100 (default: 50) |
| `mode` | No | Operation mode (default: `"chat"`) |
| `api_base` | No | Custom API endpoint URL |
| `file_path` | No | Local model file path |
| `api_key` | No | API key for this model |
| `context_window` | No | Context window size in tokens |
| `max_tokens` | No | Maximum tokens per completion |
| `max_input_tokens` | No | Maximum input tokens |
| `max_output_tokens` | No | Maximum output tokens |
| `pricing` | No | `{prompt_token_cost, completion_token_cost}` |
| `hardware_requirements` | No | `{min_system_ram_mb, parameter_count}` |
| `context_scaling` | No | `{base_context, max_context, vram_per_1k_context_mb}`. `vram_per_1k_context_mb` is measured with an f16 KV cache; with `kv_cache_type_k`/`_v` set, the fit check replaces its KV part (the attention layers' `attn_k`/`attn_v` widths in the GGUF) with the same at those types. A figure smaller than that KV part at f16 is taken as measured at the configured types and used as it is. |
| `variants` | No | Array of quantization variants (local models) |

**Variant object fields:**

| Field | Description |
|-------|-------------|
| `quantization` | Quantization format (e.g., `Q4_K_M`, `Q8_0`, `F16`) |
| `file_size_mb` | File size in MB |
| `min_vram_mb` | Minimum VRAM in MB |
| `recommended_vram_mb` | Recommended VRAM in MB |
| `download` | `{url, sha256, filename}` |

#### `PUT /api/models/config` — Add or Update Model(s)

Create new models or merge updated fields into existing models. Same request format as POST.

**Response (200):**

```json
{
  "updated": ["gpt-4o-mini"],
  "added": ["my-local-model"]
}
```

#### `GET /api/models/config/:name` — Get Model Config

Retrieve the full configuration for a model.

**Response (200):**

```json
{
  "model": "gpt-4o-mini",
  "provider": "openai",
  "mode": "chat",
  "ranking": 80,
  "context_window": 128000,
  "max_tokens": 16384,
  "max_input_tokens": 3072,
  "max_output_tokens": 1024,
  "pricing": {
    "prompt_token_cost": 0.00015,
    "completion_token_cost": 0.0006
  }
}
```

**Response (404):** Model not found.

#### `DELETE /api/models/config/:name` — Remove Model Config

Remove a model configuration. If the model is currently loaded, it is unloaded first.

**Response (200):** `{"status": "removed", "model": "gpt-4o-mini"}`

**Response (404):** Model not found.

#### Usage Examples

```bash
# Add a new cloud model
curl -X POST http://localhost:8080/api/models/config \
  -H "Content-Type: application/json" \
  -d '{
    "model": "gpt-4o-mini",
    "provider": "openai",
    "ranking": 80,
    "context_window": 128000,
    "pricing": {"prompt_token_cost": 0.00015, "completion_token_cost": 0.0006}
  }'

# Add a local GGUF model
curl -X POST http://localhost:8080/api/models/config \
  -H "Content-Type: application/json" \
  -d '{
    "model": "my-qwen-7b",
    "provider": "llama",
    "file_path": "/models/Qwen2.5-7B-Instruct-Q4_K_M.gguf",
    "context_window": 32768,
    "variants": [{
      "quantization": "Q4_K_M",
      "file_size_mb": 4680,
      "min_vram_mb": 5120,
      "download": {
        "url": "https://huggingface.co/bartowski/Qwen2.5-7B-Instruct-GGUF/resolve/main/Qwen2.5-7B-Instruct-Q4_K_M.gguf",
        "sha256": "abc123...",
        "filename": "Qwen2.5-7B-Instruct-Q4_K_M.gguf"
      }
    }]
  }'

# Update a model's ranking
curl -X PUT http://localhost:8080/api/models/config \
  -H "Content-Type: application/json" \
  -d '{"model": "gpt-4o-mini", "provider": "openai", "ranking": 95}'

# Get a model's config
curl http://localhost:8080/api/models/config/gpt-4o-mini

# Remove a model
curl -X DELETE http://localhost:8080/api/models/config/gpt-4o-mini

# Use the injected model immediately
curl -X POST http://localhost:8080/v1/chat/completions \
  -H "Content-Type: application/json" \
  -d '{"model": "gpt-4o-mini", "messages": [{"role": "user", "content": "Hello!"}]}'
```

#### Adding models from Hugging Face

The dashboard's **Downloaded Models** page (`/dashboard/storage`) has an **Add Model from Hugging Face**
card: paste a GGUF repo (`https://huggingface.co/unsloth/Qwen3-VL-32B-Thinking-GGUF` or `owner/name`, optionally
`/tree/<revision>`), pick variants, a vision projector, the KV cache type and a default context, then
**Add & Download** (progress shows under Active Downloads on the same page) or **Add without downloading**
(it downloads the first time it is loaded). The model is injected like `POST /api/models/config` (persisted
when `injected_config_dir` is set) and shows up in the Configuration page's Startup Models picker. Each variant's table row shows its minimum VRAM and the largest context
that fits on the best single GPU.

The generated config is built from the repo itself:

- **Variants** — one per quantization found in the repo's `.gguf` files (`Q4_K_M`, `UD-Q4_K_XL`, `BF16`, …),
  with split shards grouped in order and each file's SHA-256 (from Hugging Face's LFS metadata) for verification.
- **Projectors** — `mmproj*.gguf` files are offered as the vision projector; choosing one adds `image` to
  `input_modalities`.
- **Context sizing** — the first 256 KB of a GGUF is read to get the layer count and KV head shape, which
  give `context_scaling.vram_per_1k_context_mb` for the chosen KV cache type. Hybrid models
  (`full_attention_interval`) count only their attention layers.
- **Files** are stored under `<models_dir>/<owner>/<name>/` so files from different repos never collide.

Gated or private repos need a Hugging Face token in the server's environment (`HF_TOKEN`, or
`HUGGING_FACE_HUB_TOKEN`). It is sent only to `huggingface.co`, never forwarded on the CDN redirect.

#### `GET /api/huggingface/inspect?repo=<repo>`

Look up a repo. **Response:**

```json
{
  "repo": "unsloth/Qwen3-VL-32B-Thinking-GGUF",
  "revision": "main",
  "gated": false,
  "token_configured": false,
  "architecture": "qwen3vl",
  "context_length": 262144,
  "parameter_count": 32762123264,
  "suggested_name": "Qwen3-VL-32B-Thinking",
  "name_taken": true,
  "kv_mb_per_1k": {"f16": 256, "q8_0": 136, "q4_0": 72},
  "variants": [
    {"quantization": "Q4_K_M", "size_mb": 18847, "files": 1,
     "min_vram_mb": {"f16": 21760, "q8_0": 21248, "q4_0": 20992}}
  ],
  "projectors": [{"path": "mmproj-F16.gguf", "size_mb": 1142}],
  "default_projector": "mmproj-F16.gguf",
  "persisted": true
}
```

`min_vram_mb` includes `default_projector`. Errors: `400` for a bad or unknown repo (the Hub answers a
missing repo the same as a private one), `502` when huggingface.co can't be reached.

#### `POST /api/huggingface/add`

```json
{
  "repo": "unsloth/Qwen3-VL-32B-Thinking-GGUF",
  "model": "Qwen3-VL-32B-Thinking-HF",
  "quantizations": ["Q4_K_M"],
  "projector": "mmproj-F16.gguf",
  "kv_cache_type": "q8_0",
  "default_context": 65536,
  "replace": false,
  "download": true
}
```

The repo is read again server-side. Returns `201` (`200` when `replace` overwrote an existing model) with
`{"model", "replaced", "persisted", "downloads": [{"variant", "status"}], "config"}`, where `status` is
`started`, `queued` (behind the model's other variant), `already_downloaded`, or the error code; `409` if the name exists and `replace` is false. Download progress is on
`GET /api/downloads`.


---

### 3.4 Telemetry

#### `GET /api/stats`

Current system snapshot including hardware, loaded models, and performance metrics.

**Response:**

```json
{
  "hardware": {
    "total_ram_mb": 32768,
    "free_ram_mb": 16384,
    "cpu_cores": 12,
    "cpu_utilization_percent": 25.0,
    "gpus": [
      {
        "index": 0,
        "name": "NVIDIA RTX 3060",
        "backend": "CUDA",
        "vram_total_mb": 12288,
        "vram_free_mb": 8192,
        "compute_capability": 8.6,
        "utilization_percent": 10.0
      }
    ]
  },
  "models": [],
  "avg_tokens_per_second": 42.5,
  "active_requests": 0,
  "session_cache": {
    "cap_bytes": 0,
    "retained_bytes": 0,
    "reserved_bytes": 0,
    "peak_owned_bytes": 0,
    "entries": 0,
    "hits": 0,
    "misses": 0,
    "evictions": 0,
    "save_failures": 0,
    "restore_failures": 0,
    "saves": 0,
    "portable_saves": 0,
    "saved_bytes": 0,
    "restored_bytes": 0,
    "save_attempts": 0,
    "restore_attempts": 0,
    "boundary_stops": 0,
    "save_ms": 0.0,
    "restore_ms": 0.0,
    "boundary_ms": 0.0
  },
  "compute": {"paused": false}
}
```

`models` contains the same model-entry contract as [`GET /api/models/loaded`](#get-apimodelsloaded),
including optional local llama `scheduling` pressure and execution-start wait estimates.
Each summary is a snapshot, and `estimated_wait_ms: null` means unknown; see that endpoint for
zero/omission rules, estimator bounds and examples.

`compute` reports whether local inference is held (see `mastermind_quiet`). While held it reads
`{"paused": true, "reason": "master-mind quiet mode (perf run)", "since": 1760620000, "paused_seconds": 95}`.

`session_cache` is a thread-safe snapshot of the one runtime-wide host session
cache, shared across loaded local engines. Enable it explicitly, for example with
`"session_cache_ram_mb": 256` in the startup configuration. It defaults to off.
`retained_bytes` includes entries pinned after removal from lookup; `entries`
counts only searchable entries. `reserved_bytes` covers in-progress allocations,
and `peak_owned_bytes` is the high-water mark of retained plus reserved bytes.
These bytes include target/draft state, rollback buffers, tokens, metadata and
index storage; they are separate from model weights and device KV/recurrent-state
allocation reports.

`hits` counts successful full restorations admitted to a request; `misses` counts lookups finding no
eligible candidate. `evictions` counts capacity/LRU removals, excluding generation
invalidation and failed entries. Save/restore failures have separate counters.
`saves` counts newly committed entries, excluding duplicates/rejected saves;
`portable_saves` is its message/system-boundary subset. `saved_bytes` accumulates
charged owned bytes committed; `restored_bytes` accumulates confirmed snapshot
payload size, including saved anchors, rather than backend transfer volume.
`save_attempts`/`restore_attempts` and `save_ms`/`restore_ms` include rejected,
failed and cancelled helper invocations. `boundary_stops` counts successful
prefill endpoints visited; terminal marks, opt-out, zero cap and already-cached
endpoints add no stops. `boundary_ms` covers planning/endpoint handling and
includes nested `save_ms`; do not sum them as independent costs.
Info restore logs report capture reason, historical source slot, saved/actual
endpoint, destination slot and payload bytes. Debug logs report saves and
per-message mapping skips.

Request `timings.cache_n`, `timings.prompt_n` and cached-token usage report actual
reuse/decoding after successful start, not lookup matches or attempted restores.
Cancellation before start reports zero reuse. Full prompt usage retains cached
tokens. Existing prompt timing excludes preparation and incoming restoration;
external TTFT includes them. Shared aggregate counters can overlap across engines:
isolate a workload and compare before/after snapshots for attribution.
See [metric definitions](portable-prefix-diagnostics.md).
Counters and peak last for the runtime's lifetime, surviving unload, Ready
transitions and shutdown. Library `ModelRuntime::reset()` or a process restart
resets them and disables the cap; reading diagnostics never resets them.
Entries expire with their engine/context generation, including unload and Ready
transitions. No session state survives a server restart.

#### `GET /api/stats/history`

Inference history within a time window.

**Query parameters:**

| Parameter | Default | Description |
|-----------|---------|-------------|
| `minutes` | `5` | Time window in minutes (1–60) |
| `min_count` | `0` | With fewer inferences in the window, add older ones up to this many (0–1000; an hour is kept) |

**Response:**

```json
[
  {
    "model": "gpt-4",
    "variant": "",
    "job_id": 17,
    "cancelled": false,
    "tokens_per_second": 45.2,
    "prompt_tokens": 120,
    "completion_tokens": 80,
    "latency_ms": 150.0,
    "total_time_ms": 1800.0,
    "draft_tokens": 84,
    "draft_accepted_tokens": 68
  }
]
```

`latency_ms` is the wait: from the request until a local model's slot took it (the queue, tokenizing, and a model load
when one was needed). `total_time_ms` is the processing time from then until the end, the prompt and the generation;
the two add up to the whole request. The dashboard's Recent Inferences shows them as Wait, Processing and Total.

`draft_tokens` and `draft_accepted_tokens` are the tokens a local model's speculative decoding drafted and kept
(0 without speculation).

Every entry has a `modality`. For `transcription` and `speech`, `audio_seconds` is the length of the audio and
`realtime_factor` that length over the processing time; speech also has `audio_characters`. Only `qwen-tts` reports the
length of its speech so far.

#### `GET /api/scheduler/jobs`

Active inference scheduler jobs (local models only). Jobs flow through the
pipeline stages `queued` → `tokenizing` → `waiting` → `inferring`; completed
and cancelled jobs are not listed. Returns `[]` when the scheduler is not
running.

**Response:**

```json
[
  {
    "id": 17,
    "model": "my-local-model",
    "stage": "inferring",
    "streaming": true,
    "prompt_tokens": 120,
    "completion_tokens": 34,
    "queue_position": 0,
    "elapsed_ms": 2150.0,
    "prompt_tokens_per_second": 600.0,
    "generation_tokens_per_second": 68.0,
    "latency_ms": 1450.0
  }
]
```

| Field | Description |
|-------|-------------|
| `id` | Scheduler job ID (matches `job_id` in inference history) |
| `stage` | `queued`, `tokenizing`, `waiting`, or `inferring` |
| `streaming` | Whether the request is a streaming completion |
| `prompt_tokens` | Prompt token count (available once tokenized) |
| `completion_tokens` | Accounted output tokens so far, for streaming and non-streaming local jobs. Uses the same successful count increments as final usage, independent of buffered text, parser deltas or HTTP chunks |
| `queue_position` | Current accelerator waiting-queue snapshot; `0` while running or before a waiting position is assigned. Not a promised future dispatch rank: priority/fairness and new arrivals can change which request runs next |
| `elapsed_ms` | Time since the job was submitted |
| `prompt_tokens_per_second` | After prefill finishes: `(prompt tokens - cached prompt tokens) / prompt processing seconds`, with the same counts and duration as successful final telemetry. Fixed after publication; cached work is excluded |
| `generation_tokens_per_second` | Accounted output tokens divided by seconds since generation began, recomputed for each snapshot. A visible finished phase uses its frozen measured generation duration |
| `latency_ms` | Submission to execution-slot acquisition, including queueing, tokenization/preparation and model loading. Retained once acquired; this is not time to first token |

The three metrics are additive nullable numbers. Before slot acquisition,
`latency_ms` is `null`; before generation starts, both rates are `null`.
Prefill rates require a finished prompt phase and a positive finite prompt
duration. Generation rates require a started generation phase and a positive
finite live or finished duration. Zero-duration measurements (including
zero-token warming) do not invent a rate; invalid or nonfinite measurements
remain `null`. A valid phase with no processed/output tokens has numeric rate
`0`, including a fully cached prompt measured over a positive duration.
Clients should display unknown or absent metrics as a dash and preserve numeric
zero. `elapsed_ms` continues to measure wall time since submission, independently
of the phase durations. Terminal jobs disappear as before; final telemetry
retains its existing zero-duration fallback and cancelled-history zero rates.

Counts and phase data come from one synchronized request-owned progress
snapshot. The endpoint neither reads mutable final-only provider results nor
polls the engine, and publishes no per-token network updates. A short request
can finish between dashboard polls.

Both Overview (native/WebAssembly) and `/dashboard/classic` display these API
values in Active Requests at their existing two-second polling cadence. Rates
use one decimal place; latency uses milliseconds below one second, then seconds
or minutes. Unknown or older-server missing fields display a dash; numeric zero
remains visible.

#### `GET /api/stats/swaps`

Model swap history.

**Response:**

```json
[
  {
    "from": "model-a",
    "to": "model-b",
    "time_ms": 350.0
  }
]
```

#### `GET /api/hardware`

Current hardware information (refreshed on each call).

**Response:**

```json
{
  "total_ram_mb": 32768,
  "free_ram_mb": 16384,
  "cpu_cores": 12,
  "cpu_utilization_percent": 25.0,
  "gpus": [
    {
      "index": 0,
      "name": "NVIDIA RTX 3060",
      "backend": "CUDA",
      "vram_total_mb": 12288,
      "vram_free_mb": 8192,
      "compute_capability": 8.6,
      "utilization_percent": 10.0
    }
  ]
}
```

---

### 3.5 Storage Management

Manage downloaded model files on disk — track usage, set protection flags, configure automated cleanup, and monitor active downloads.

#### Concepts

- **Hot Ready** — Per-variant flag. Keeps model weights in system RAM after VRAM eviction for fast reload. Hot ready variants are protected from deletion.
- **Protected** — Per-variant flag. Prevents deletion by both manual delete requests and automated cleanup. Must be cleared before the file can be removed.
- **Guarded** — A variant is "guarded" if either hot ready or protected is set.
- **Shared files** — GGUF weights, shards, vision projectors (mmproj), and LoRA adapters remain on disk until their last registered owner is removed, including owners under other model names.

#### `GET /api/storage`

Current storage overview.

`used_by_models_bytes` counts the actual size of each distinct tracked file once. Missing files contribute zero. Storage limits and `available_for_models_bytes` use this physical usage; each variant's `file_size_bytes` remains its whole registered footprint, including shared files.

**Response:**

```json
{
  "models_directory": "/models",
  "total_disk_bytes": 500107862016,
  "free_disk_bytes": 350000000000,
  "used_by_models_bytes": 12500000000,
  "storage_limit_bytes": 53687091200,
  "available_for_models_bytes": 41187091200,
  "model_count": 3,
  "cleanup_enabled": true
}
```

#### `GET /api/storage/models`

List all downloaded model files with usage statistics and flags.

**Query parameters:**

| Parameter | Default | Description |
|-----------|---------|-------------|
| `sort` | `last_used` | Sort by: `last_used`, `size`, `name`, `downloads` |

**Response:**

```json
{
  "models": [
    {
      "model": "qwen2.5-7b-instruct",
      "variant": "Q4_K_M",
      "filename": "Qwen2.5-7B-Instruct-Q4_K_M.gguf",
      "file_path": "/models/Qwen2.5-7B-Instruct-Q4_K_M.gguf",
      "file_size_bytes": 4680000000,
      "file_size_display": "4.4 GB",
      "downloaded_at": "2025-01-15T10:30:00Z",
      "last_used_at": "2025-01-20T14:22:00Z",
      "usage_count": 47,
      "hot_ready": true,
      "protected": false,
      "runtime_state": "Loaded"
    }
  ],
  "total_count": 1,
  "total_size_bytes": 4680000000
}
```

#### `GET /api/storage/models/:name`

Get storage stats for all variants of a model.

**Response:**

```json
{
  "model": "qwen2.5-7b-instruct",
  "variants": [
    {
      "variant": "Q4_K_M",
      "filename": "Qwen2.5-7B-Instruct-Q4_K_M.gguf",
      "file_size_bytes": 4680000000,
      "usage_count": 47,
      "hot_ready": true,
      "protected": false
    }
  ]
}
```

#### `GET /api/storage/models/:name/variants/:variant`

Get storage stats for a specific variant.

**Response (200):** Single variant object (same fields as above).

**Response (404):** Variant not found.

#### `PUT /api/storage/limit`

Set the storage limit.

**Request body:**

```json
{
  "limit_bytes": 53687091200
}
```

**Response (200):**

```json
{
  "storage_limit_bytes": 53687091200,
  "available_for_models_bytes": 41187091200
}
```

#### `DELETE /api/models/:name/files`

Delete downloaded files for a model. Specify `variant` query parameter to delete a single variant, or omit to delete all variants.

Files still listed by another registered variant remain on disk. `freed_bytes` counts only bytes in files successfully removed, using their actual sizes. Removing an entry can succeed with `freed_bytes: 0` when all its files are shared or already missing.

**Query parameters:**

| Parameter | Description |
|-----------|-------------|
| `variant` | Specific variant to delete. Omit to delete all. |

**Response (200):**

```json
{
  "status": "deleted",
  "model": "qwen2.5-7b-instruct",
  "freed_bytes": 4680000000
}
```

**Response (409):** Variant is guarded (hot ready or protected). Clear the flag first.

```json
{
  "error": {
    "message": "Cannot delete: variant is guarded (hot_ready or protected). Clear flags first.",
    "type": "invalid_request_error",
    "param": null,
    "code": null
  },
  "hot_ready": true,
  "protected": false
}
```

**Response (404):** Model or variant not found.

#### `POST /api/models/:name/variants/:variant/hot-ready`

Enable hot ready for a variant.

**Response (200):** `{"status": "hot_ready_set", "model": "...", "variant": "..."}`

**Response (404):** Variant not found.

#### `DELETE /api/models/:name/variants/:variant/hot-ready`

Disable hot ready for a variant.

**Response (200):** `{"status": "hot_ready_cleared", "model": "...", "variant": "..."}`

#### `POST /api/models/:name/variants/:variant/protected`

Enable protection for a variant.

**Response (200):** `{"status": "protected_set", "model": "...", "variant": "..."}`

**Response (404):** Variant not found.

#### `DELETE /api/models/:name/variants/:variant/protected`

Disable protection for a variant.

**Response (200):** `{"status": "protected_cleared", "model": "...", "variant": "..."}`

#### `GET /api/storage/cleanup/preview`

Preview what automated cleanup would delete without actually deleting anything.

**Response:**

```json
{
  "candidate_count": 2,
  "total_reclaimable_bytes": 12500000000,
  "candidates": [
    {
      "model": "old-model",
      "variant": "Q8_0",
      "filename": "old-model-q8.gguf",
      "file_size_bytes": 8100000000,
      "last_used_at": "2024-12-01T00:00:00Z",
      "usage_count": 3
    }
  ]
}
```

#### `POST /api/storage/cleanup/run`

Execute cleanup immediately. Deletes unguarded, unloaded variants that exceed the configured max age.

Cleanup processes primary files and additional shards, projectors, and adapters, including files in variant subdirectories. Shared files remain until the last registered owner is removed. `freed_bytes` counts only actual bytes successfully removed; kept, missing, and failed removals contribute zero.

**Response:**

```json
{
  "freed_bytes": 8100000000,
  "deleted_count": 1
}
```

#### `GET /api/storage/cleanup/config`

Get the current cleanup policy.

**Response:**

```json
{
  "enabled": true,
  "max_age_hours": 720,
  "check_interval_hours": 24,
  "target_free_percent": 20.0,
  "respect_hot_ready": true,
  "respect_protected": true
}
```

#### `PUT /api/storage/cleanup/config`

Update the cleanup policy.

**Request body:** Same format as the GET response. All fields are optional — only provided fields are updated.

**Response (200):** Updated policy (same format as GET).

#### `GET /api/downloads`

List all active downloads with progress, speed, and ETA.

**Response:**

```json
{
  "downloads": [
    {
      "model": "qwen2.5-7b-instruct",
      "variant": "Q4_K_M",
      "state": "Downloading",
      "bytes_downloaded": 1250000000,
      "total_bytes": 4680000000,
      "percent_complete": 26.7,
      "speed_mbps": 85.3,
      "eta_seconds": 38
    }
  ]
}
```

---

### 3.6 Logs

#### `GET /api/logs`

Retrieve recent server log entries from the in-memory ring buffer. Useful for debugging model load failures, provider errors, and server behaviour without SSH access.

**Query parameters:**

| Parameter | Default | Description |
|-----------|---------|-------------|
| `count` | `200` | Number of log entries to return (max `1000`) |
| `level` | *(all)* | Filter by minimum level: `trace`, `debug`, `info`, `warning`, `error`, `critical` |

**Response:**

```json
{
  "logs": [
    {
      "timestamp": "2025-01-15T14:30:05.123Z",
      "epoch_ms": 1736952605123,
      "level": "info",
      "message": "Loading model qwen2.5-7b-instruct variant Q4_K_M context 4096"
    },
    {
      "timestamp": "2025-01-15T14:30:06.456Z",
      "epoch_ms": 1736952606456,
      "level": "error",
      "message": "Model load failed: insufficient VRAM"
    }
  ]
}
```

The ring buffer holds the most recent 1000 entries. Entries are returned in chronological order (oldest first). The dashboard polls this endpoint to display a live scrolling log panel.

---

### 3.7 Health, Version & Updates

#### `GET /health` (or `/v1/health`)

Health check.

**Response:** `{"status": "ok", "version": "0.2.5"}`

While local compute is held (see `mastermind_quiet`), the response also carries
`"compute_paused": {"reason": "master-mind quiet mode (perf run)", "since": 1760620000, "paused_seconds": 95}` (`since` in Unix seconds).

#### `GET /api/version`

Library version.

**Response:**

```json
{
  "version": "0.2.5+22.9149379.dirty",
  "major": 0,
  "minor": 2,
  "patch": 5,
  "build": "22.9149379.dirty",
  "buildTime": "2026-10-16T17:50:49Z",
  "llamaCppBuild": "b9204"
}
```

`build` identifies builds made after the release tag: `<commits since the tag>.<commit>`, plus `.dirty`
for uncommitted changes. It is empty for a clean build of the tag itself, so a release reports just
`0.2.5`. `version` (here and in `/health`) carries it as `+build`. `buildTime` is when the build's
identity last changed (a new commit or new uncommitted edits), so successive test builds of a dirty tree
are told apart. The classic dashboard version badge shows the build and its time, and refreshes every 15 seconds
so an open page notices a redeploy.

#### `GET /api/update`

The result of the last check for a newer `arbiterAI-server` release. The server checks
GitHub Releases of the repository compiled into it (CMake `ARBITERAI_UPDATE_REPO`, default
`caseymcc/arbiterAI`; never a runtime setting) on its own thread: at startup and then every
`updates.interval_hours` while `updates.check` is on. Requests never wait on a check, and a
check sends the last `ETag` as `If-None-Match`, so an unchanged list (304) does not count
against GitHub's unauthenticated limit of 60 requests an hour.

The latest release is the highest version among releases that are neither drafts nor
prereleases and are tagged exactly `vX.Y.Z`; other tags are ignored. A failed check (offline,
rate limit, an HTTP error, a body that is not a release list) logs one warning, sets
`last_error` and keeps the previous result.

**Response:**

```json
{
  "current": "0.1.15",
  "latest": "0.1.16",
  "update_available": true,
  "release_url": "https://github.com/caseymcc/arbiterAI/releases/tag/v0.1.16",
  "release_notes": "## What's changed\n...",
  "published_at": "2026-11-20T12:00:00Z",
  "checked_at": "2026-11-23T08:00:00Z",
  "last_error": null,
  "can_apply": false,
  "apply_blocked_reason": "the working directory (/opt/arbiterAI/bin) is inside /opt/arbiterAI/bin, which an update replaces: move it out of the install",
  "supervisor": "systemd",
  "state": "idle",
  "progress": null,
  "prev_version": "0.1.15",
  "update_error": null,
  "rollback_available": true,
  "rollback_version": "0.1.15",
  "drain_timeout_s": 60,
  "started_at": "2026-11-23T09:14:02.117Z",
  "auto": {
    "enabled": true,
    "status": "waiting for the window 02:00-04:00 (local time)",
    "next_attempt": "2026-11-24T02:00:00Z"
  }
}
```

| Field | Description |
|-------|-------------|
| `current` | The running server's version |
| `latest` | The latest release's version, `null` before the first successful check or when there is none |
| `update_available` | `latest` is newer than `current` |
| `release_url`, `release_notes`, `published_at` | The latest release's page, notes (Markdown) and publish time; `null` with `latest` |
| `checked_at` | When a check last got an answer (UTC), `null` before that |
| `last_error` | Why the last check failed, `null` when it succeeded |
| `can_apply` | The server can install the latest release itself. Only when every one of these holds: it runs from a release tarball's install (`share/arbiterAI/install.json` next to `bin/`), `updates.allow_apply` is on, the install root is writable, in a container the install root is a mount point (a volume), and neither the working directory nor a path the config names (`--config`, `model_config_paths`, `models_dir`, `override_path`, `injected_config_dir`, `logging.directory`) is inside `<root>/bin` or `<root>/share`, which an update replaces |
| `apply_blocked_reason` | The first condition of `can_apply` that fails, naming the path or config key; `null` when `can_apply` is true |
| `supervisor` | What restarts the server after a crash (and so rolls back a bad update): `"systemd"` when `ARBITERAI_SUPERVISOR=systemd` and systemd set `INVOCATION_ID`, `"docker"` when `ARBITERAI_SUPERVISOR=docker` and `/.dockerenv` or `/run/.containerenv` exists, otherwise `null`. The variable alone, copied into a shell, does not count |
| `state` | What apply or rollback is doing: `idle`, then `checking_space`, `downloading`, `verifying`, `unpacking`, `self_testing`, `installing` and `restarting` for an apply (an auto-update waits in `waiting_idle` between `self_testing` and `installing`), or `rolling_back` and `restarting` for a rollback |
| `progress` | 0–1 over the whole apply while one runs, `null` otherwise |
| `prev_version` | The version this one was updated from: during probation from `update-state.json`, after it from `update-history.json`; `null` when the running version was not installed by an update |
| `update_error` | Why the last update attempt failed (or that a new version failed to start and was rolled back), from `update-history.json`; `null` after a successful update. Separate from `last_error`, which is about the release check |
| `rollback_available` | `<root>/bin.prev` exists and nothing is running: [`POST /api/update/rollback`](#post-apiupdaterollback) can go back to it |
| `rollback_version` | The version in `bin.prev`, `null` when there is none |
| `drain_timeout_s` | `updates.drain_timeout_s`: how long an apply or rollback waits for running requests before it restarts |
| `started_at` | When this process started (UTC, to the millisecond). The restart keeps the PID, so this is what changes when the new process answers |
| `auto.enabled` | `updates.auto_apply` is on and nothing turns it off (`allow_apply`, a supervisor) |
| `auto.status` | What auto-update is doing or waiting for, e.g. `"off"`, `"off: no supervisor declared (see README)"`, `"up to date"`, `"waiting: v0.1.16 installs 24 h after it was published"`, `"waiting for the server to be idle (1 HTTP request(s) running)"`, `"skipping v0.1.16: it failed here before …"`, `"installing v0.1.16"` |
| `auto.next_attempt` | When the condition it waits for next holds (UTC), when that is known; `null` otherwise |

#### `POST /api/update/check`

Checks now, on the request's thread, whatever `updates.check` says, and returns the same
object as `GET /api/update`. It gives up after 15 seconds when GitHub does not answer.

#### `POST /api/update/apply`

Installs the latest release in place: `{"version": "0.1.16"}` (a leading `v` is accepted). Only
the current `latest` of `GET /api/update` is accepted, and only when it is newer than the running
version; there is no way to install another version. Answers `202` with the `GET /api/update`
object once the install has started on its own thread, `409` while an apply or rollback runs
(`code: update_running`), for any other version (`not_latest`) or a release without the server
tarball (`no_asset`), `403` while `can_apply` is false (`apply_blocked`, with the reason) and
`400` for a body without `version`.

The steps, each shown in `state` and `progress`:

1. at least 3× the tarball's size must be free in the install root;
2. the tarball is downloaded to `<root>/.update/`;
3. its size and SHA-256 must match the release asset's `size` and `digest`;
4. it is unpacked with `tar`, and its `share/arbiterAI/install.json` must name the version;
5. `<staged>/bin/arbiterAI-server --self-test -c <config>` runs in the server's working
   directory and must exit 0 within 2 minutes (a binary that does not load, or a version that
   rejects the current config, stops here).

A failure in any step leaves the install as it was, removes `.update/` and sets
`update_error`. A failure of the release itself (digest, archive, self-test) also adds the
version to the `failed` list in `update-history.json`, which auto-update skips; a failed
download, a full disk (also while unpacking: the archive unpacks to about 3.2x its size) or a
`tar` that cannot be started does not, and neither does a self-test ended by `SIGTERM`/`SIGINT`
(killed by it, or exited with status 130/143) while the server is stopping (under systemd's default
`KillMode=control-group` a `systemctl stop` sends SIGTERM to the self-test too).

On success the server writes `<root>/update-state.json` (`from`, `to`, the loaded models with
their variant, context, runtime options, devices and pin state, `attempt: 0`), moves `bin/` and
`share/` to `bin.prev/` and `share.prev/`, moves the new ones in, drains like a SIGTERM stop (up
to `updates.drain_timeout_s`), unloads the models and `execv`s `<root>/bin/arbiterAI-server` with
the same arguments and working directory. The process ID does not change, so systemd and
Docker do not see a restart. The new version reloads the models that were loaded and pins the
ones that were pinned.

The new version is in probation until it has served for 60 seconds or is stopped cleanly. An
apply during probation first records the running version as healthy (it is serving, and it is
what a rollback of the new update goes back to). If
it is started again before that (it crashed), it moves `bin.prev`/`share.prev` back, records
"vX failed to start, rolled back" and the version in `failed`, and `execv`s the old version.
That needs something to start it again after a crash: systemd or Docker (see `supervisor`).

#### Auto-update

With `updates.auto_apply` on, the server runs the same install as
[`POST /api/update/apply`](#post-apiupdateapply) by itself. It checks every 15 seconds, and
installs only when all of these hold:

- `updates.allow_apply` is on, and a supervisor is declared (`supervisor` is not `null`):
  without one a crash after the update would leave the server down;
- `latest` is newer than the running version and within `auto_apply_scope`;
- `latest` is not in the `failed` list of `update-history.json` (a release that failed to
  install or start, or that was rolled back by hand): it is skipped until a newer one
  appears, though the dashboard still offers it;
- `can_apply` is true and no apply or rollback is running;
- `latest` was published at least `auto_apply_delay_hours` ago;
- the local time is inside `auto_apply_window`, when one is set;
- the server has been idle for `idle_minutes`: every 15-second check in that time found no
  HTTP request open (cloud-model requests bypass the scheduler, so the drain controller's
  request count is what sees them), no scheduler job and no download. Idle is sampled, so a
  request shorter than 15 s can fall between two checks. Work that comes in while the release
  downloads and self-tests is not cut off: after staging, the install waits (`state`
  `waiting_idle`) until nothing is open, checking every second, before it swaps and drains. Still
  busy after 10 minutes, it removes the staged files and tries again an hour later.

`auto.status` says which of these it is waiting for. After an attempt that fails without
marking the release failed (a download error, a full disk), it waits an hour before the next.

#### `POST /api/update/rollback`

Goes back to the version in `bin.prev` (`rollback_version`), through the same drain and
restart. The version rolled back from is added to `failed`, so auto-update does not install it
again. If the swap back fails, the install stays as it is, `update_error` says why ("rolling
back to vX failed: ...") and nothing is added to `failed`. Answers `202`, `409` while something runs (`update_running`) or when there is no
`bin.prev` (`no_previous`), `403` while `can_apply` is false.

---

### 3.8 Dashboard

The dashboard is one WebAssembly app, written in C++ on [gweni](https://github.com/caseymcc/gweni)
(WebGL 2) and embedded in the server binary. It reads the same `/api/*` endpoints documented above;
it has no API of its own.

#### Routes

| Route | Serves |
|---|---|
| `GET /dashboard` | the app's page, on the **Overview** tab |
| `GET /dashboard/storage` | the same page, on the **Storage** tab |
| `GET /dashboard/config` | the same page, on the **Config** tab |
| `GET /dashboard/logs` | the same page, on the Overview with the **server log** open |
| `GET /dashboard/app.js`, `app.wasm`, `app.data` | the app (Emscripten's loader, the module, and the skin's fonts and images) |

Switching tabs updates the URL (history `pushState`), so reloads, bookmarks and back/forward
keep the tab. Every file is sent with its MIME type (`application/wasm` for the module), gzipped
when the request's `Accept-Encoding` allows gzip (raw otherwise), with an `ETag` (a SHA-256 of
its bytes made at build time), `Cache-Control: no-cache` and `Vary: Accept-Encoding`; a matching
`If-None-Match` gets `304 Not Modified`, so a reload transfers nothing until the server is
rebuilt.

#### What it shows

The app polls the server every 2 seconds. While the server restarts the header shows
**Disconnected** with the reason and the page keeps working; failed actions show a toast, and
questions use gweni dialogs (no browser `alert`/`confirm`/`prompt`).

When [`GET /api/update`](#get-apiupdate) reports a newer release, the header shows
`v0.1.15 → v0.1.16 available` next to the version on every tab; a click opens the release notes
(`release_url`) in a new tab. The app asks for it on its first poll and every 30 seconds after;
with no update (or a server without the check) the header shows the plain version.

Installing it (see [`POST /api/update/apply`](#post-apiupdateapply)):

- **Update to vX** next to the badge, while `can_apply` is true. It opens a dialog first that
  lists the loaded models (loaded again after the restart), the active jobs (drained for up to
  `drain_timeout_s`, then cut off) and whether a crash would be rolled back (`supervisor`).
- While `can_apply` is false, a line under the header gives `apply_blocked_reason` and the steps to
  update by hand instead of the button.
- While the install runs, the header shows its stage and progress (`state`, `progress`), and
  `/api/update` is asked for on every poll. Once the server restarts, the page reloads by
  itself: when `/api/version` reports another version, or when the restarted server answers
  `state: idle` (a rollback to the same version), because the new server serves its own
  dashboard.
- After an update, the line under the header says "Updated from vX" (`prev_version`) with a
  **Roll back to vX** button while `rollback_available`, or gives `update_error` after a failure.
- The Config tab's **Updates** card shows "Restart on crash: systemd / docker / none (no
  supervisor declared, see README)", the auto-update status (`auto.status`, `auto.next_attempt`),
  whether `allow_apply` is on (set in the file only), and the auto-update policy
  (`auto_apply`, `auto_apply_scope`, `auto_apply_delay_hours`, `auto_apply_window`,
  `idle_minutes`), saved with `PUT /api/server/config`.
- The Config tab's **Server settings** card edits the server settings that `GET /api/server/config`
  lists as `settings` (memory, downloads and storage, logging, network, paths), shows what each is running
  with, and marks the ones that apply after a restart; Save sends the changed ones with
  `PUT /api/server/config` (see Editing settings on a running server).

- **Overview** — performance (prompt/generation tokens/s, active requests, total inferences,
  model swaps), system memory and CPU, a tokens/s chart (prompt on the left axis, generation on
  the right, the last two minutes, 0 while idle), the GPUs (memory bar, unified-memory figures,
  the Vulkan heap breakdown as a tooltip, CUDA utilisation, the models on each GPU, VRAM override
  set/clear), the loaded models (load/unload/pin/unpin/lock/unlock, the per-device allocation as a tooltip),
  their parallel slots (state, job and tokens of each) and LoRA adapters (current scale of each; 0 shows as
  off), active requests with the downloads in progress, and the last ten inferences and swaps.
  An inference that speculated shows its acceptance rate in the **Accepted** column (`draft_accepted_tokens`
  of `draft_tokens`), the others `-`.
  **Checkpoints & Caches** is a read-only, fixed-height companion to Parallel Slots.
  Its default **Shared RAM snapshots — sessions + portable prefixes** summary shows
  availability/enabled state, retained size versus the runtime-wide cap, searchable entries
  and confirmed host restores (hits), using labelled binary size units. The internally scrolling
  **Slot rollback checkpoints** table shows Model, Slot, State, Count / limit and Payload
  (serialized target + draft + drafter bytes), with limits **per slot**. At most eight current
  Loaded-engine summaries appear, with explicit displayed-subset and unavailable-other-telemetry
  indications. More slots do not enlarge the card or delay LoRA Adapters and following cards.
  The cards sit beside each other only when the actual Overview viewport fits both tables,
  summaries and controls measured in the active font, including headers, margins, padding
  and scrollbar gutters; otherwise Caches stacks immediately below Slots. Stable summary width
  samples avoid counter-driven breakpoint changes. Resizing preserves valid page/table offsets,
  clamping to the final range, and telemetry-only updates preserve row controls.
  The explicit **Details** button opens a closed-by-default view with an internally scrolling
  body and reachable **Close Details** control. It preserves exact integer byte accounting,
  full runtime-lifetime counters, displayed-slot count/payload totals and separate per-slot
  resident-prefix, host-restore and checkpoint-restore events with last-success ages.
  `portable_saves` counts cumulative successful portable publications, not retained portable
  entries. Details uses the latest owned response from the existing two-second stats poll,
  including polls while closed; opening/reopening makes no additional request.
  Shared session/portable snapshots can restore into another available compatible slot in the
  matching loaded-engine generation/configuration while the source is busy or overwritten;
  source IDs indicate provenance, not ownership. Resident rollback vectors remain per slot.
  A zero shared cap disables session snapshots and portable capture; resident prompt reuse
  and rollback checkpointing can still work. Missing/null/invalid fields show **Unavailable**;
  displayed-only totals retain **Incomplete** or explicit overflow. **Never used**, not applicable,
  disabled and enabled-empty states remain distinct. Ready/unload/recreation and missing telemetry
  remove stale summaries while runtime host counters persist. Details explains **No TTL**,
  capacity/LRU, generation invalidation, checkpoint pruning, soft affinity, retained pinned retired
  entries versus searchable entries, reserved allocations and peak high-water accounting.
  Shared retention, serialized checkpoint payload and device allocations remain separate;
  overlapping resident/checkpoint reuse counts and embedded host rollback anchors are not added
  together. There are no cache controls or entry inventories. See
  [Overview diagnostics](session-cache-server.md#overview-diagnostics) and the existing
  [portable metric definitions](portable-prefix-diagnostics.md).
- **Storage** — the storage bar (used against the limit, or the free space), auto-cleanup and the
  cleanup preview, active downloads (progress, size, speed, ETA), and the model files with size,
  download and last-use dates, uses and state, coloured by age (green up to 14 days, amber up to
  30, red older or never used), Hot Ready / Protected toggles, and a delete that is disabled for
  a guarded variant and asks for confirmation. It polls only while it shows.
- **Config** — the startup models (model and variant, context size with the fit on the chosen
  devices, compute devices, API format, a local model's LoRA adapters (name, file, download URL and
  default scale, with add and remove; Save & Load writes them into the model's config with
  `PUT /api/models/config` before the startup config), and a compact **Runtime Options**
  properties editor. It shows only keys explicitly saved in that startup entry's
  `runtime_options`, including nested sampling and speculative properties; inherited model
  settings and catalog defaults do not create rows. Explicit false, zero, supported -1,
  default-equal values, empty strings and empty lists remain overrides.
  **Add property**, above the rows, searches unset registered options by label or qualified
  group/key. Select an option, edit its value and confirm **Add override**, or **Cancel**.
  A catalog default is only an editable suggestion; a null default requires a value.
  Booleans use checkboxes, string enums use searchable lists, and numbers support dragging
  and exact keyboard entry (including arbitrary valid integer reasoning budgets).
  Chat templates support multiple lines. Array editors support any number of ordered items
  with add, remove, Up and Down controls; string items preserve whitespace and delimiters.
  Invalid types, ranges and item values show an error and retain the last valid draft;
  Escape cancels a numeric gesture. **Remove override** deletes the exact key, allowing
  inheritance to resume when saved. Unknown saved properties remain visible as unsupported
  JSON and can be removed without catalog metadata),
  **Save & Load** (saves `/api/server/config`, then loads the model; the outcome is shown on the
  entry) and **Remove**, and the VRAM overrides. Property add/edit/remove operations change
  only the in-memory draft; **Save & Load** persists and applies the explicit overrides.
  Opening the tab and receiving metadata do not add defaults or overwrite these drafts.
  Missing or malformed runtime metadata and an empty catalog have explicit status messages;
  adding is disabled until usable metadata arrives. Failed auxiliary requests retry without
  refetching a successfully loaded server configuration. Returning to Config refreshes hardware
  while preserving edits.
- **Server log** — a panel under every tab: the last 200 entries of `/api/logs`, a level filter,
  **Live** (off freezes the view so lines can be selected while the server keeps logging), and
  **Copy selected** to the clipboard.

The page needs WebGL 2. Being drawn on a canvas, it has no browser find (Ctrl-F), no screen-reader
access and no free text selection (log lines are selected and copied in the log panel); text is
greyscale-antialiased.

#### Size

| File | Raw | gzip |
|---|---|---|
| `app.wasm` | 2.8 MB | 1.1 MB |
| `app.data` | 1.3 MB | 0.7 MB |
| `app.js` | 170 KB | 43 KB |
| page | 1.3 KB | 0.7 KB |

About 1.9 MB over the wire on the first load, then a `304` per file. The raw and gzipped copies
add about 6 MB to `arbiterAI-server`.

#### Building

The app lives in `src/dashboard/`, a CMake project of its own with its own vcpkg manifest (gweni
comes from the overlay port in `src/dashboard/ports/gweni`, pinned to a gweni commit, until gweni
publishes its vcpkg registry). The main build runs it twice (`cmake/webDashboard.cmake`):

- for `wasm32-emscripten`, always Release, giving the assets, which
  `cmake/embedDashboardAssets.cmake` gzips, hashes and embeds (`.incbin`) in `arbiterAI-server`;
- for `x64-linux`, giving `build/<tree>/dashboard/native/dashboard_tests`: the same panels rendered
  headless (surfaceless EGL on Mesa llvmpipe, no GPU, no server) from the JSON fixtures in
  `src/dashboard/tests/fixtures/`. `--shots <dir>` writes a PNG per tab. CI runs it after the
  build and keeps the PNGs as the `dashboard-shots` artifact.

`ARBITERAI_WEB_DASHBOARD` turns this on; it defaults to ON when `EMSDK` names an emsdk, as the
Docker image's does (emsdk 6.0.13). A build without emsdk (`-DARBITERAI_WEB_DASHBOARD=OFF`, or no
`EMSDK`) still builds the server, which then answers `/dashboard` with a short "Dashboard not
built" page; `-DARBITERAI_WEB_DASHBOARD=ON` without emsdk is a configure error.

#### Classic pages

`/dashboard/classic`, `/dashboard/classic/config` and `/dashboard/classic/storage` serve the earlier HTML
pages, for what the app does not have yet: **Add Model from Hugging Face** (on the storage page; see
[Adding models from Hugging Face](#adding-models-from-hugging-face)), the **Inference paused** banner shown
while local compute is held by `mastermind_quiet`, and the version badge with the build and its time.

Open in a browser: `http://localhost:8080/dashboard`

---

### Deploying an ONNX Runtime GenAI build

Most engines link statically, but ONNX Runtime GenAI ships as a shared library (it dlopen's its
execution providers), so `libonnxruntime-genai.so` must be present on the node or the service will not
start. `push-server.sh` handles this automatically: it checks whether the binary actually links the
library (`readelf -d`), and if so installs it to `/usr/local/lib` and runs `ldconfig` before starting
the service. A build with `ARBITERAI_ENABLE_ONNX_GENAI=OFF` pushes nothing extra.

## 4. Configuration Persistence

By default, model configs added via the injection API exist only in memory and are lost when the server restarts.

To enable persistence, pass `--override-path`:

```bash
./arbiterAI-server --override-path /data/runtime_models.json
```

When set:

- Every `POST`, `PUT`, or `DELETE` to `/api/models/config` writes runtime-injected models to the specified file.
- The file uses the standard model config format (`schema_version` + `models` array).
- Writes are atomic (temp file + rename) to prevent corruption.
- On restart, pass the override file's parent directory as a config path, or use `ModelManager`'s `localOverridePath` parameter — the file is loaded after all other configs, so runtime injections take precedence.

**Override file format:**

```json
{
  "schema_version": "1.1.0",
  "models": [
    {
      "model": "gpt-4o-mini",
      "provider": "openai",
      "ranking": 95,
      "context_window": 128000,
      "max_tokens": 16384,
      "max_input_tokens": 3072,
      "max_output_tokens": 1024
    }
  ]
}
```

---

## 5. Error Format

All error responses follow the OpenAI error format:

```json
{
  "error": {
    "message": "Descriptive error message",
    "type": "invalid_request_error",
    "param": null,
    "code": null
  }
}
```

Error types used:

| Type | Description |
|------|-------------|
| `invalid_request_error` | Malformed request, validation failure, or operation error |
| `not_found_error` | Model or resource not found |
| `server_error` | Internal server error |

HTTP status codes:

| Code | Usage |
|------|-------|
| `200` | Success |
| `201` | Created (model config added) |
| `202` | Accepted (model downloading) |
| `400` | Bad request / validation error; invalid image bytes, metadata or fixed limits use `invalid_request_error` with code `invalid_content` and param `messages` before model loading or queueing |
| `403` | Browser-origin write refused (`cross_origin_request`), or an operation is forbidden |
| `404` | Not found |
| `409` | Conflict (model already exists on POST, or variant is guarded on DELETE) |
| `411` | Transfer-Encoding or PATCH without Content-Length refused (`length_required`) |
| `413` | HTTP body exceeds `max_request_body_mb` (`request_too_large`) |
| `415` | Content-Encoding other than identity (`unsupported_content_encoding`) |
| `500` | Internal server error |
| `507` | Insufficient storage (download or load rejected) |

---

## Further Reading

- [Project Overview](project.md) — Goals, features, and supported providers
- [Developer Guide](developer.md) — Library architecture and API reference
- [Testing Guide](testing.md) — Mock provider and testing strategies
- [Development Process](development.md) — Build instructions and workflow
