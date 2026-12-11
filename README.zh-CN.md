# luci-app-speedtest-c

面向 OpenWrt 的 CAICT（全球网测）测速后端与 LuCI 应用，使用 C11 实现。

[English](README.md) | 简体中文

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Release version](https://img.shields.io/github/v/release/zhz8888/luci-app-speedtest-c?include_prereleases&label=release)](https://github.com/zhz8888/luci-app-speedtest-c/releases)
[![CI status](https://github.com/zhz8888/luci-app-speedtest-c/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/zhz8888/luci-app-speedtest-c/actions/workflows/ci.yml)

> **状态：预发布（0.1.0）。** 原生单元测试、mock 端到端测试、LuCI 回归测试、sanitizer 与 mbedTLS 构建均已通过 CI。OpenWrt SDK 打包目前在编译前被 CI 阻塞；CAICT 生产节点精度对比与真机验收也仍待完成。

## 概述

`speedtestd` 是参考 Go 实现从零重写的 C11 CAICT 测速后端。它通过 CAICT 控制面发现节点、签发 `dovalid` 会话，测量延迟、下载速率与“已确认”的上传速率，并把结果写入 LuCI 读取的状态文件。

C 版本面向 OpenWrt：Go 二进制体积偏大，或系统自带的 Go 工具链过旧时，可以改用本实现。它不依赖 Go 运行时，依赖面也很小：libc、pthread 与 mbedTLS。

仓库包含两个 OpenWrt 软件包，可整体作为单个 feed 使用：

- `speedtestd`：C11 测速进程、procd 脚本、UCI 默认配置与 OpenWrt 软件包。
- `luci-app-speedtest`：全屏 LuCI 表盘、rpcd ucode 网关、菜单、ACL 与翻译。

LuCI 通过 ubus、rpcd ucode 与 procd 访问一次性后端，状态统一保存在 `/tmp/speedtest/state.json`。详细架构见 [`docs/architecture.md`](docs/architecture.md)。

## 功能

- CAICT 控制面发现节点，支持镜像故障转移。
- HTTP/TCP 延迟探测、多线程下载与自适应确认上传。
- procd 一次性生命周期，支持取消与单实例锁。
- 全屏 LuCI 表盘，实时显示速率、延迟、抖动、进度与后端面板。
- HTTPS 控制面强制校验，提供英文界面与简体中文翻译。

## 环境要求

OpenWrt 运行时：

- OpenWrt 23.05 或 24.10，并已配置 LuCI feed；CI 目标为 23.05.5 与 24.10.0 的 x86_64 版本。
- `luci-base`、`rpcd-mod-ucode`、`libmbedtls` 与 `ca-bundle`。
- 后端为 `speedtestd`，界面为 `luci-app-speedtest`。

本机构建与测试依赖见 [`docs/development.md`](docs/development.md)。

## 快速开始

在 OpenWrt 源码树中构建软件包：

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

使用对应 OpenWrt 版本的软件包管理器安装生成的 `speedtestd` 与 `luci-app-speedtest`。

`luci-app-speedtest` 使用 `luci.mk`，需要先更新并安装 LuCI feed。SDK 构建、本机构建、测试与发布打包见 [`docs/development.md`](docs/development.md)。

## 使用

打开 LuCI 的 `服务 → 测速`（`admin/services/speedtest`），或直接控制服务：

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

init 脚本没有开机启动动作，测试按需发起。直接运行时默认使用 HTTPS 控制面，因此需要启用 TLS 的构建或 OpenWrt 软件包：

```sh
speedtestd --duration 10 --threads 0 --bandwidth 500
```

UCI 选项、CLI 参数、退出码与状态文件格式见 [`docs/configuration.md`](docs/configuration.md)；ubus 方法与 ACL 见 [`docs/luci.md`](docs/luci.md)。

## 限制与路线图

- OpenWrt SDK 打包与 Release 产物尚未验证。
- 尚未与 CAICT 生产节点做精度对比，尚未在真机上验收，也未执行 24 小时 soak。
- 控制面 HTTPS 会校验证书，但节点会话与测速流量使用明文 HTTP。
- 未实现 ICMP、speedtest.net / Ookla 后端或内置节点表。
- 未实现 IPv6 优先、源地址绑定、代理或多节点并发测速。
- 未实现历史数据库、图表与定时任务。

## 兼容性

- CI 目标为 OpenWrt 23.05.5 与 24.10.0 的 x86_64 版本；其他版本与架构尚未验证。
- 后端面向 Linux/musl，依赖 C11 原子操作与 pthread。
- 界面需要 `rpcd-mod-ucode`，不依赖旧版 Lua CBI 运行时。

## 文档

以下文档均为中英双语，中文在前、英文在后。

- [`docs/protocol.md`](docs/protocol.md)：控制面、token、会话、传输与错误映射。
- [`docs/architecture.md`](docs/architecture.md)：模块、线程、状态机与安全。
- [`docs/configuration.md`](docs/configuration.md)：UCI/CLI 配置、退出码与状态格式。
- [`docs/luci.md`](docs/luci.md)：LuCI 页面、ubus 方法与 ACL。
- [`docs/testing.md`](docs/testing.md)：单元、集成、harness 与 CI 覆盖。
- [`docs/development.md`](docs/development.md)：本地/SDK 构建、CI、发布与贡献。
- `speedtestd --help`：完整命令行参考。

## 许可证

MIT，见 [`LICENSE`](LICENSE)。
