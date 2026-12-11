# speedtestd

面向 OpenWrt 的 CAICT（全球网测）测速后端与 LuCI 应用，使用 C11 实现。

[English](README.md) | 简体中文

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

> **状态：预发布（0.1.0）。** 当前实现已通过单元测试与 mock 端到端测试，但尚未对 CAICT 生产节点做精度对比，也尚未在真机上验收。在下列路线图完成前，请按实验性软件对待。

## 目录

- [概述](#概述)
- [功能](#功能)
- [架构](#架构)
- [环境要求](#环境要求)
- [快速开始](#快速开始)
- [本机构建与测试](#本机构建与测试)
- [使用](#使用)
- [LuCI 界面](#luci-界面)
- [配置](#配置)
- [状态文件](#状态文件)
- [仓库结构](#仓库结构)
- [设计说明](#设计说明)
- [测试与 CI](#测试与-ci)
- [限制与路线图](#限制与路线图)
- [兼容性](#兼容性)
- [文档](#文档)
- [贡献](#贡献)
- [安全](#安全)
- [许可证](#许可证)

## 概述

`speedtestd` 是参考 Go 实现从零重写的 C11 CAICT 测速后端。它通过 CAICT 控制面发现节点、签发 `dovalid` 会话，测量延迟、下载速率与“已确认”的上传速率，并把结果写入 LuCI 读取的状态文件。

C 版本面向 OpenWrt：Go 二进制体积偏大，或系统自带的 Go 工具链过旧时，可以改用本实现。它不依赖 Go 运行时，依赖面也很小：libc、pthread 与 mbedTLS。

仓库包含两个 OpenWrt 软件包，可整体作为单个 feed 使用：

- `speedtestd`：C11 测速进程、procd 脚本、UCI 默认配置与 OpenWrt 软件包。
- `luci-app-speedtest`：全屏 LuCI 表盘、rpcd ucode 网关、菜单、ACL 与翻译。

## 功能

- 控制面 `getIpLocSP.php` / `mobilematch_many.php` 发现节点，支持镜像故障转移。
- CAICT token 计算与完整的 `dovalid` 签发/释放流程。
- HTTP 与 TCP 两种延迟探测（10 次，间隔 200 ms）。
- 多线程下载，按原始正文字节计数，并统计 1 s 峰值。
- 自适应 multipart 上传：载荷 4 KiB–4 MiB，只统计 2xx 确认字节，worker 数自适应。
- 250 ms 状态采样，Welford 5 s 窗口 + EWMA，状态文件原子替换。
- `SIGINT` / `SIGTERM` 取消：停止 worker、释放会话，状态回到 `IDLE`。
- procd 一次性生命周期，同一状态文件只允许一个实例（`flock`）。
- `rpcd-mod-ucode` 网关，暴露 `speedtest.status`、`start`、`stop`、`backend`。
- 全屏 LuCI 表盘，实时显示速率、延迟、抖动、进度与后端选择。
- mbedTLS 强制证书与主机名校验，并提供 SNI。
- 中英文界面（简体中文由语言包提供）。

## 架构

```text
┌──────────────────────────────┐
│ 浏览器：LuCI 视图             │  overview.js + speedtest.css
│ 运行 250 ms / 空闲 2 s 轮询   │
└───────────────┬──────────────┘
                │ ubus JSON-RPC
┌───────────────▼──────────────┐
│ rpcd ucode 插件               │  speedtest.status/start/stop/backend
│ /usr/share/rpcd/ucode/        │  读写 UCI、检查 /proc、调用 init
└───────────────┬──────────────┘
                │ /etc/init.d/speedtest
┌───────────────▼──────────────┐
│ procd                        │  一次性实例
└───────────────┬──────────────┘
                │ exec
┌───────────────▼──────────────┐
│ speedtestd（C11）             │  控制面 / 会话 / 传输 / 状态
│ /tmp/speedtest/state.json    │  250 ms 采样，原子写入
└──────────────────────────────┘
```

测速有明确的起止，因此后端作为 procd 管理的一次性进程运行，而不是常驻 daemon。C 进程不实现 ubus，由 ucode 插件做网关。状态与日志都放在 `/tmp`，避免写入 flash。

模块划分、线程模型、状态机与安全边界见 [`docs/architecture.md`](docs/architecture.md)。

## 环境要求

OpenWrt 运行时：

- OpenWrt 23.05 或 24.10，并已配置 LuCI feed。
- `luci-base`、`rpcd-mod-ucode`、`libmbedtls` 与 `ca-bundle`。
- 后端为 `speedtestd`，界面为 `luci-app-speedtest`。

本机构建与测试：

- C11 编译器（`gcc` 或 `clang`）、pthread、GNU make 与 Python 3。
- TLS 构建需要 mbedTLS 开发头文件（Debian/Ubuntu 上为 `libmbedtls-dev`）。
- Linux 或 Windows 上的 WSL；Makefile 与测试脚本按 POSIX shell 编写。

## 快速开始

在 OpenWrt 源码树或 SDK 中构建软件包：

```sh
# 在 OpenWrt 源码树中，把本仓库添加为本地 feed。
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

软件包依赖：

- `speedtestd`：`+libmbedtls +ca-bundle`。
- `luci-app-speedtest`：`+luci-base +rpcd-mod-ucode +speedtestd`。

`luci-app-speedtest` 使用 `luci.mk`，需要先更新并安装 LuCI feed。

从 `v*.*.*` tag 发布 Release 时，会附带 OpenWrt 23.05.5 与 24.10.0 的 x86_64 预编译包，每个 zip 内含 `SHA256SUMS`。

## 本机构建与测试

本机构建不依赖 OpenWrt：

```sh
make -f Makefile.dev            # 构建 build/speedtestd，不启用 TLS
make -f Makefile.dev TLS=1      # 需要 mbedTLS 开发头文件
make -f Makefile.dev test       # 单元测试
make -f Makefile.dev integration# mock 节点端到端测试
make -f Makefile.dev test-all   # 单元 + 端到端
make -f Makefile.dev asan       # ASan + UBSan 构建并跑单元测试
make -f Makefile.dev size       # 去符号后的体积门禁（≤ 300 KB）
```

端到端测试会在本地启动 mock 控制面与节点，只需要 Python 3，不需要外网。

## 使用

直接运行后端：

```sh
speedtestd --control-url https://dlcv2.cnspeedtest.cn:8443 \
           --state /tmp/speedtest/state.json \
           --log /tmp/speedtest/run.log \
           --duration 10 --threads 0 --bandwidth 500
```

UCI 配置（`/etc/config/speedtest`）：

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

启动与停止服务：

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

常用调试参数：

- `--custom-url host:port`：跳过控制面，直接测一个节点（仅 HTTP）。
- `--server <hostid>`：指定 CAICT 节点。
- `--no-download` / `--no-upload`：跳过某个方向。
- `--verbose`：调试日志；仍不会输出 token 与设备标识。

退出码：

| 退出码 | 含义 |
| --- | --- |
| `0` | 测速完成，状态写入 `DONE`。 |
| `1` | 测速失败或被取消。 |
| `2` | 命令行参数错误。 |
| `3` | 另一个实例已持有状态文件锁。 |

## LuCI 界面

打开 `服务 → 测速`（`admin/services/speedtest`）。视图固定在整屏，测试运行时每 250 ms 轮询 `speedtest.status`，空闲时每 2 s 轮询；页面实时显示表盘与进度，并提供后端切换面板。

界面跟随 LuCI 语言。英文内置；简体中文由 `luci-i18n-speedtest-zh-cn` 软件包提供，通常随中文 LuCI 语言包一起安装。

ubus 方法：

| 方法 | 参数 | 结果 |
| --- | --- | --- |
| `speedtest.status` | — | 状态对象，额外带 `installed` 字段。 |
| `speedtest.start` | `backend`（可选） | `{ ok: true }` 或 `{ ok: false, error }`。 |
| `speedtest.stop` | — | `{ ok: true }`。 |
| `speedtest.backend` | `backend` | `{ ok: true }`；目前只支持 `global`。 |

`status` 发现“阶段仍在运行但 PID 已不是 speedtestd”时，会把状态修正为 `FAILED` 并记录 `failed_phase`。

ACL 只向登录用户授予这四个方法，以及 `speedtest` UCI 配置的读写权限。

## 配置

UCI 与命令行共用的选项：

| UCI 选项 | CLI 参数 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `backend` | `--backend` | `global` | 目前只实现 `global`。 |
| `duration` | `--duration` | `10` | 每个方向的测量窗口，单位秒。 |
| `threads` | `--threads` | `0` | `0` 表示自动：按 CPU 核数，下载上限 8，上传上限 16。 |
| `bandwidth` | `--bandwidth` | `500` | 传给 `dovalid` 的带宽提示，单位 Mbps。 |
| `fallback` | `--fallback` | `3` | 按延迟顺序尝试的候选节点数。 |
| `ping_mode` | `--ping-mode` | `http` | `http` 或 `tcp`。 |
| `province` | `--province` | 空 | 省份过滤。 |
| `city` | `--city` | 空 | 城市过滤。 |
| `operator` | `--operator` | 空 | 运营商过滤，如 `电信`、`联通`、`移动`。 |
| `keyword` | `--keyword` | 空 | 节点搜索关键字。 |
| `server` | `--server` | 空 | 指定的 CAICT `hostid`。 |
| `custom_url` | `--custom-url` | 空 | 单节点 `host:port` 或 URL；仅 HTTP。 |
| `ca_file` | `--ca-file` | `/etc/ssl/certs/ca-certificates.crt` | TLS 校验使用的 CA 证书。 |

仅命令行可用的选项：

| 选项 | 默认值 | 说明 |
| --- | --- | --- |
| `--state PATH` | `/tmp/speedtest/state.json` | 状态文件与锁文件路径。 |
| `--log PATH` | `/tmp/speedtest/run.log` | 空值表示输出到 stderr。 |
| `--control-url URL` | CAICT `dlcv2` 地址 | 控制面基础 URL。 |
| `--device ID` | 自动生成 | 固定设备号（`TS` + 16 位十六进制）。 |
| `--no-download` | 关闭 | 跳过下载阶段。 |
| `--no-upload` | 关闭 | 跳过上传阶段。 |
| `--verbose` | 关闭 | 输出调试日志。 |
| `-h`, `--help` | — | 显示帮助。 |
| `-V`, `--version` | — | 显示版本。 |

## 状态文件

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

阶段：`IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE`。任意运行阶段都可能进入 `FAILED`；取消后回到 `IDLE`。

## 仓库结构

```text
speedtestd/            C11 后端、procd 脚本、UCI 默认配置、OpenWrt Makefile
luci/                  LuCI 视图、CSS、菜单、ACL、rpcd ucode 插件、翻译
tests/                 单元测试、mock 节点、端到端测试、LuCI 渲染 harness
docs/                  协议、架构与测试文档
Makefile.dev           本机构建与测试入口
.github/workflows/     CI 与 tag 驱动的 Release 构建
```

## 设计说明

- 自写 HTTP/1.1、JSON 与 MD5，不引入 libcurl 或 json-c。
- 一次性进程 + procd；C 侧不实现 ubus。
- TLS 始终校验（`VERIFY_REQUIRED`）并使用 SNI；没有不安全模式，CA 缺失时启动失败。
- 下载或上传遇到 403 时快速失败，不再等待测量窗口结束。
- 上传只统计收到 2xx 确认的载荷，与 Go 的 `Confirmed` 语义一致。
- 日志不输出 token、设备标识与完整查询串；状态与日志都在 `/tmp`。
- 同一状态文件只允许一个实例，使用非阻塞 `flock` 保证。
- 去符号后的二进制必须控制在 300 KB 以内。

## 测试与 CI

本机检查：

```sh
make -f Makefile.dev test          # MD5、token、URL、JSON、Welford、状态文件
make -f Makefile.dev integration   # 完整测速、chunked、custom URL、取消、busy、拒绝
make -f Makefile.dev asan          # ASan + UBSan 单元测试
```

CI 在每次 push、PR 与手动触发时运行：

| Job | 内容 |
| --- | --- |
| `native` | JS/JSON/shell/Python 静态检查、`-Werror` 构建、单元测试、端到端测试、体积门禁。 |
| `sanitizers` | ASan + UBSan 构建、单元测试、带 `detect_leaks=1` 的端到端测试。 |
| `tls` | 安装 `libmbedtls-dev`，以 `TLS=1` 构建并运行单元与端到端测试。 |
| `openwrt` | 用 23.05.5 与 24.10.0 x86_64 SDK 构建两个软件包，并上传 ipk/apk 产物。 |

`openwrt` 依赖 `native` 通过。它会下载 SDK 与 LuCI feed，首次运行通常需要 10–30 分钟。

测试覆盖与已知缺口见 [`docs/testing.md`](docs/testing.md)。

## 限制与路线图

- 尚未与 CAICT 生产节点做精度对比，尚未在真机上验收，也未执行 24 小时 soak。
- 未实现 ICMP 延迟探测，只有 HTTP 与 TCP。
- 未实现 speedtest.net / Ookla 后端；`backend=speedtest` 会被拒绝。
- 未内置 722 节点表，发现节点依赖可用的控制面。
- 未实现 IPv6 优先、源地址绑定、代理或多节点并发测速。
- 未实现历史数据库、图表与定时任务。
- LuCI 视图与状态格式面向当前的 0.1 schema。

## 兼容性

- CI 只构建 OpenWrt 23.05.5 与 24.10.0 的 x86_64 版本；其他版本与架构尚未验证。
- 后端面向 Linux/musl，依赖 C11 原子操作与 pthread。
- 界面是 LuCI JavaScript 视图，需要 `rpcd-mod-ucode`，不依赖旧版 Lua CBI 运行时。

## 文档

- [`docs/protocol.md`](docs/protocol.md)：控制面、token、会话、传输与错误映射。
- [`docs/architecture.md`](docs/architecture.md)：模块职责、线程、状态机与安全。
- [`docs/testing.md`](docs/testing.md)：单元、集成、harness 与 CI 覆盖。
- `speedtestd --help`：完整命令行参考。

## 贡献

欢迎提交 issue 与 pull request。请保持单个改动聚焦，并在提交前运行对应的检查：

```sh
make -f Makefile.dev test-all
node --check luci/htdocs/luci-static/resources/view/speedtest/overview.js
msgfmt --check luci/po/zh_Hans/luci-app-speedtest.po
```

行为或协议处理发生变化时，请同步更新 `docs/` 下对应文档。不要提交构建产物、日志或生成的软件包。

## 安全

- TLS 使用 `VERIFY_REQUIRED` 与 SNI；CA 默认 `/etc/ssl/certs/ca-certificates.crt`。
- token、设备标识与完整 `dovalid` 查询串不会写入日志。
- 状态目录为 `0700`，状态文件为 `0600`，并采用原子替换。
- rpcd 插件只暴露四个 `speedtest.*` 方法，ACL 只允许登录用户访问。
- 请勿在公开 issue 中附带 token、设备标识或抓到的会话 URL。安全敏感问题请私下联系维护者。

## 许可证

MIT，见 [`LICENSE`](LICENSE)。
