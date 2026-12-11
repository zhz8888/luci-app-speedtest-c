# 开发与构建说明

本文面向本地开发、OpenWrt 打包和 CI 维护，包含仓库结构、构建测试、SDK/Release 流程与贡献检查。

## 1. 仓库结构

```text
speedtestd/            C11 后端、procd 脚本、UCI 默认配置、OpenWrt Makefile
luci/                  LuCI 视图、CSS、菜单、ACL、rpcd ucode 插件、翻译
tests/                 单元测试、mock 节点、端到端测试、LuCI 渲染 harness
docs/                  协议、架构、配置、LuCI、测试与开发文档
Makefile.dev           本机构建与测试入口
.github/workflows/     CI 与 tag 驱动的 Release 构建
```

## 2. 本机构建依赖

- C11 编译器（`gcc` 或 `clang`）、pthread、GNU make 与 Python 3。
- LuCI 回归测试需要 Node.js；CI 使用 Node.js 24。
- 翻译目录检查需要 gettext（`msgfmt`）。
- TLS 构建需要 mbedTLS 开发头文件（Debian/Ubuntu 上为 `libmbedtls-dev`）。
- Linux 或 Windows 上的 WSL；Makefile 与测试脚本按 POSIX shell 编写。

OpenWrt 软件包始终启用 mbedTLS；`Makefile.dev` 的 `TLS` 默认为 `0`，因此默认本机构建不包含 TLS。

## 3. 本机构建与测试

本机构建不依赖 OpenWrt：

```sh
make -f Makefile.dev                 # 构建 build/speedtestd，不启用 TLS
make -f Makefile.dev test            # 单元测试
make -f Makefile.dev integration     # mock 节点端到端测试
make -f Makefile.dev test-all        # 单元 + 端到端
make -f Makefile.dev asan            # ASan + UBSan 构建并跑单元测试
make -f Makefile.dev size            # 去符号后的体积门禁（≤ 300 KB）
node --test tests/luci/*.test.cjs    # LuCI 视图与 rpcd 网关回归测试
```

启用 mbedTLS 前先清理，避免复用非 TLS 构建生成的对象文件：

```sh
make -f Makefile.dev clean
make -f Makefile.dev TLS=1
make -f Makefile.dev test TLS=1
make -f Makefile.dev integration TLS=1
```

端到端测试会在本地启动 mock 控制面与节点，只需要 Python 3，不需要外网。`make -f Makefile.dev asan` 会保留带 sanitizer 的 `build/speedtestd`；随后可运行 `python3 tests/integration.py --binary build/speedtestd` 执行端到端测试。

## 4. OpenWrt SDK 构建

README 提供了 OpenWrt 源码树的 feed 构建方式。SDK 未包含完整核心包树，因此先在 SDK 根目录补充对应分支的 `package/`：

```sh
# 将 openwrt-24.10 替换为 23.05、24.10 或 25.12。
core=/tmp/openwrt-core
git clone --depth 1 --filter=blob:none --sparse \
  --branch openwrt-24.10 https://github.com/openwrt/openwrt.git "$core"
git -C "$core" sparse-checkout set package
cp -r "$core/package/." package/

cp -r /path/to/luci-app-speedtest-c/speedtestd package/
cp -r /path/to/luci-app-speedtest-c/luci package/luci-app-speedtest
./scripts/feeds update luci
./scripts/feeds install -a -p luci

make menuconfig
#   Network -> speedtestd
#   LuCI -> Applications -> luci-app-speedtest

make package/libs/mbedtls/compile V=s
make package/system/ca-certificates/compile V=s
make package/speedtestd/compile V=s
make package/luci-app-speedtest/compile V=s
```

`libmbedtls` 与 `ca-bundle` 会被 `speedtestd` 的依赖自动选中。`.github/workflows/ci.yml` 的 `openwrt` job 还演示了如何按系列固定 LuCI feed 分支并上传 ipk/apk 产物。

软件包依赖：

- `speedtestd`：`+libmbedtls +ca-bundle`。
- `luci-app-speedtest`：`+luci-base +rpcd-mod-ucode +speedtestd`。

