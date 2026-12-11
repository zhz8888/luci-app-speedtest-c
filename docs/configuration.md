# 配置与状态参考

本文记录 `speedtestd` 的命令行用法、UCI 默认配置、参数范围、退出码和状态文件格式。

## 1. 直接运行

默认控制面使用 HTTPS，因此需要启用 TLS 的本机构建或 OpenWrt 软件包：

```sh
build/speedtestd --control-url https://dlcv2.cnspeedtest.cn:8443 \
                 --state /tmp/speedtest/state.json \
                 --log /tmp/speedtest/run.log \
                 --duration 10 --threads 0 --bandwidth 500
```

OpenWrt 服务按需启动，没有开机启动动作：

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

## 2. UCI 默认配置

配置文件为 `/etc/config/speedtest`：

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

init 脚本读取这些选项并转换为命令行参数；C 进程本身不解析 UCI。

## 3. UCI 与命令行共用选项

| UCI 选项 | CLI 参数 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `backend` | `--backend` | `global` | 目前只实现 `global`。 |
| `duration` | `--duration` | `10` | 每个方向的最大测量窗口，1–120 s；传输稳定时可提前结束。 |
| `threads` | `--threads` | `0` | `0` 表示在线 CPU 核数，上限 8；显式取值 1–64，下载按该值，上传上限 16。 |
| `bandwidth` | `--bandwidth` | `500` | 传给 `dovalid` 的带宽提示，1–10000 Mbps。 |
| `fallback` | `--fallback` | `3` | 按延迟顺序尝试的候选节点数，1–10。 |
| `ping_mode` | `--ping-mode` | `http` | `http` 或 `tcp`。 |
| `province` | `--province` | 空 | 省份过滤。 |
| `city` | `--city` | 空 | 城市过滤。 |
| `operator` | `--operator` | 空 | 运营商过滤，如 `电信`、`联通`、`移动`。 |
| `keyword` | `--keyword` | 空 | 节点搜索关键字。 |
| `server` | `--server` | 空 | 指定的 CAICT `hostid`。 |
| `custom_url` | `--custom-url` | 空 | 单节点 `host:port` 或 HTTP URL。 |
| `ca_file` | `--ca-file` | `/etc/ssl/certs/ca-certificates.crt` | HTTPS 控制面校验使用的 CA 证书。 |

## 4. 仅命令行可用的选项

| 选项 | 默认值 | 说明 |
| --- | --- | --- |
| `--state PATH` | `/tmp/speedtest/state.json` | 状态文件与锁文件路径。 |
| `--log PATH` | `/tmp/speedtest/run.log` | 空值表示输出到 stderr。 |
| `--control-url URL` | `https://dlcv2.cnspeedtest.cn:8443` | 控制面基础 URL；HTTPS 需要启用 TLS 的构建。 |
| `--device ID` | 自动生成 | 覆盖自动生成的设备号；标准格式为 `TS` + 16 位大写十六进制。 |
| `--no-download` | 关闭 | 跳过下载阶段。 |
| `--no-upload` | 关闭 | 跳过上传阶段。 |
| `--verbose` | 关闭 | 输出调试日志。 |
| `-h`, `--help` | — | 显示帮助。 |
| `-V`, `--version` | — | 显示版本。 |

## 5. 常用调试参数

- `--custom-url host:port`：跳过控制面，直接测一个节点（仅 HTTP）。
- `--server <hostid>`：指定 CAICT 节点。
- `--no-download` / `--no-upload`：跳过某个方向。
- `--verbose`：调试日志；仍不会输出 token 与设备标识。

## 6. 退出码

| 退出码 | 含义 |
| --- | --- |
| `0` | 测速完成，状态写入 `DONE`。 |
| `1` | 测速失败或被取消。 |
| `2` | 命令行参数错误。 |
| `3` | 另一个实例已持有状态文件锁。 |

## 7. 状态文件

`/tmp/speedtest/state.json` 采用原子写入（先写 `*.tmp` 再 `rename()`），目录权限 `0700`，文件权限 `0600`。LuCI 视图与 ubus 网关读取同一个文件。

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

