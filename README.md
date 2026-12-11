# luci-app-speedtest-c

A CAICT (Global Speed Test) measurement backend and LuCI application for OpenWrt, written in C11.

English | [简体中文](README.zh-CN.md)

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Release version](https://img.shields.io/github/v/release/zhz8888/luci-app-speedtest-c?include_prereleases&label=release)](https://github.com/zhz8888/luci-app-speedtest-c/releases)
[![CI status](https://github.com/zhz8888/luci-app-speedtest-c/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/zhz8888/luci-app-speedtest-c/actions/workflows/ci.yml)

> **Status: pre-release (0.1.0).** Native unit tests, mock end-to-end tests, LuCI regressions, sanitizers, and the mbedTLS build pass in CI. OpenWrt SDK package builds are currently blocked in CI before compilation; production CAICT accuracy comparisons and physical-router validation are also pending.

## Overview

`speedtestd` is a from-scratch C11 rewrite of the CAICT measurement backend, based on the reference Go implementation. It discovers servers through the CAICT control plane, issues a `dovalid` session, measures latency, download throughput, and confirmed upload throughput, and publishes the result through a state file consumed by LuCI.

The C implementation targets OpenWrt deployments where the Go binary is too large or the available Go toolchain is too old. It has no Go runtime dependency and keeps a small dependency footprint: libc, pthread, and mbedTLS.

The repository ships two OpenWrt packages and can be used as a single feed:

- `speedtestd` — the C11 measurement process, procd init script, UCI defaults, and OpenWrt package.
- `luci-app-speedtest` — the full-screen LuCI gauge, rpcd ucode gateway, menu entry, ACL, and translations.

The UI reaches the one-shot backend through ubus, rpcd ucode, and procd. State is exchanged through `/tmp/speedtest/state.json`; see [`docs/architecture.md`](docs/architecture.md) for details.

## Features

- CAICT control-plane discovery with mirror failover.
- HTTP/TCP latency probing, multi-threaded download, and adaptive confirmed upload.
- One-shot procd lifecycle with cancellation and a single-instance lock.
- Full-screen LuCI dashboard with live rates, latency, jitter, progress, and a backend panel.
- Mandatory certificate verification for the HTTPS control plane, English UI, and Simplified Chinese translations.

## Requirements

Runtime, on OpenWrt:

- OpenWrt 23.05 or 24.10 with the LuCI feed available; CI targets 23.05.5 and 24.10.0 on x86_64.
- `luci-base`, `rpcd-mod-ucode`, `libmbedtls`, and `ca-bundle`.
- `speedtestd` for the backend and `luci-app-speedtest` for the UI.

Local build and test dependencies are documented in [`docs/development.md`](docs/development.md).

## Quick start

Build the packages from an OpenWrt source tree:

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

Install the generated `speedtestd` and `luci-app-speedtest` packages with the package manager for your OpenWrt release.

`luci-app-speedtest` uses `luci.mk`, so the LuCI feed must be updated and installed first. SDK builds, native builds, tests, and release packaging are covered in [`docs/development.md`](docs/development.md).

## Usage

Open `Services → Speed Test` (`admin/services/speedtest`) in LuCI, or control the service directly:

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

The init script has no boot action; tests start on demand. A direct CLI run uses the default HTTPS control plane, so it requires a TLS-enabled build or the OpenWrt package:

```sh
speedtestd --duration 10 --threads 0 --bandwidth 500
```

See [`docs/configuration.md`](docs/configuration.md) for UCI options, CLI flags, exit codes, and the state-file format, and [`docs/luci.md`](docs/luci.md) for ubus methods and ACL details.

## Limitations and roadmap

- OpenWrt SDK package builds and release assets are not yet verified.
- No production CAICT accuracy comparison, physical-router validation, or 24-hour soak test yet.
- Control-plane HTTPS uses mandatory certificate verification, but node session and measurement traffic use plain HTTP.
- No ICMP probing, speedtest.net / Ookla backend, or built-in node table.
- No IPv6 preference, source-address binding, proxy support, or concurrent multi-server measurement.
- No history database, charts, or scheduled tests.

## Compatibility

- CI targets OpenWrt 23.05.5 and 24.10.0 for x86_64; other releases and architectures are unvalidated.
- The backend targets Linux/musl with C11 atomics and pthreads.
- The UI requires `rpcd-mod-ucode` and does not use the legacy Lua CBI runtime.

## Documentation

All documents below are bilingual, with Chinese first and English second.

- [`docs/protocol.md`](docs/protocol.md) — control plane, token, session, transfer, and error mapping.
- [`docs/architecture.md`](docs/architecture.md) — modules, threads, state machine, and security.
- [`docs/configuration.md`](docs/configuration.md) — UCI/CLI options, exit codes, and state format.
- [`docs/luci.md`](docs/luci.md) — LuCI page, ubus methods, and ACL.
- [`docs/testing.md`](docs/testing.md) — unit, integration, harness, and CI coverage.
- [`docs/development.md`](docs/development.md) — local/SDK builds, CI, releases, and contributing.
- `speedtestd --help` — complete command-line reference.

## License

MIT. See [`LICENSE`](LICENSE).