## 5. CI

CI 在每次 push、PR 与手动触发时运行：

| Job | 内容 |
| --- | --- |
| `native` | JS/JSON/shell/Python 静态检查、LuCI/rpcd 回归测试、`-Werror` 构建、单元测试、端到端测试、体积门禁。 |
| `sanitizers` | ASan + UBSan 构建、单元测试、带 `detect_leaks=1` 的端到端测试。 |
| `tls` | 安装 `libmbedtls-dev`，以 `TLS=1` 构建并运行单元与端到端测试。 |
| `openwrt` | 三个并发 matrix job 分别解析 23.05、24.10、25.12 的最新稳定 x86_64 SDK，构建后端、LuCI 应用与简体中文翻译包，并上传 ipk/apk 产物。 |
| `summary` | 始终运行，输出每个 OpenWrt 系列解析到的 SDK 版本、成功/失败状态与汇总结果。 |

`openwrt` 依赖 `native` 通过，三个 SDK job 同时运行且互不取消。更新后的矩阵尚未经过 CI 实际执行；本机 24.10.8 SDK 已成功构建后端、LuCI 应用与翻译包，23.05/25.12 仍待 CI 验证。

更完整的测试覆盖与已知缺口见 [`testing.md`](testing.md)。

## 6. Release 工作流

推送匹配的 `vX.Y.Z` tag 时会触发 Release 工作流。tag 中的版本必须与 `speedtestd/Makefile` 的 `PKG_VERSION` 一致。

工作流会为 OpenWrt 23.05.5 与 24.10.0 的 x86_64 平台构建软件包，每个压缩包预期包含：

- `speedtestd`
- `luci-app-speedtest`
- 简体中文翻译包
- `SHA256SUMS`

目前尚未发布 Release 产物。

## 7. 贡献检查

欢迎提交 issue 与 pull request。请保持单个改动聚焦，并在提交前运行对应的检查：

```sh
make -f Makefile.dev test-all
node --test tests/luci/*.test.cjs
node --check luci/htdocs/luci-static/resources/view/speedtest/overview.js
msgfmt --check -o /dev/null luci/po/zh_Hans/luci-app-speedtest.po
```

行为或协议处理发生变化时，请同步更新 `docs/` 下对应文档。不要提交构建产物、日志或生成的软件包。

---

# Development and Build Guide

This document is for local development, OpenWrt packaging, and CI maintenance. It covers the repository layout, builds and tests, SDK/release workflows, and contribution checks.

## 1. Repository Layout

```text
speedtestd/            C11 backend, procd script, UCI defaults, OpenWrt Makefile
luci/                  LuCI view, CSS, menu, ACL, rpcd ucode plugin, translations
tests/                 Unit tests, mock node, integration suite, LuCI harness
docs/                  Protocol, architecture, configuration, LuCI, testing, and development docs
Makefile.dev           Native build and test entry point
.github/workflows/     CI and tag-driven release builds
```

## 2. Native Build Dependencies

- A C11 compiler (`gcc` or `clang`), pthread, GNU make, and Python 3.
- Node.js for LuCI regression tests; CI uses Node.js 24.
- gettext (`msgfmt`) for translation-catalog checks.
- mbedTLS development headers for TLS builds (`libmbedtls-dev` on Debian/Ubuntu).
- Linux or WSL on Windows; the Makefile and test scripts assume a POSIX shell.

The OpenWrt package always enables mbedTLS. `TLS` defaults to `0` in `Makefile.dev`, so the default native build does not include TLS.

## 3. Native Build and Tests

The native build does not require OpenWrt:

```sh
make -f Makefile.dev                 # build/speedtestd without TLS
make -f Makefile.dev test            # unit tests
make -f Makefile.dev integration     # mock-node end-to-end suite
make -f Makefile.dev test-all        # unit + end-to-end
make -f Makefile.dev asan            # ASan + UBSan build and unit tests
make -f Makefile.dev size            # stripped-size gate (<= 300 KB)
node --test tests/luci/*.test.cjs    # LuCI view and rpcd gateway regressions
```

