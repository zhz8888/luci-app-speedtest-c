# 测试说明

## 1. 快速命令

```sh
make -f Makefile.dev test          # 单元测试
make -f Makefile.dev integration   # mock 节点端到端
make -f Makefile.dev test-all      # 两者
make -f Makefile.dev asan          # ASan + UBSan 单元测试
make -f Makefile.dev size          # 去符号后的体积门禁
node --test tests/luci/*.test.cjs   # LuCI 视图与 rpcd 网关回归测试
```

TLS 构建前先清理，避免复用非 TLS 对象文件：

```sh
make -f Makefile.dev clean
make -f Makefile.dev TLS=1
make -f Makefile.dev test TLS=1
make -f Makefile.dev integration TLS=1
```

测试依赖 Python 3（标准库即可）与 pthread；不需要外网。

## 2. 单元测试（`tests/unit_tests.c`）

| 用例 | 断言 |
| --- | --- |
| MD5 | 空串、`abc`、`The quick brown fox...` 三个固定摘要 |
| token | `iphone / TS0123456789ABCDEF / 1700000000 / 500` → `d70ffad3a2a8c761f2a2d055de1fdbf4` |
| URL | base/节点/带查询/IPv6/片段；拒绝 userinfo、端口 0/70000、下划线主机、ftp |
| URL 规范化 | `https://host:8443/dataServer/x?y=1` → `https://host:8443` |
| QueryEscape | 空格→`+`，`&`/`/` 百分号编码 |
| JSON | 数组/对象、数字与字符串字段、`\u4e2d\u6587`、畸形输入拒绝 |
| Welford | 窗口 100，300 次恒定输入后触发 stable，EWMA 收敛到 100 |
| ping 统计 | 均值/最小/最大/抖动；失败样本使丢包率为 50% |
| 状态文件 | 原子写后可解析，`phase`/`isp` 字段正确 |
| 路径 | dirname、主机校验 |

运行：

```sh
make -f Makefile.dev test
# all unit tests passed
```

## 3. 集成测试（`tests/integration.py` + `tests/mock_node.py`）

mock 同时扮演控制面与节点：

- `getIpLocSP.php`：返回 `1.2.3.4|["中国","北京","北京","朝阳","电信"]|1|电信|100000`
- `mobilematch_many.php`：返回指向自身端口的节点
- `dovalid`：逐字节校验 token；签发 UUID；POST 释放
- `File(1G).dl`：有效会话返回 4 MiB 正文；无效会话 403
- `doAnalsLoad.do`：读取 `Content-Length`，解析 multipart 载荷并计数；返回 200
- `/mock/stats`：签发/释放/确认上传/下载请求/坏 token 计数

| 场景 | 操作 | 关键断言 |
| --- | --- | --- |
| 完整测速 | 2 s，2 线程 | 退出 0；`DONE`；下载/上传/延迟 > 0；`ip=1.2.3.4`；`sponsor=电信`；签发≥2、释放≥2；坏 token=0；上传字节>0 |
| chunked 控制面 | mock `--chunked-control` | 两个控制面响应按 chunked 返回仍能完成测速 |
| 自定义节点 | `--custom-url 127.0.0.1:port --no-upload` | 不访问控制面即可完成；签发≥1 |
| 取消 | 30 s 运行中收到 SIGTERM | 退出 1；`IDLE`；会话已释放 |
| busy | 同一 state 路径启动第二个实例 | 第二个退出码 3 |
| 节点拒绝 | mock `--reject` | 退出 1；`FAILED`；`failed_phase=DOWNLOAD`；错误含 “rejected” |
| 上传确认速率 | mock `--upload-mode mixed` | 仅首个 4 KiB 请求返回 2xx；仍 `DONE`，但上传速率低于 1 Mbps |
| 确认后 403 | mock `--upload-mode fatal` | 首个请求 2xx、后续 403；退出 1；`FAILED`；`failed_phase=UPLOAD` |
| 锁初始化失败 | 状态目录不可创建或锁文件不可打开 | 立即退出 1，错误包含目录或锁信息 |

