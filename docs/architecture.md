# 架构说明

## 1. 进程与组件

```text
┌──────────────────────────────┐
│ LuCI 视图（浏览器）           │  overview.js + speedtest.css
│ 250 ms 轮询 / 2 s 空闲轮询    │
└───────────────┬──────────────┘
                │ ubus JSON-RPC
┌───────────────▼──────────────┐
│ rpcd ucode 插件               │  speedtest.status/start/stop/backend
│ /usr/share/rpcd/ucode/        │  读写 UCI、检查 /proc、调用 init
└───────────────┬──────────────┘
                │ /etc/init.d/speedtest
┌───────────────▼──────────────┐
│ procd                         │  一次性实例，SIGTERM 停止
└───────────────┬──────────────┘
                │ exec
┌───────────────▼──────────────┐
│ speedtestd（C11）             │  控制面 / 会话 / 传输 / 状态
│ /tmp/speedtest/state.json     │  250 ms 更新，原子替换
└──────────────────────────────┘
```

选择一次性进程而不是常驻 daemon：测速有明确起止，procd 管理生命周期最简单；C 侧不需要实现 ubus，ucode 已是网关；状态和日志都在 `/tmp`，不写 flash。

## 2. 模块职责

| 文件 | 职责 |
| --- | --- |
| `util.c/h` | 动态缓冲、时间、随机数、字符串、目录与原子写文件 |
| `md5.c/h` | RFC 1321，token 公式 |
| `json.c/h` | 有界 JSON 解析器（数组/对象/字符串/数字/布尔/null），状态 JSON 转义 |
| `url.c/h` | URL 解析/构建、主机与端口校验、QueryEscape 风格编码 |
| `log.c/h` | 线程安全日志；不记录 token/IMEI/完整查询串 |
| `stats.c/h` | Welford 5 s 窗口 + EWMA；ping 均值/最小/最大/抖动/丢包 |
| `tls.c/h` | mbedTLS 初始化、CA、SNI、非阻塞读写；无 TLS 构建时返回明确错误 |
| `http.c/h` | 自写 HTTP/1.1：非阻塞连接、poll 超时、头解析、chunked 解码、正文读取 |
| `control.c/h` | `getIpLocSP`、`mobilematch_many`、镜像故障转移、节点解析与去重 |
| `caict.c/h` | token、dovalid 签发/释放、响应映射 |
| `nodes.c/h` | 过滤/评分/排序、并行探测、ping、custom URL |
| `transfer.c/h` | 下载/上传 worker、自适应载荷与 worker、采样线程、结果映射 |
| `state.c/h` | 状态结构、字段、原子写 |
| `config.c/h` | CLI 参数、默认值、校验（含 TLS 可用性检查） |
| `main.c` | 信号、锁、阶段编排、候选回退、最终状态与退出码 |

## 3. 启动流程

1. 解析参数，创建状态目录（`0700`）。
2. 对 `state.json.lock` 做非阻塞 `flock`；失败退出码 3。
3. 初始化日志；控制面为 https 且未使用 `--custom-url` 时初始化 mbedTLS 与 CA。
4. 写 `CONNECTING` 状态。
5. 生成设备号（`TS` + 16 位大写十六进制）或使用 `--device`。
6. 控制面：IP 定位 → 节点列表 → 过滤/评分 → 探测 → 取前 `--fallback` 个。
7. 逐候选：ping → 下载（签发/传输/释放）→ 上传（签发/传输/释放）。
8. 成功写 `DONE`；失败写 `FAILED` + `failed_phase` + `error`；取消写 `IDLE`。
9. 释放 TLS/日志/锁，按 0/1/2/3 退出。

候选回退规则：仅当尚未交付任何字节时换下一个节点；下载已收到数据后，上传失败保留下载结果并结束。

## 4. 线程模型

