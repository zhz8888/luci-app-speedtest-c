# LuCI 接口说明

本文说明 `luci-app-speedtest` 的页面行为、ubus 方法、状态修复与 ACL。

## 1. 页面与轮询

打开 `服务 → 测速`（`admin/services/speedtest`）。视图固定在整屏，测试运行时每 250 ms 轮询 `speedtest.status`，空闲时每 2 s 轮询；发起启动后的前 3 s 也按 250 ms 轮询，以覆盖 procd 启动延迟。

界面跟随 LuCI 语言。英文内置；简体中文由 `luci-i18n-speedtest-zh-cn` 软件包提供，通常随中文 LuCI 语言包一起安装。

## 2. ubus 方法

| 方法 | 参数 | 结果 |
| --- | --- | --- |
| `speedtest.status` | — | 状态对象，额外带 `installed` 字段。 |
| `speedtest.start` | `backend`（可选） | `{ ok: true, backend }` 或 `{ ok: false, error }`。 |
| `speedtest.stop` | — | `{ ok: true }`。 |
| `speedtest.backend` | `backend` | `{ ok: true, backend }`；目前只支持 `global`。 |

## 3. 状态修复

`status` 发现“阶段仍在运行但 PID 已不是 speedtestd”时，会把状态修正为 `FAILED` 并记录 `failed_phase`。只有旧快照未变化时才持久化修复，避免覆盖并发完成的最终结果。

## 4. ACL

ACL 只向登录用户授予这四个方法，以及 `speedtest` UCI 配置的读写权限。

---

# LuCI Interface Reference

This document describes the page behavior, ubus methods, stale-state repair, and ACL for `luci-app-speedtest`.

## 1. Page and Polling

Open `Services → Speed Test` (`admin/services/speedtest`). The view is fixed to the full screen. It polls `speedtest.status` every 250 ms while a test is running and every 2 s while idle. During the first 3 s after a start request it also polls every 250 ms to cover procd startup latency.

The UI follows the LuCI language. English is built in; Simplified Chinese is provided by the `luci-i18n-speedtest-zh-cn` package, which is normally installed with the Chinese LuCI language pack.

## 2. ubus Methods

| Method | Arguments | Result |
| --- | --- | --- |
| `speedtest.status` | — | State object plus an `installed` flag. |
| `speedtest.start` | `backend` (optional) | `{ ok: true, backend }` or `{ ok: false, error }`. |
| `speedtest.stop` | — | `{ ok: true }`. |
| `speedtest.backend` | `backend` | `{ ok: true, backend }`; only `global` is currently supported. |

## 3. Stale-State Repair

When `status` sees a phase that is still marked as running but whose PID is no longer `speedtestd`, it returns a repaired `FAILED` state and records `failed_phase`. The repair is persisted only when the stale snapshot has not changed, avoiding overwriting a concurrently completed final result.

## 4. ACL

The ACL grants logged-in users access to these four methods and read/write access to the `speedtest` UCI configuration.