运行：

```sh
make -f Makefile.dev integration
# all integration tests passed
```

单个场景：

```sh
python3 tests/integration.py --binary build/speedtestd --only 'complete run' --verbose
```

## 4. LuCI 渲染 harness（`tests/luci/`）

不依赖路由器，用 mock 的 `L/E/rpc/ui/view` 在普通浏览器里加载真实视图。自动化回归直接加载真实视图与 rpcd 插件：

```sh
node --test tests/luci/*.test.cjs
python -m http.server 8765 --bind 127.0.0.1   # 仓库根目录
# 打开 http://127.0.0.1:8765/tests/luci/index.html
```

已验证：

- 页面无 JS 运行时错误（仅 favicon 404）
- 点击“开始”后按 CONNECTING → PING → DOWNLOAD → UPLOAD → DONE 更新
- DOWNLOAD 时表盘弧、刻度、指针、实时读数、进度条可见；指针随速度变化
- DONE 显示下载/上传/延迟
- 后端弹层显示“全球网测”，speedtest.net 标记未支持
- FAILED 显示错误条，GO 按钮可重试
- 运行中显示停止按钮，点击后调用 `speedtest.stop`
- rpcd 启动失败返回错误并保留旧结果；状态修复不会覆盖并发完成的 DONE

注意：`hidden` 是 HTMLElement 属性，SVG `<g>` 需要显式增删属性；harness 暴露了这个问题并已修复。

## 5. ASan / UBSan

```sh
make -f Makefile.dev asan
```

会先 `clean`，再以 `-fsanitize=address,undefined -fno-omit-frame-pointer` 构建并跑单元测试，最后保留带 sanitizer 的 `build/speedtestd`。要继续跑端到端：

```sh
python3 tests/integration.py --binary build/speedtestd
```

## 6. CI

`.github/workflows/ci.yml`：

- `native`：静态检查（JS/JSON/shell/Python）、LuCI/rpcd 回归测试、`-Werror` 构建、单元、端到端、体积门禁
- `sanitizers`：ASan + UBSan 构建、单元、端到端（`detect_leaks=1`）
- `tls`：安装 `libmbedtls-dev` 后 `TLS=1` 构建、单元、端到端，覆盖 mbedTLS 分支
- `openwrt`：三个并发 matrix job 分别解析 23.05、24.10、25.12 的最新稳定 x86_64 SDK，构建 `speedtestd`、`luci-app-speedtest` 与简体中文翻译包，上传 ipk/apk
- `summary`：始终运行，在 GitHub Step Summary 中返回每个系列的 SDK 版本与测试结果

`native`、`sanitizers` 与 `tls` 已通过。更新后的 OpenWrt SDK 矩阵尚未经过 CI 实际执行；24.10.8 SDK 已在本机成功构建，23.05/25.12 仍待 CI 验证。

## 7. 尚未覆盖

| 项目 | 说明 |
| --- | --- |
| OpenWrt SDK 构建 | CI 已配置最新稳定 23.05/24.10/25.12 的三个并发构建；24.10.8 已在本机成功构建，23.05/25.12 待 CI 验证 |
| 真机/真实节点 | 未对 CAICT 生产节点跑精度对比（目标 ±5% / ping ±2 ms） |
| TLS 实际握手 | TLS 构建与 mock 集成测试已通过；未做真实 CA 握手 |
| ICMP / speedtest.net | 未实现 |
| 24 h soak / MIPS 性能 | 未执行 |
| 与 Go 的差分字节统计 | 仅 token 固定向量对齐；字节统计由 mock 语义验证 |

这些是发布前需要补的验收项，部分已在 README 限制中说明，完整清单以本文为准。

## 8. 增加测试

- 纯函数/解析器：加 `tests/unit_tests.c` 用例；固定向量优先。
- 协议行为：优先扩展 `tests/mock_node.py` 的开关（如延迟、断流、chunked），再在 `tests/integration.py` 加场景。
- 新阶段/新后端：先在 mock 里实现最小响应，再写 C 侧，最后补差分断言。

