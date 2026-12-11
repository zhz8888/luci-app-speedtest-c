# speedtestd

A CAICT (Global Speed Test) measurement backend and LuCI application for OpenWrt, written in C11.

English | [简体中文](README.zh-CN.md)

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

> **Status: pre-release (0.1.0).** The implementation is covered by unit and mock end-to-end tests, but it has not been validated against production CAICT nodes or on physical routers. Treat it as experimental until the roadmap items below are closed.

## Contents

- [Overview](#overview)
- [Features](#features)
- [Architecture](#architecture)
- [Requirements](#requirements)
- [Quick start](#quick-start)
- [Local build and test](#local-build-and-test)
- [Usage](#usage)
- [LuCI interface](#luci-interface)
- [Configuration](#configuration)
- [State file](#state-file)
- [Repository layout](#repository-layout)
- [Design notes](#design-notes)
- [Testing and CI](#testing-and-ci)
- [Limitations and roadmap](#limitations-and-roadmap)
- [Compatibility](#compatibility)
- [Documentation](#documentation)
- [Contributing](#contributing)
- [Security](#security)
- [License](#license)

## Overview

`speedtestd` is a from-scratch C11 rewrite of the CAICT measurement backend, based on the reference Go implementation. It discovers servers through the CAICT control plane, issues a `dovalid` session, measures latency, download throughput, and confirmed upload throughput, and publishes the result through a state file consumed by LuCI.

The C implementation is aimed at OpenWrt deployments where the Go binary is too large or the available Go toolchain is too old. It has no Go runtime dependency and keeps a small dependency footprint: libc, pthread, and mbedTLS.

The repository ships two OpenWrt packages and can be used as a single feed:

- `speedtestd` — the C11 measurement process, procd init script, UCI defaults, and OpenWrt package.
- `luci-app-speedtest` — the full-screen LuCI gauge, rpcd ucode gateway, menu entry, ACL, and translations.

## Features

- Control-plane discovery with `getIpLocSP.php` / `mobilematch_many.php` and mirror failover.
- CAICT token calculation and full `dovalid` issue/release lifecycle.
- HTTP and TCP latency probing (10 probes, 200 ms apart).
- Multi-threaded download with raw-body byte accounting and 1 s peak stats.
- Adaptive multipart upload: 4 KiB–4 MiB payloads, confirmed-byte accounting, and adaptive worker count.
- 250 ms state sampling, Welford 5 s window plus EWMA, and atomic state-file replacement.
- `SIGINT` / `SIGTERM` cancellation that stops workers, releases the session, and returns the state to `IDLE`.
- One-shot procd lifecycle with a single instance per state file (`flock`).
- `rpcd-mod-ucode` gateway exposing `speedtest.status`, `start`, `stop`, and `backend`.
- Full-screen LuCI gauge with live rates, latency, jitter, progress, and backend selection.
- mbedTLS with mandatory certificate and hostname verification plus SNI.
- English and Simplified Chinese UI.

## Architecture

```text
┌──────────────────────────────┐
│ Browser: LuCI view           │  overview.js + speedtest.css
│ 250 ms busy / 2 s idle poll  │
└───────────────┬──────────────┘
                │ ubus JSON-RPC
┌───────────────▼──────────────┐
│ rpcd ucode plugin            │  speedtest.status/start/stop/backend
│ /usr/share/rpcd/ucode/       │  UCI, /proc checks, init calls
└───────────────┬──────────────┘
                │ /etc/init.d/speedtest
┌───────────────▼──────────────┐
│ procd                        │  one-shot instance
└───────────────┬──────────────┘
                │ exec
┌───────────────▼──────────────┐
│ speedtestd (C11)             │  control plane / session / transfer
│ /tmp/speedtest/state.json    │  250 ms sampling, atomic writes
└──────────────────────────────┘
```

A test has a clear start and end, so the backend runs as a one-shot process managed by procd instead of a resident daemon. The C process does not implement ubus; the ucode plugin is the gateway. State and logs stay under `/tmp`, so measurements avoid flash wear.

See [`docs/architecture.md`](docs/architecture.md) for the module map, thread model, state machine, and security boundaries (document currently in Chinese).

## Requirements

Runtime, on OpenWrt:

- OpenWrt 23.05 or 24.10 with the LuCI feed available.
- `luci-base`, `rpcd-mod-ucode`, `libmbedtls`, and `ca-bundle`.
- `speedtestd` for the backend and `luci-app-speedtest` for the UI.

Local build and tests:

- A C11 compiler (`gcc` or `clang`), pthread, GNU make, and Python 3.
- mbedTLS development headers for TLS builds (`libmbedtls-dev` on Debian/Ubuntu).
- Linux or WSL on Windows; the Makefile and test scripts assume a POSIX shell.

## Quick start

Build the packages from an OpenWrt source tree or SDK:

```sh
# From the OpenWrt tree, add this repository as a local feed.
echo "src-link speedtest-c /path/to/luci-app-speedtest-c" >> feeds.conf
./scripts/feeds update luci
./scripts/feeds update speedtest-c
./scripts/feeds install -a -p speedtest-c

make menuconfig
#   Network -> speedtestd
#   LuCI -> Applications -> luci-app-speedtest

make package/feeds/speedtest-c/speedtestd/compile V=s
make package/feeds/speedtest-c/luci/compile V=s
```

Package dependencies:

- `speedtestd`: `+libmbedtls +ca-bundle`.
- `luci-app-speedtest`: `+luci-base +rpcd-mod-ucode +speedtestd`.

`luci-app-speedtest` uses `luci.mk`, so the LuCI feed must be updated and installed first.

Release assets published from a `v*.*.*` tag contain x86_64 packages for OpenWrt 23.05.5 and 24.10.0; each zip includes a `SHA256SUMS` file.

## Local build and test

The native build does not require OpenWrt:

```sh
make -f Makefile.dev            # build/speedtestd without TLS
make -f Makefile.dev TLS=1      # requires mbedTLS development headers
make -f Makefile.dev test       # unit tests
make -f Makefile.dev integration# mock-node end-to-end suite
make -f Makefile.dev test-all   # unit + end-to-end
make -f Makefile.dev asan       # ASan + UBSan build and unit tests
make -f Makefile.dev size       # stripped-size gate (<= 300 KB)
```

The integration suite starts a local mock control plane and node; it needs Python 3 but no network access.

## Usage

Run the backend directly:

```sh
speedtestd --control-url https://dlcv2.cnspeedtest.cn:8443 \
           --state /tmp/speedtest/state.json \
           --log /tmp/speedtest/run.log \
           --duration 10 --threads 0 --bandwidth 500
```

UCI configuration (`/etc/config/speedtest`):

```uci
config settings 'settings'
	option backend 'global'
	option duration '10'
	option threads '0'
	option bandwidth '500'
	option fallback '3'
	option ping_mode 'http'
	option province ''
	option city ''
	option operator ''
	option keyword ''
	option server ''
	option custom_url ''
	option ca_file '/etc/ssl/certs/ca-certificates.crt'
```

Start and stop the service:

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

Common debugging flags:

- `--custom-url host:port` — skip the control plane and measure one node (HTTP only).
- `--server <hostid>` — select a specific CAICT server.
- `--no-download` / `--no-upload` — skip one direction.
- `--verbose` — debug logging; tokens and device identifiers are still omitted.

Exit codes:

| Code | Meaning |
| --- | --- |
| `0` | Measurement completed and `DONE` was written. |
| `1` | Measurement failed or was cancelled. |
| `2` | Invalid command-line arguments. |
| `3` | Another instance already holds the state-file lock. |

## LuCI interface

Open `Services → Speed Test` (`admin/services/speedtest`). The view is self-contained and fixed to the full screen. It polls `speedtest.status` every 250 ms while a test is running and every 2 s while idle, shows the live gauge and progress, and offers a backend sheet.

The UI follows the LuCI language. English is built in; Simplified Chinese comes from the `luci-i18n-speedtest-zh-cn` package, which is normally installed together with the Chinese LuCI language pack.

ubus methods:

| Method | Arguments | Result |
| --- | --- | --- |
| `speedtest.status` | — | State object plus an `installed` flag. |
| `speedtest.start` | `backend` (optional) | `{ ok: true }` or `{ ok: false, error }`. |
| `speedtest.stop` | — | `{ ok: true }`. |
| `speedtest.backend` | `backend` | `{ ok: true }`; only `global` is available. |

When `status` sees a running phase whose PID is no longer `speedtestd`, it returns a repaired `FAILED` status and records `failed_phase`. It persists the repair only when the stale snapshot is unchanged, so a concurrent final result is preserved.

The ACL grants logged-in users these four methods and read/write access to the `speedtest` UCI configuration.

## Configuration

Options shared by UCI and the command line:

| UCI option | CLI flag | Default | Notes |
| --- | --- | --- | --- |
| `backend` | `--backend` | `global` | Only `global` is implemented. |
| `duration` | `--duration` | `10` | Measurement window per direction, in seconds. |
| `threads` | `--threads` | `0` | `0` = auto: CPU count, capped at 8 for download and 16 for upload. |
| `bandwidth` | `--bandwidth` | `500` | Bandwidth hint sent to `dovalid`, in Mbps. |
| `fallback` | `--fallback` | `3` | Number of candidates to try in latency order. |
| `ping_mode` | `--ping-mode` | `http` | `http` or `tcp`. |
| `province` | `--province` | empty | Province filter. |
| `city` | `--city` | empty | City filter. |
| `operator` | `--operator` | empty | Operator filter, e.g. `电信`, `联通`, `移动`. |
| `keyword` | `--keyword` | empty | Server search keyword. |
| `server` | `--server` | empty | Specific CAICT `hostid`. |
| `custom_url` | `--custom-url` | empty | One node as `host:port` or URL; HTTP only. |
| `ca_file` | `--ca-file` | `/etc/ssl/certs/ca-certificates.crt` | CA bundle for TLS verification. |

Command-line-only options:

| Option | Default | Notes |
| --- | --- | --- |
| `--state PATH` | `/tmp/speedtest/state.json` | State file and lock path. |
| `--log PATH` | `/tmp/speedtest/run.log` | Empty value logs to stderr. |
| `--control-url URL` | CAICT `dlcv2` endpoint | Control-plane base URL. |
| `--device ID` | generated | Fixed device identifier (`TS` + 16 hex digits). |
| `--no-download` | off | Skip the download phase. |
| `--no-upload` | off | Skip the upload phase. |
| `--verbose` | off | Verbose logging. |
| `-h`, `--help` | — | Show help. |
| `-V`, `--version` | — | Show the version. |

## State file

`/tmp/speedtest/state.json` is written atomically (`*.tmp` then `rename()`), with a `0700` directory and a `0600` file. The LuCI view and the ubus gateway read the same file.

```json
{
  "schema": 1,
  "pid": 1234,
  "phase": "DOWNLOAD",
  "backend": "global",
  "started_at": 1730000000,
  "updated_at": 1730000003,
  "isp": "中国电信",
  "ip": "1.2.3.4",
  "sponsor": "电信",
  "server": "北京",
  "ping_ms": 12.3,
  "jitter_ms": 2.1,
  "download_mbps": 123.45,
  "upload_mbps": 0,
  "current_mbps": 125.6,
  "progress": 0.42,
  "error": null,
  "failed_phase": null
}
```

Phases: `IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE`. Any running phase can enter `FAILED`; cancellation returns to `IDLE`.

## Repository layout

```text
speedtestd/            C11 backend, procd script, UCI defaults, OpenWrt Makefile
luci/                  LuCI view, CSS, menu, ACL, rpcd ucode plugin, translations
tests/                 Unit tests, mock node, integration suite, LuCI harness
docs/                  Protocol, architecture, and testing documents
Makefile.dev           Native build and test entry point
.github/workflows/     CI and tag-driven release builds
```

## Design notes

- Self-contained HTTP/1.1, JSON, and MD5 implementations; no libcurl or json-c dependency.
- One-shot process plus procd; the C side does not implement ubus.
- TLS is always verified (`VERIFY_REQUIRED`) with SNI. There is no insecure mode, and a missing CA fails at startup.
- A 403 during download or upload fails fast instead of waiting for the measurement window to expire.
- Upload throughput counts only payloads acknowledged with a 2xx response, matching the Go `Confirmed` semantics.
- Logs omit tokens, device identifiers, and full query strings; state and logs live under `/tmp`.
- One instance per state file, enforced with a non-blocking `flock`.
- The stripped binary must stay within a 300 KB budget.

## Testing and CI

Native checks:

```sh
make -f Makefile.dev test          # MD5, token, URL, JSON, Welford, state, HTTP cancellation
make -f Makefile.dev integration   # complete run, chunked, custom URL, cancel, busy, reject, upload failures, lock setup
node --test tests/luci/*.test.cjs   # LuCI stop button and rpcd gateway regressions
make -f Makefile.dev asan          # ASan + UBSan unit tests
```

CI runs on every push, pull request, and manual dispatch:

| Job | Contents |
| --- | --- |
| `native` | JS/JSON/shell/Python static checks, LuCI/rpcd regression tests, `-Werror` build, unit tests, end-to-end tests, size gate. |
| `sanitizers` | ASan + UBSan build, unit tests, end-to-end tests with `detect_leaks=1`. |
| `tls` | Installs `libmbedtls-dev`, builds with `TLS=1`, runs unit and end-to-end tests. |
| `openwrt` | Builds both packages with the 23.05.5 and 24.10.0 x86_64 SDKs and uploads ipk/apk artifacts. |

The `openwrt` job depends on `native`. It downloads the SDK and LuCI feed, so a first run usually takes 10–30 minutes.

Test coverage and known gaps are documented in [`docs/testing.md`](docs/testing.md) (document currently in Chinese).

## Limitations and roadmap

- No accuracy comparison against production CAICT nodes, no physical-router validation, and no 24-hour soak test yet.
- No ICMP latency probing; only HTTP and TCP are available.
- No speedtest.net / Ookla backend; `backend=speedtest` is rejected.
- No built-in 722-node table; discovery requires a reachable control plane.
- No IPv6 preference, source-address binding, proxy support, or concurrent multi-server measurement.
- No history database, charts, or scheduled tests.
- The LuCI view and state format target the current 0.1 schema.

## Compatibility

- CI builds OpenWrt 23.05.5 and 24.10.0 for x86_64; other OpenWrt releases and architectures have not been validated.
- The backend targets Linux/musl with C11 atomics and pthreads.
- The UI is a LuCI JavaScript view and requires `rpcd-mod-ucode`; it does not use the legacy Lua CBI runtime.

## Documentation

- [`docs/protocol.md`](docs/protocol.md) — control plane, token, session, transfer, and error mapping (Chinese).
- [`docs/architecture.md`](docs/architecture.md) — module responsibilities, threads, state machine, and security (Chinese).
- [`docs/testing.md`](docs/testing.md) — unit, integration, harness, and CI coverage (Chinese).
- `speedtestd --help` — complete command-line reference.

## Contributing

Issues and pull requests are welcome. Keep a change focused, and run the checks that cover it before submitting:

```sh
make -f Makefile.dev test-all
node --check luci/htdocs/luci-static/resources/view/speedtest/overview.js
msgfmt --check luci/po/zh_Hans/luci-app-speedtest.po
```

When behavior or protocol handling changes, update the matching document under `docs/`. Do not commit build outputs, logs, or generated packages.

## Security

- TLS connections use `VERIFY_REQUIRED` and SNI; the CA defaults to `/etc/ssl/certs/ca-certificates.crt`.
- Tokens, device identifiers, and full `dovalid` query strings are never written to logs.
- The state directory is `0700`, the state file is `0600`, and the file is replaced atomically.
- The rpcd plugin exposes only the four `speedtest.*` methods, and the ACL limits them to logged-in users.
- Please do not include tokens, device identifiers, or captured session URLs in public issue reports. Report security-sensitive findings to the maintainer privately.

## License

MIT. See [`LICENSE`](LICENSE).