| 线程 | 数量 | 工作 |
| --- | --- | --- |
| 主线程 | 1 | 控制面、节点选择、ping、阶段推进、最终状态 |
| 采样线程 | 每方向 1 | 50 ms 采样、EWMA、250 ms 写状态、1 s 峰值、上传 worker 调整 |
| 下载 worker | `--threads`；为 0 时取 CPU 核数（上限 8） | 独立连接循环 GET，原子累加字节 |
| 上传 worker | 上限 `--threads`；为 0 时取 CPU 核数（上限 16），active 从 1 增长 | multipart POST、确认字节、载荷自适应 |
| 探测线程 | 最多 8 | 节点候选的一次性延迟探测 |
| DNS 解析线程 | 每个未完成解析最多 1 | 后台执行 `getaddrinfo`；调用方按总截止时间和 stop 等待，超时后分离 |

共享状态只用 C11 原子：

```c
_Atomic uint64_t total;        /* 计入速率的字节 */
_Atomic uint64_t confirmed;    /* 上传：2xx 确认的载荷 */
_Atomic uint64_t payload_sent; /* 上传：已交给 send() 的载荷 */
_Atomic int active_workers;
_Atomic uint64_t request_size;
_Atomic bool stop, fatal, stable;
```

采样线程是运行期间唯一写状态文件的线程；主线程在 join 之后写最终状态，避免并发写。

## 5. 状态机与取消

```text
IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE
             └──────────────┴──────────────→ FAILED
任意运行阶段 + SIGINT/SIGTERM → IDLE
```

- `SIGINT/SIGTERM` 处理函数只置 `g_stop`。
- 所有 socket 等待按 200 ms 切片，每片检查 `stop`；TLS 的 `WANT_READ/WANT_WRITE` 同样循环。
- 主线程在窗口结束、fatal、stable 或 stop 时置 `t.stop`，join worker 与采样线程。
- 每个方向结束后都 best-effort 释放 dovalid 会话（3 s 超时，不受 stop 影响，避免取消时泄漏节点会话）。
- 取消时状态回到 `IDLE`，结果清零；失败时保留已测得的方向结果。

Welford 的 `stable` 提前结束需要至少 200 个 50 ms 样本（10 s），因此默认 10 s 窗口通常只在末尾生效。

## 6. HTTP 与 TLS

- URL 只允许 http/https；拒绝 userinfo、非法端口、非法主机。
- 连接：可取消的后台 `getaddrinfo` → 非阻塞 `connect` → `poll(POLLOUT)`；DNS 与全部地址共享一个 8 s 总截止时间。
- 请求一律 `Connection: close`；头部上限 64 KiB。
- 小响应（控制面、dovalid）支持 chunked 解码；下载数据面按原始正文计数。
- TLS：mbedTLS `VERIFY_REQUIRED`，`mbedtls_ssl_set_hostname` 提供 SNI 与主机名校验，CA 默认 `/etc/ssl/certs/ca-certificates.crt`；BIO 在 `EAGAIN` 时返回 `WANT_READ/WANT_WRITE`，由外层 poll 等待。
- HTTPS 仅用于控制面；节点 `dovalid` 会话与下载/上传流量使用 HTTP。
- OpenWrt 软件包始终启用 mbedTLS；原生默认构建使用 `TLS=0`。
- 忽略 `SIGPIPE`，发送使用 `MSG_NOSIGNAL`。
- 超时：控制面/dovalid 15 s，连接 8 s，传输读 10 s；每次成功读写重置截止时间。

## 7. 速率与统计

- 下载：`globalAvg = total/elapsed`，`instant = delta/dt`，Welford 的 moving 窗口用 `instant`。
- 上传：`instant` 替换为 `globalAvg`（确认字节是批量到达的），与 Go `rateCapture` 一致。
- 上传只统计收到 2xx 确认的载荷，与 Go 的 `Confirmed` 语义一致。
- 下载或上传遇到 403 时立即标记 fatal，不再等待测量窗口结束。
- EWMA = `ewmaMean*0.5 + movingAvg/n*0.5`，最终 `*8/1e6` 转为 Mbps。
- 1 s 峰值单独统计，写入结果但不进入状态文件。