---

# Testing Guide

## 1. Quick Commands

```sh
make -f Makefile.dev test          # unit tests
make -f Makefile.dev integration   # mock-node end-to-end tests
make -f Makefile.dev test-all      # both
make -f Makefile.dev asan          # ASan + UBSan unit tests
make -f Makefile.dev size          # stripped-size gate
node --test tests/luci/*.test.cjs   # LuCI view and rpcd gateway regressions
```

Clean before a TLS build so non-TLS object files are not reused:

```sh
make -f Makefile.dev clean
make -f Makefile.dev TLS=1
make -f Makefile.dev test TLS=1
make -f Makefile.dev integration TLS=1
```

Tests require Python 3 (standard library only) and pthread; no external network access is required.

## 2. Unit Tests (`tests/unit_tests.c`)

| Case | Assertions |
| --- | --- |
| MD5 | Fixed digests for the empty string, `abc`, and `The quick brown fox...`. |
| token | `iphone / TS0123456789ABCDEF / 1700000000 / 500` → `d70ffad3a2a8c761f2a2d055de1fdbf4` |
| URL | Base/node/query/IPv6/fragment parsing; rejects userinfo, ports 0/70000, underscore hosts, and ftp. |
| URL normalization | `https://host:8443/dataServer/x?y=1` → `https://host:8443` |
| QueryEscape | Space becomes `+`; `&` and `/` are percent-encoded. |
| JSON | Arrays/objects, numeric and string fields, `\u4e2d\u6587`, malformed input rejection. |
| Welford | Window size 100; 300 constant samples trigger stability; EWMA converges to 100. |
| ping statistics | Mean/min/max/jitter; a failed sample produces 50% loss. |
| State file | Atomic output parses correctly; `phase` and `isp` fields are correct. |
| Paths | `dirname` and host validation. |

Run:

```sh
make -f Makefile.dev test
# all unit tests passed
```

## 3. Integration Tests (`tests/integration.py` + `tests/mock_node.py`)

The mock acts as both control plane and node:

- `getIpLocSP.php`: returns `1.2.3.4|["中国","北京","北京","朝阳","电信"]|1|电信|100000`.
- `mobilematch_many.php`: returns a node pointing at its own port.
- `dovalid`: validates the token byte by byte, issues a UUID, and handles POST release.
- `File(1G).dl`: returns a 4 MiB body for a valid session and 403 for an invalid one.
- `doAnalsLoad.do`: reads `Content-Length`, parses multipart payload bytes, counts them, and returns 200.
- `/mock/stats`: counts issued/released sessions, confirmed upload bytes, download requests, and bad tokens.

| Scenario | Operation | Key Assertions |
| --- | --- | --- |
| Complete run | 2 s, 2 threads | Exit 0; `DONE`; download/upload/ping > 0; `ip=1.2.3.4`; `sponsor=电信`; issued≥2, released≥2; bad tokens=0; upload bytes>0. |
| Chunked control plane | mock `--chunked-control` | Both control-plane responses use chunked encoding and the test still completes. |
| Custom node | `--custom-url 127.0.0.1:port --no-upload` | Completes without the control plane; at least one session is issued. |
| Cancellation | SIGTERM during a 30 s run | Exit 1; `IDLE`; session released. |
| Busy lock | Start a second instance with the same state path | The second instance exits 3. |
| Node rejection | mock `--reject` | Exit 1; `FAILED`; `failed_phase=DOWNLOAD`; error contains “rejected”. |
| Confirmed upload rate | mock `--upload-mode mixed` | Only the first 4 KiB request returns 2xx; still `DONE`, but upload rate is below 1 Mbps. |
| 403 after confirmed data | mock `--upload-mode fatal` | First request returns 2xx, later requests return 403; exit 1; `FAILED`; `failed_phase=UPLOAD`. |
| Lock setup failure | State directory cannot be created or lock cannot be opened | Immediate exit 1; error contains directory or lock information. |