Clean before enabling mbedTLS so objects from a non-TLS build are not reused:

```sh
make -f Makefile.dev clean
make -f Makefile.dev TLS=1
make -f Makefile.dev test TLS=1
make -f Makefile.dev integration TLS=1
```

The integration suite starts a local mock control plane and node; it needs Python 3 but no external network access. `make -f Makefile.dev asan` leaves an instrumented `build/speedtestd`; run `python3 tests/integration.py --binary build/speedtestd` to execute the end-to-end suite against it.

## 4. OpenWrt SDK Builds

The README covers the OpenWrt source-tree feed build. The SDK does not include the full core package tree, so add the matching-branch `package/` from the SDK root first:

```sh
# Replace openwrt-24.10 with 23.05, 24.10, or 25.12.
core=/tmp/openwrt-core
git clone --depth 1 --filter=blob:none --sparse \
  --branch openwrt-24.10 https://github.com/openwrt/openwrt.git "$core"
git -C "$core" sparse-checkout set package
cp -r "$core/package/." package/

cp -r /path/to/luci-app-speedtest-c/speedtestd package/
cp -r /path/to/luci-app-speedtest-c/luci package/luci-app-speedtest
./scripts/feeds update luci
./scripts/feeds install -a -p luci

make menuconfig
#   Network -> speedtestd
#   LuCI -> Applications -> luci-app-speedtest

make package/libs/mbedtls/compile V=s
make package/system/ca-certificates/compile V=s
make package/speedtestd/compile V=s
make package/luci-app-speedtest/compile V=s
```

`speedtestd` dependencies select `libmbedtls` and `ca-bundle` automatically. The `openwrt` job in `.github/workflows/ci.yml` also demonstrates how to pin the LuCI feed branch per series and upload ipk/apk artifacts.

Package dependencies:

- `speedtestd`: `+libmbedtls +ca-bundle`.
- `luci-app-speedtest`: `+luci-base +rpcd-mod-ucode +speedtestd`.

## 5. CI

CI runs on every push, pull request, and manual dispatch:

| Job | Contents |
| --- | --- |
| `native` | JS/JSON/shell/Python static checks, LuCI/rpcd regression tests, `-Werror` build, unit tests, end-to-end tests, size gate. |
| `sanitizers` | ASan + UBSan build, unit tests, end-to-end tests with `detect_leaks=1`. |
| `tls` | Installs `libmbedtls-dev`, builds with `TLS=1`, runs unit and end-to-end tests. |
| `openwrt` | Three concurrent matrix jobs resolve the latest stable x86_64 SDK for 23.05, 24.10, and 25.12, build the backend, LuCI app, and Simplified Chinese translation package, and upload ipk/apk artifacts. |
| `summary` | Always runs and reports the resolved SDK version, success/failure status, and aggregate result for each OpenWrt series. |

The `openwrt` job depends on `native`. The three SDK jobs run concurrently without cancelling each other. The updated matrix has not yet been exercised by CI; the 24.10.8 SDK build passes locally, while 23.05 and 25.12 still await CI verification.

See [`testing.md`](testing.md) for fuller test coverage and known gaps.

## 6. Release Workflow

Pushing a matching `vX.Y.Z` tag triggers the release workflow. The tag version must match `PKG_VERSION` in `speedtestd/Makefile`.

The workflow builds packages for OpenWrt 23.05.5 and 24.10.0 on x86_64. Each archive is intended to contain:

- `speedtestd`
- `luci-app-speedtest`
- the Simplified Chinese translation package
- `SHA256SUMS`

No release assets are currently published.

## 7. Contribution Checks

Issues and pull requests are welcome. Keep a change focused, and run the checks that cover it before submitting:

```sh
make -f Makefile.dev test-all
node --test tests/luci/*.test.cjs
node --check luci/htdocs/luci-static/resources/view/speedtest/overview.js
msgfmt --check -o /dev/null luci/po/zh_Hans/luci-app-speedtest.po
```

When behavior or protocol handling changes, update the matching document under `docs/`. Do not commit build outputs, logs, or generated packages.