## 8. 安全

- 不拼接 shell；C 进程只做网络。
- 控制面与节点 host/port 全部校验；拒绝非 http(s) 的自定义节点。
- TLS 不允许 `VERIFY_NONE`；CA 缺失时启动失败并给出明确错误。
- 日志不输出 token、设备标识与完整 `dovalid` 查询串；调试日志只输出节点 host:port 与长度。
- JSON/HTTP 头部/正文都有上限；不使用 `strcpy/sprintf`（除定长 `snprintf`）。
- 状态目录 `0700`，文件 `0600`，原子替换；状态与日志都位于 `/tmp`。
- rpcd 插件以 root 运行，但只暴露 `speedtest.status`、`start`、`stop`、`backend` 四个方法；ACL 限制到登录用户。
- 请勿在公开 issue 中附带 token、设备标识或抓到的会话 URL；安全敏感问题请私下联系维护者。

## 9. 打包与 UI

- `speedtestd`：C 包，动态链接 mbedTLS，安装 `speedtestd`、init、UCI 默认配置。
- `luci-app-speedtest`：`luci.mk` 包，`PKGARCH=all`；安装视图、CSS、菜单、ACL、ucode 插件。
- 视图根节点 `position: fixed; inset: 0`，自包含 CSS；返回按钮使用 `history.back()`。
- 轮询：运行阶段 250 ms，空闲 2 s；启动后 3 s 内即使状态还是 `IDLE` 也按 250 ms 轮询，掩盖 procd 启动延迟。

## 10. 体积与依赖取舍

- 自写 HTTP/JSON/MD5，不引入 libcurl/json-c，减少依赖与体积。
- 动态链接 mbedTLS；本机 x86_64 去符号后 84 KB，OpenWrt 目标要求 ≤300 KB。
- 不内置 722 节点表（约 282 KB 数据），首版依赖控制面；这是与 Go 版最大的体积/离线差异。
- 编译选项：`-Os -ffunction-sections -fdata-sections`、`--gc-sections -s`、栈保护与 `_FORTIFY_SOURCE=2`。

---

# Architecture Reference

## 1. Process and Components

```text
┌──────────────────────────────┐
│ Browser: LuCI view            │  overview.js + speedtest.css
│ 250 ms busy / 2 s idle poll   │
└───────────────┬──────────────┘
                │ ubus JSON-RPC
┌───────────────▼──────────────┐
│ rpcd ucode plugin             │  speedtest.status/start/stop/backend
│ /usr/share/rpcd/ucode/        │  UCI, /proc checks, init calls
└───────────────┬──────────────┘
                │ /etc/init.d/speedtest
┌───────────────▼──────────────┐
│ procd                         │  one-shot instance, SIGTERM stop
└───────────────┬──────────────┘
                │ exec
┌───────────────▼──────────────┐
│ speedtestd (C11)              │  control plane / session / transfer / state
│ /tmp/speedtest/state.json     │  250 ms updates, atomic replacement
└──────────────────────────────┘
```

A one-shot process is used instead of a resident daemon because a test has a clear start and end, procd provides the simplest lifecycle management, the C side does not need to implement ubus, and the ucode plugin already acts as the gateway. State and logs stay under `/tmp` to avoid flash writes.

## 2. Module Responsibilities