Run:

```sh
make -f Makefile.dev integration
# all integration tests passed
```

Run one scenario:

```sh
python3 tests/integration.py --binary build/speedtestd --only 'complete run' --verbose
```

## 4. LuCI Rendering Harness (`tests/luci/`)

The harness loads the real view in a normal browser with mocked `L/E/rpc/ui/view`, without requiring a router. Automated regressions load the real view and rpcd plugin directly:

```sh
node --test tests/luci/*.test.cjs
python -m http.server 8765 --bind 127.0.0.1   # repository root
# Open http://127.0.0.1:8765/tests/luci/index.html
```

Verified behavior:

- No JS runtime errors, except a favicon 404.
- Clicking “Start” advances through CONNECTING → PING → DOWNLOAD → UPLOAD → DONE.
- During DOWNLOAD, the gauge arc, ticks, needle, live readout, and progress bar are visible; the needle moves with speed.
- DONE shows download, upload, and latency.
- The backend sheet shows the CAICT backend; speedtest.net is marked unsupported.
- FAILED shows an error bar, and GO can retry.
- A stop button appears while running and calls `speedtest.stop`.
- rpcd start failures return an error and preserve the previous result; stale-state repair does not overwrite a concurrently completed DONE.

Note: `hidden` is an HTMLElement property, while SVG `<g>` needs explicit attribute addition/removal. The harness exposed this issue and it has been fixed.

## 5. ASan / UBSan

```sh
make -f Makefile.dev asan
```

This cleans the build, compiles with `-fsanitize=address,undefined -fno-omit-frame-pointer`, runs unit tests, and leaves an instrumented `build/speedtestd`. To run end-to-end tests afterward:

```sh
python3 tests/integration.py --binary build/speedtestd
```

## 6. CI

`.github/workflows/ci.yml`:

- `native`: static checks (JS/JSON/shell/Python), LuCI/rpcd regression tests, `-Werror` build, unit tests, end-to-end tests, size gate.
- `sanitizers`: ASan + UBSan build, unit tests, end-to-end tests with `detect_leaks=1`.
- `tls`: installs `libmbedtls-dev`, builds with `TLS=1`, and runs unit and end-to-end tests to cover the mbedTLS branch.
- `openwrt`: three concurrent matrix jobs resolve the latest stable x86_64 SDK for 23.05, 24.10, and 25.12, build `speedtestd`, `luci-app-speedtest`, and the Simplified Chinese translation package, and upload ipk/apk artifacts.
- `summary`: always runs and returns each series' SDK version and test result in the GitHub Step Summary.

`native`, `sanitizers`, and `tls` pass. The updated OpenWrt SDK matrix has not yet been exercised by CI; the 24.10.8 SDK build passes locally, while 23.05 and 25.12 still await CI verification.

## 7. Not Yet Covered

| Item | Description |
| --- | --- |
| OpenWrt SDK build | CI is configured for three concurrent builds of the latest stable 23.05/24.10/25.12; the 24.10.8 build passes locally, while 23.05/25.12 await CI verification. |
| Physical router / real nodes | No accuracy comparison against production CAICT nodes yet (target ±5% / ping ±2 ms). |
| Real TLS handshake | TLS builds and mock integration tests pass; no real CA handshake has been performed. |
| ICMP / speedtest.net | Not implemented. |
| 24 h soak / MIPS performance | Not executed. |
| Differential byte accounting against Go | Only the token fixed vector is aligned; byte accounting is validated by mock semantics. |

These are pre-release acceptance items. Some are summarized in the README limitations; this document contains the complete list.

## 8. Adding Tests

- Pure functions/parsers: add cases to `tests/unit_tests.c`, preferring fixed vectors.
- Protocol behavior: extend `tests/mock_node.py` switches first (for example latency, disconnects, or chunked responses), then add scenarios to `tests/integration.py`.
- New phases/backends: implement the minimal mock response first, then the C side, and finally add differential assertions.