启用的阶段依次为 `IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE`；`--no-download` 与 `--no-upload` 会跳过对应阶段。任意运行阶段都可能进入 `FAILED`；取消后回到 `IDLE`。

---

# Configuration and State Reference

This document covers `speedtestd` command-line usage, default UCI configuration, parameter ranges, exit codes, and the state-file format.

## 1. Direct Execution

The default control plane uses HTTPS, so use a TLS-enabled native build or the OpenWrt package:

```sh
build/speedtestd --control-url https://dlcv2.cnspeedtest.cn:8443 \
                 --state /tmp/speedtest/state.json \
                 --log /tmp/speedtest/run.log \
                 --duration 10 --threads 0 --bandwidth 500
```

The OpenWrt service starts on demand and has no boot action:

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

## 2. Default UCI Configuration

The configuration file is `/etc/config/speedtest`:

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

The init script reads these options and converts them into command-line arguments; the C process does not parse UCI itself.

## 3. Options Shared by UCI and the Command Line

| UCI Option | CLI Flag | Default | Notes |
| --- | --- | --- | --- |
| `backend` | `--backend` | `global` | Only `global` is implemented. |
| `duration` | `--duration` | `10` | Maximum measurement window per direction, 1–120 s; a stable transfer may finish early. |
| `threads` | `--threads` | `0` | `0` uses online CPUs, capped at 8; explicit values are 1–64, used for download and capped at 16 for upload. |
| `bandwidth` | `--bandwidth` | `500` | Bandwidth hint sent to `dovalid`, 1–10000 Mbps. |
| `fallback` | `--fallback` | `3` | Candidates to try in latency order, 1–10. |
| `ping_mode` | `--ping-mode` | `http` | `http` or `tcp`. |
| `province` | `--province` | empty | Province filter. |
| `city` | `--city` | empty | City filter. |
| `operator` | `--operator` | empty | Operator filter, e.g. `电信`, `联通`, `移动`. |
| `keyword` | `--keyword` | empty | Server search keyword. |
| `server` | `--server` | empty | Specific CAICT `hostid`. |
| `custom_url` | `--custom-url` | empty | One node as `host:port` or an HTTP URL. |
| `ca_file` | `--ca-file` | `/etc/ssl/certs/ca-certificates.crt` | CA bundle for HTTPS control-plane verification. |

## 4. Command-Line-Only Options

| Option | Default | Notes |
| --- | --- | --- |
| `--state PATH` | `/tmp/speedtest/state.json` | State file and lock path. |
| `--log PATH` | `/tmp/speedtest/run.log` | Empty value logs to stderr. |
| `--control-url URL` | `https://dlcv2.cnspeedtest.cn:8443` | Control-plane base URL; HTTPS requires a TLS-enabled build. |
| `--device ID` | generated | Override the generated device identifier; canonical format is `TS` + 16 uppercase hex digits. |
| `--no-download` | off | Skip the download phase. |
| `--no-upload` | off | Skip the upload phase. |
| `--verbose` | off | Verbose logging. |
| `-h`, `--help` | — | Show help. |
| `-V`, `--version` | — | Show the version. |

## 5. Common Debugging Flags

- `--custom-url host:port` — skip the control plane and measure one node (HTTP only).
- `--server <hostid>` — select a specific CAICT server.
- `--no-download` / `--no-upload` — skip one direction.
- `--verbose` — debug logging; tokens and device identifiers are still omitted.

## 6. Exit Codes

| Code | Meaning |
| --- | --- |
| `0` | Measurement completed and `DONE` was written. |
| `1` | Measurement failed or was cancelled. |
| `2` | Invalid command-line arguments. |
| `3` | Another instance already holds the state-file lock. |

## 7. State File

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

Enabled phases run as `IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE`; `--no-download` and `--no-upload` skip their corresponding phases. Any running phase can enter `FAILED`; cancellation returns to `IDLE`.