| File | Responsibility |
| --- | --- |
| `util.c/h` | Growable buffers, clocks, randomness, strings, directories, and atomic file writes. |
| `md5.c/h` | RFC 1321 and the token formula. |
| `json.c/h` | Bounded JSON parser (arrays/objects/strings/numbers/booleans/null) and state JSON escaping. |
| `url.c/h` | URL parsing/building, host and port validation, QueryEscape-style encoding. |
| `log.c/h` | Thread-safe logging; omits tokens, IMEI, and full query strings. |
| `stats.c/h` | Welford 5 s window + EWMA; ping mean/min/max/jitter/loss. |
| `tls.c/h` | mbedTLS initialization, CA, SNI, non-blocking I/O; clear errors for non-TLS builds. |
| `http.c/h` | Self-contained HTTP/1.1: non-blocking connections, poll timeouts, header parsing, chunked decoding, body reads. |
| `control.c/h` | `getIpLocSP`, `mobilematch_many`, mirror failover, node parsing and deduplication. |
| `caict.c/h` | Token, `dovalid` issue/release, response mapping. |
| `nodes.c/h` | Filtering/scoring/sorting, parallel probes, ping, custom URL. |
| `transfer.c/h` | Download/upload workers, adaptive payload and worker count, sampler thread, result mapping. |
| `state.c/h` | State structure, fields, atomic writes. |
| `config.c/h` | CLI arguments, defaults, validation, including TLS availability checks. |
| `main.c` | Signals, locking, phase orchestration, candidate fallback, final state and exit codes. |

## 3. Startup Flow

1. Parse arguments and create the state directory (`0700`).
2. Take a non-blocking `flock` on `state.json.lock`; failure exits with code 3.
3. Initialize logging; when the control plane uses HTTPS and `--custom-url` is not set, initialize mbedTLS and the CA bundle.
4. Write `CONNECTING` state.
5. Generate a device ID (`TS` + 16 uppercase hex digits) or use `--device`.
6. Control plane: IP lookup → node list → filtering/scoring → probing → keep the first `--fallback` candidates.
7. For each candidate: ping → download (issue/transfer/release) → upload (issue/transfer/release).
8. Write `DONE` on success; `FAILED` + `failed_phase` + `error` on failure; `IDLE` on cancellation.
9. Release TLS, logging, and the lock, then exit with 0/1/2/3.

Candidate fallback switches to the next node only before any bytes have been delivered. Once download data has been received, a later upload failure preserves the download result and ends the test.

## 4. Threading Model

| Thread | Count | Work |
| --- | --- | --- |
| Main thread | 1 | Control plane, node selection, ping, phase progression, final state. |
| Sampler thread | 1 per direction | 50 ms sampling, EWMA, 250 ms state writes, 1 s peak, upload worker adjustment. |
| Download workers | `--threads`; when 0, use CPU count capped at 8 | Independent GET loops with atomic byte accounting. |
| Upload workers | Capped by `--threads`; when 0, use CPU count capped at 16; active count starts at 1 | Multipart POST, confirmed bytes, adaptive payload. |
| Probe threads | Up to 8 | One-shot latency probes for node candidates. |
| DNS resolver threads | Up to 1 per unfinished resolution | Background `getaddrinfo`; the caller waits against the overall deadline and stop flag, then detaches on timeout. |

Shared state uses C11 atomics only:

```c
_Atomic uint64_t total;        /* bytes counted toward the rate */
_Atomic uint64_t confirmed;    /* upload: payload acknowledged with 2xx */
_Atomic uint64_t payload_sent; /* upload: payload handed to send() */
_Atomic int active_workers;
_Atomic uint64_t request_size;
_Atomic bool stop, fatal, stable;
```

The sampler is the only state-file writer while a phase is running. The main thread writes the final state after joining the workers, avoiding concurrent writes.

## 5. State Machine and Cancellation

```text
IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE
             └──────────────┴──────────────→ FAILED
Any running phase + SIGINT/SIGTERM → IDLE
```

- The `SIGINT/SIGTERM` handler only sets `g_stop`.
- Socket waits are sliced into 200 ms intervals and check `stop` each time; TLS `WANT_READ/WANT_WRITE` loops do the same.
- The main thread sets `t.stop` when the window ends, on fatal/stable/stop, then joins workers and the sampler.
- After each direction, the `dovalid` session is released best-effort with a 3 s timeout, independent of `stop`, to avoid leaking node sessions on cancellation.
- Cancellation returns state to `IDLE` and clears results; failures preserve results from completed directions.

Welford `stable` early termination requires at least 200 samples at 50 ms (10 s), so the default 10 s window usually ends at the deadline.

## 6. HTTP and TLS

- URLs allow only http/https; userinfo, invalid ports, and invalid hosts are rejected.
- Connection flow: cancellable background `getaddrinfo` → non-blocking `connect` → `poll(POLLOUT)`; DNS and all addresses share one 8 s overall deadline.
- Requests use `Connection: close`; headers are limited to 64 KiB.
- Small responses (control plane, `dovalid`) support chunked decoding; download data is counted as raw body bytes.
- TLS uses mbedTLS `VERIFY_REQUIRED`; `mbedtls_ssl_set_hostname` provides SNI and hostname verification, with CA defaulting to `/etc/ssl/certs/ca-certificates.crt`. BIO callbacks return `WANT_READ/WANT_WRITE` on `EAGAIN`, and the outer poll loop waits.
- HTTPS is used only for the control plane; node `dovalid` sessions and download/upload traffic use HTTP.
- The OpenWrt package always enables mbedTLS; the default native build uses `TLS=0`.
- `SIGPIPE` is ignored and sends use `MSG_NOSIGNAL`.
- Timeouts: control plane/`dovalid` 15 s, connect 8 s, transfer reads 10 s; each successful read/write resets the deadline.

## 7. Rates and Statistics

- Download: `globalAvg = total/elapsed`, `instant = delta/dt`; the Welford moving window uses `instant`.
- Upload: `instant` is replaced by `globalAvg` because confirmed bytes arrive in batches, matching Go `rateCapture`.
- Upload counts only payloads acknowledged with 2xx, matching Go `Confirmed` semantics.
- A 403 during download or upload immediately marks the phase fatal instead of waiting for the window to expire.
- EWMA = `ewmaMean*0.5 + movingAvg/n*0.5`; the final value is converted to Mbps with `*8/1e6`.
- The 1 s peak is tracked separately and included in the result, not the state file.

## 8. Security

- No shell strings are assembled; the C process only performs networking.
- Control-plane and node host/port values are validated; non-http(s) custom nodes are rejected.
- TLS never allows `VERIFY_NONE`; a missing CA fails startup with a clear error.
- Logs omit tokens, device identifiers, and full `dovalid` query strings; debug logs include only node host:port and lengths.
- JSON and HTTP headers/bodies are bounded; `strcpy/sprintf` are not used except through fixed-size `snprintf`.
- The state directory is `0700`, the file is `0600`, and replacement is atomic; state and logs live under `/tmp`.
- The rpcd plugin runs as root but exposes only `speedtest.status`, `start`, `stop`, and `backend`; the ACL limits access to logged-in users.
- Do not include tokens, device identifiers, or captured session URLs in public issues. Report security-sensitive findings privately to the maintainer.

## 9. Packaging and UI

- `speedtestd`: C package dynamically linked to mbedTLS; installs the binary, init script, and UCI defaults.
- `luci-app-speedtest`: `luci.mk` package with `PKGARCH=all`; installs the view, CSS, menu, ACL, and ucode plugin.
- The view root uses `position: fixed; inset: 0` with self-contained CSS; the back button uses `history.back()`.
- Polling: 250 ms while running, 2 s while idle; for the first 3 s after start it polls every 250 ms even if state is still `IDLE`, covering procd startup latency.

## 10. Size and Dependency Trade-offs

- Self-contained HTTP/JSON/MD5 avoids libcurl/json-c and reduces dependency and binary size.
- mbedTLS is dynamically linked; the local stripped x86_64 binary is 84 KB, while the OpenWrt target budget is ≤300 KB.
- No built-in 722-node table (about 282 KB of data); the first release depends on the control plane, which is the largest size/offline difference from the Go version.
- Compiler flags: `-Os -ffunction-sections -fdata-sections`, `--gc-sections -s`, stack protection, and `_FORTIFY_SOURCE=2`.
