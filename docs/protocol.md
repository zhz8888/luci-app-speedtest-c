# C 版 CAICT 协议实现说明

本文记录 C 重写实际使用的请求、响应、统计口径与错误映射。协议来源为参考 Go 实现（`speedtest/caict/*.go`、`speedtest/request.go`）与设备抓包结论。

## 1. 控制面

默认地址：

```text
https://dlcv2.cnspeedtest.cn:8443
```

故障转移顺序（前一个失败才尝试下一个，成功后固定使用）：

```text
https://dlcv2.cnspeedtest.cn:8443
https://dlc.duoweisoft.com:8096
http://dlcv2.duoweisoft.com:8088
```

所有控制面请求：

```text
GET {base}/dataServer/...
User-Agent: Mozilla/5.0 (Windows NT 6.1; Trident/7.0; rv:11.0) like Gecko
Cache-Control: no-cache
Accept: */*
Connection: close
```

超时 15 s，响应上限 4 MiB。控制面小响应使用 chunked 解码；下载数据面不解码。

### 1.1 IP 定位

```text
GET {base}/dataServer/getIpLocSP.php?tag=ios&mac={device}
```

`mac` 是本地生成的设备号。响应为 `|` 分隔：

```text
ip|[国家,省,市,区,运营商]|operId|operName|cityCode
```

- 至少 4 段，第 1 段非空。
- 第 2 段按 JSON 字符串数组解析；解析失败时退化为单字符串。
- 数组超过 5 项时只保留前 5 项。

### 1.2 节点列表

```text
GET {base}/dataServer/mobilematch_many.php
    ?ip={outer_ip}&network=4&province={省}&city={市}
    &wifioper={运营商}&mobileoperid=&ipv6={0|1}
    &model=iphone&pkg=com.cnspeedtest.globalspeed
```

- `ipv6=1` 当出口 IP 含 `:`。
- 响应是 JSON 数组，每个节点至少使用：`hostid`、`hostname`、`hostip`、`port`、`pname`、`city`（缺失时回退 `location`）、`oper`（缺失时回退定位运营商）。
- `hostip` 去掉 `[]` 后必须是合法 IPv4/IPv6/域名；`port` 必须是 1–65535。
- 按 `hostid` 与 `host:port` 双重去重，最多保留 1024 个。

### 1.3 过滤、评分与探测

- 过滤：运营商/省包含匹配，城市匹配 `city` 或 `hostname`（大小写不敏感），关键字匹配 id/名称/省/市/运营商/IP。
- 评分与 Go 一致：省 +1、运营商 +2、城市 +4；按分数降序、原始顺序稳定排序，取前 20。
- 每个候选各做一次探测（HTTP `GET /` 或 TCP 握手，4 s 超时），失败丢弃，按延迟升序。
- 默认取前 3 个作为回退候选（`--fallback`）。

## 2. Token 与设备号

设备号：`TS` + 16 位大写十六进制（8 个随机字节）。

```text
h1 = md5("model=" + model + "&imei=" + device)
h2 = md5("stime=" + unixSeconds + "&band=" + bandwidth + "&rand=12345555")
token = md5(h1_hex_lowercase + h2_hex_lowercase)
```

- `model=iphone`，`pkg=com.cnspeedtest.globalspeed`，`bandwidth` 默认 500。
- MD5 输出小写十六进制。
- 固定向量（与 Go `caict.ComputeToken` 一致）：

```text
model=iphone
device=TS0123456789ABCDEF
time=1700000000
bandwidth=500
token=d70ffad3a2a8c761f2a2d055de1fdbf4
```

单元测试逐字节校验该向量。

## 3. 会话签发与释放

### 3.1 签发

```text
GET http://{hostip}:{port}/speed/dovalid
    ?key=&flag=true&bandwidth={bw}&model=iphone&imei={device}
    &time={unix}&token={token}&pkg=com.cnspeedtest.globalspeed
```

`key` 为空表示入队签发。15 s 超时，响应上限 4 KiB。

| 响应 | 含义 | C 版处理 |
| --- | --- | --- |
| `1-{uuid}`（标准 8-4-4-4-12） | 成功 | 保存 UUID 与本次 `time` |
| `0` / `0-` | 节点忙 | 尝试下一个候选 |
| `2` / `2-` | 要求重试 | 500 ms 后重试一次 |
| `-1` / `-1-` | 拒绝 | 尝试下一个候选 |
| 其他 | 协议错误 | 失败并记录 |

下载的 `r` 参数复用签发时的 `time`。

### 3.2 释放

```text
POST http://{hostip}:{port}/speed/dovalid?key={uuid}
Content-Type: application/x-www-form-urlencoded
Content-Length: 0
```

独立 3 s 超时，best-effort；失败只写调试日志。取消/失败/成功路径都会释放。

## 4. 下载

```text
GET /speed/File(1G).dl?r={time}&key={uuid} HTTP/1.1
Accept: */*
Connection: close
User-Agent: Mozilla/5.0 (Windows NT 10.0; WOW64) ... Chrome/100.0.4896.60 ...
Host: {hostip}:{port}
```

- 每个 worker 循环：新建连接 → 请求 → 读到 EOF/窗口结束 → 关闭 → 再请求。
- 接受状态码 200–399；403 立即置 “fatal”，停止整个阶段；其他 4xx/5xx 让该 worker 退出。
- 正文按 **原始字节** 计数（不解析 chunked 框架），状态行与头部不计入。真实节点使用 `Content-Length`，此口径与 Go 一致。
- 默认 worker 数：`--threads` 为 0 时取 CPU 核数（上限 8）；可用 `--threads` 覆盖。
- 1 s 窗口统计峰值；50 ms 采样、250 ms 写状态。
- 结束时若总字节为 0：403 → `rejected`；其他非 200 状态 → 记录 HTTP 码；否则 `no data`。

## 5. 上传

### 5.1 请求

```text
POST /speed/doAnalsLoad.do HTTP/1.1
Key: {uuid}
Content-Type: multipart/form-data;boundary=00content0boundary00
User-Agent: Dalvik/1.6.0 (Linux; U; Android 4.2.2; GT-I9505 Build/JDQ39)
Cache-Control: no-cache
Charset: UTF-8
Accept: */*
Content-Length: {prefix + payload + suffix}
Connection: close
Host: {hostip}:{port}
```

正文：

```text
--00content0boundary00
Content-Disposition: form-data; name="upload"; filename="SPEED_{random}"
Content-Type: application/octet-stream

{0xAA repeated payload}
--00content0boundary00--
```

- 载荷是共享的 64 KiB `0xAA` 缓冲区，按请求大小分块 `send()`，不按请求分配大内存。
- 发送时逐块累计 `payload_sent`（进入内核的载荷字节）；只有收到 2xx 且整段正文发送完成，才把该请求载荷累计到 `confirmed`。
- 请求失败（EPIPE/ECONNRESET/超时）不计确认字节，worker 继续下一个请求；403 立即置 fatal。
- 状态里 `upload_mbps` 来自以 `confirmed` 为基础的 EWMA，与 Go 的 `Confirmed` 语义一致。

### 5.2 载荷自适应

初始 4 KiB，按每个请求的耗时调整（与 Go 的 `ObserveUploadRequest` 一致）：

| 条件 | 下一页载荷 |
| --- | --- |
| 请求耗时 < 500 ms | 翻倍（上限 4 MiB） |
| 请求耗时 > 2 s | 减半（下限 4 KiB） |
| 其他 | 不变 |

并发请求会读到同一个 size；翻倍使用 CAS，减半只降不升。

### 5.3 worker 自适应

- 起始 active = 1，上限 = `--threads`（0 时 CPU 核数，上限 8/16），按第 5.3 节逐步增加。
- 每秒用 `confirmed` 增量计算速率：
  - `best=0` 或 `rate > best*1.05`：`best=rate`，active +1（未到上限）。
  - `active>1 && (rate < best*0.85 || backlog > active*2 MiB)`：按比例回退，公式与 Go `reducedUploadWorkerCount` 相同：
    ```text
    factor = 1
    if rate < best*0.85: factor = min(factor, rate/best)
    if backlog > active*2MiB: factor = min(factor, active*2MiB/backlog)
    target = ceil(active*factor)，至少 1，且至少减 1
    ```
- `backlog = payload_sent - confirmed`（负数按 0）。

## 6. 延迟

- HTTP 模式：`GET /`，10 次，间隔 200 ms，单次 4 s 超时，状态码 < 500 视为成功。
- TCP 模式：TCP 握手时间。
- 统计：均值、最小、最大、抖动（相邻成功样本差值绝对值的均值）、丢包率（失败次数/尝试次数）。
- 全部失败时 `ping_ms = -1`，`loss = 100%`。

首版不实现 ICMP。

## 7. 状态与 ubus

状态文件字段见 [`configuration.md`](configuration.md)，ubus 方法见 [`luci.md`](luci.md)。C 进程只写 `/tmp/speedtest/state.json`；ucode 插件读取并把“阶段运行中但 `/proc/<pid>/comm` 不是 speedtestd”补成 `FAILED`。修复前会重读状态，只有快照未变化时才通过独立临时文件原子写回，避免覆盖并发完成的最终结果。

## 8. 错误映射

| 场景 | 结果 |
| --- | --- |
| dovalid `-1-` / 下载或上传 403 | `rejected` |
| dovalid `0` | 尝试下一节点 |
| dovalid `2` | 重试一次，再失败则下一节点 |
| 下载 0 字节 | `no data`，`failed_phase=DOWNLOAD` |
| 上传 0 确认字节 | `no data`，保留下载结果，`failed_phase=UPLOAD` |
| 控制面失败 | `failed`，错误信息不含 token/URL 查询串 |
| 取消 | worker 退出、释放会话、状态 `IDLE` |

候选切换规则：只有“尚未交付任何字节”时才按延迟尝试下一个候选；下载已产生字节后，后续失败不再换节点。

## 9. 与 Go 实现的差异

| 项目 | Go 参考 | C 版 |
| --- | --- | --- |
| 内置 722 节点表 | 有 | 无，控制面失败直接报错 |
| speedtest.net | 不支持 | 不支持（`backend=speedtest` 拒绝） |
| ICMP | 支持 | 未实现 |
| 控制面 HTTPS | Go 标准库 | mbedTLS，`VERIFY_REQUIRED` + SNI |
| 下载 chunked | Go 解码 | 数据面按原始字节计数（真实节点用 Content-Length） |
| 403 | worker 退出，阶段等窗口结束 | 立即 fatal，快速失败 |
| dovalid `2` | 返回错误 | 重试一次 |
| 上传 worker 初始值 | min(workerLimit, NumCPU) | 1（按第 5.3 节逐步增加） |
| 节点表故障转移 | 内置表回退 | 仅控制面镜像 |
| 状态接口 | 无 | `/tmp/speedtest/state.json` + ubus |

## 10. 固定向量与测试

- token：见第 2 节。
- 控制面 IP 样例：`192.0.2.10|["中国","辽宁","","","联通"]|2|联通|34447`。
- mock 节点会逐字节校验 `flag/model/imei/time/bandwidth/token/pkg`，任何不一致返回 `-1-`；集成测试要求 `tokens_bad == 0`。
- mock 会统计签发/释放次数与上传载荷字节，用来验证会话生命周期与“确认上传”口径。

---

# C CAICT Protocol Implementation

This document records the requests, responses, accounting rules, and error mapping actually used by the C rewrite. The protocol is based on the reference Go implementation (`speedtest/caict/*.go`, `speedtest/request.go`) and device packet captures.

## 1. Control Plane

Default address:

```text
https://dlcv2.cnspeedtest.cn:8443
```

Failover order, trying the next base only after a failure and keeping the successful base for the rest of the run:

```text
https://dlcv2.cnspeedtest.cn:8443
https://dlc.duoweisoft.com:8096
http://dlcv2.duoweisoft.com:8088
```

All control-plane requests:

```text
GET {base}/dataServer/...
User-Agent: Mozilla/5.0 (Windows NT 6.1; Trident/7.0; rv:11.0) like Gecko
Cache-Control: no-cache
Accept: */*
Connection: close
```

The timeout is 15 s and the response limit is 4 MiB. Small control-plane responses use chunked decoding; download data is not decoded.

### 1.1 IP Lookup

```text
GET {base}/dataServer/getIpLocSP.php?tag=ios&mac={device}
```

`mac` is the locally generated device ID. The response is `|`-delimited:

```text
ip|[country,province,city,district,operator]|operId|operName|cityCode
```

- At least 4 fields are required, and the first field must be non-empty.
- The second field is parsed as a JSON string array; if parsing fails, it is treated as one string.
- If the array has more than 5 items, only the first 5 are kept.

### 1.2 Node List

```text
GET {base}/dataServer/mobilematch_many.php
    ?ip={outer_ip}&network=4&province={province}&city={city}
    &wifioper={operator}&mobileoperid=&ipv6={0|1}
    &model=iphone&pkg=com.cnspeedtest.globalspeed
```

- `ipv6=1` when the egress IP contains `:`.
- The response is a JSON array. Each node uses at least `hostid`, `hostname`, `hostip`, `port`, `pname`, `city` (falling back to `location`), and `oper` (falling back to the lookup operator).
- After removing `[]`, `hostip` must be a valid IPv4/IPv6 address or hostname; `port` must be 1–65535.
- Nodes are deduplicated by both `hostid` and `host:port`, keeping at most 1024 entries.

### 1.3 Filtering, Scoring, and Probing

- Filtering: operator/province use substring matching; city matches `city` or `hostname` case-insensitively; keyword matches id/name/province/city/operator/IP.
- Scoring matches Go: province +1, operator +2, city +4. Results are sorted by descending score with stable original order, keeping the first 20.
- Each candidate is probed once (HTTP `GET /` or TCP handshake, 4 s timeout). Failures are dropped and the rest are sorted by ascending latency.
- The first 3 become fallback candidates by default (`--fallback`).

## 2. Token and Device ID

Device ID: `TS` + 16 uppercase hex digits (8 random bytes).

```text
h1 = md5("model=" + model + "&imei=" + device)
h2 = md5("stime=" + unixSeconds + "&band=" + bandwidth + "&rand=12345555")
token = md5(h1_hex_lowercase + h2_hex_lowercase)
```

- `model=iphone`, `pkg=com.cnspeedtest.globalspeed`, and `bandwidth` defaults to 500.
- MD5 output is lowercase hexadecimal.
- Fixed vector, matching Go `caict.ComputeToken`:

```text
model=iphone
device=TS0123456789ABCDEF
time=1700000000
bandwidth=500
token=d70ffad3a2a8c761f2a2d055de1fdbf4
```

Unit tests validate this vector byte by byte.

## 3. Session Issue and Release

### 3.1 Issue

```text
GET http://{hostip}:{port}/speed/dovalid
    ?key=&flag=true&bandwidth={bw}&model=iphone&imei={device}
    &time={unix}&token={token}&pkg=com.cnspeedtest.globalspeed
```

An empty `key` requests a new session. The timeout is 15 s and the response limit is 4 KiB.

| Response | Meaning | C Implementation |
| --- | --- | --- |
| `1-{uuid}` (canonical 8-4-4-4-12) | Success | Save the UUID and this `time`. |
| `0` / `0-` | Node busy | Try the next candidate. |
| `2` / `2-` | Retry requested | Retry once after 500 ms. |
| `-1` / `-1-` | Rejected | Try the next candidate. |
| Other | Protocol error | Fail and record the error. |

The download `r` parameter reuses the issuance `time`.

### 3.2 Release

```text
POST http://{hostip}:{port}/speed/dovalid?key={uuid}
Content-Type: application/x-www-form-urlencoded
Content-Length: 0
```

Release is best-effort with an independent 3 s timeout; failures are written only to the debug log. It runs on cancellation, failure, and success paths.

## 4. Download

```text
GET /speed/File(1G).dl?r={time}&key={uuid} HTTP/1.1
Accept: */*
Connection: close
User-Agent: Mozilla/5.0 (Windows NT 10.0; WOW64) ... Chrome/100.0.4896.60 ...
Host: {hostip}:{port}
```

- Each worker loops: open a connection → send a request → read until EOF/window end → close → repeat.
- Status codes 200–399 are accepted. A 403 immediately sets `fatal` and stops the phase; other 4xx/5xx responses make that worker exit.
- The body is counted as **raw bytes** without decoding chunked framing; status lines and headers are excluded. Real nodes use `Content-Length`, matching the Go accounting rule.
- Default worker count: when `--threads` is 0, use the CPU count capped at 8; `--threads` can override it.
- A 1 s window tracks the peak; sampling runs every 50 ms and state is written every 250 ms.
- If total bytes are 0 at the end: 403 → `rejected`; another non-200 status → record the HTTP code; otherwise → `no data`.

## 5. Upload

### 5.1 Request

```text
POST /speed/doAnalsLoad.do HTTP/1.1
Key: {uuid}
Content-Type: multipart/form-data;boundary=00content0boundary00
User-Agent: Dalvik/1.6.0 (Linux; U; Android 4.2.2; GT-I9505 Build/JDQ39)
Cache-Control: no-cache
Charset: UTF-8
Accept: */*
Content-Length: {prefix + payload + suffix}
Connection: close
Host: {hostip}:{port}
```

Body:

```text
--00content0boundary00
Content-Disposition: form-data; name="upload"; filename="SPEED_{random}"
Content-Type: application/octet-stream

{0xAA repeated payload}
--00content0boundary00--
```

- The payload is a shared 64 KiB `0xAA` buffer, sent in chunks according to the request size; no large per-request allocation is made.
- `payload_sent` is incremented chunk by chunk for bytes handed to the kernel. A request contributes to `confirmed` only after the full body is sent and a 2xx response is received.
- Failed requests (EPIPE/ECONNRESET/timeout) add no confirmed bytes; the worker continues with the next request. A 403 immediately sets `fatal`.
- `upload_mbps` in state comes from an EWMA over `confirmed`, matching Go `Confirmed` semantics.

### 5.2 Payload Adaptation

The initial payload is 4 KiB and is adjusted by request duration, matching Go `ObserveUploadRequest`:

| Condition | Next Payload |
| --- | --- |
| Request duration < 500 ms | Double, capped at 4 MiB. |
| Request duration > 2 s | Halve, with a 4 KiB minimum. |
| Otherwise | Unchanged. |

Concurrent requests read the same size. Growth uses CAS; shrinking only decreases the value.

### 5.3 Worker Adaptation

- Initial active count is 1; the cap is `--threads` (CPU count when 0, capped at 8/16).
- Every second, the rate is computed from the `confirmed` delta:
  - `best=0` or `rate > best*1.05`: set `best=rate` and increase active by 1 if below the cap.
  - `active>1 && (rate < best*0.85 || backlog > active*2 MiB)`: reduce proportionally using the same formula as Go `reducedUploadWorkerCount`:
    ```text
    factor = 1
    if rate < best*0.85: factor = min(factor, rate/best)
    if backlog > active*2MiB: factor = min(factor, active*2MiB/backlog)
    target = ceil(active*factor), at least 1 and at least one lower
    ```
- `backlog = payload_sent - confirmed`, clamped to 0.

## 6. Latency

- HTTP mode: `GET /`, 10 probes, 200 ms apart, 4 s timeout each; status < 500 counts as success.
- TCP mode: TCP handshake time.
- Statistics: mean, min, max, jitter (mean absolute difference between successive successful samples), and loss (failures/attempts).
- If all probes fail, `ping_ms = -1` and `loss = 100%`.

ICMP is not implemented in the first release.

## 7. State and ubus

State-file fields are documented in [`configuration.md`](configuration.md), and ubus methods in [`luci.md`](luci.md). The C process writes only `/tmp/speedtest/state.json`; the ucode plugin reads it and changes a phase that is still running but whose `/proc/<pid>/comm` is not `speedtestd` to `FAILED`. Before repairing, it rereads the state and writes back atomically through a separate temporary file only when the snapshot is unchanged, avoiding overwriting a concurrently completed final result.

## 8. Error Mapping

| Scenario | Result |
| --- | --- |
| dovalid `-1-` / download or upload 403 | `rejected` |
| dovalid `0` | Try the next node. |
| dovalid `2` | Retry once, then try the next node if it fails again. |
| Download with 0 bytes | `no data`, `failed_phase=DOWNLOAD`. |
| Upload with 0 confirmed bytes | `no data`, preserve the download result, `failed_phase=UPLOAD`. |
| Control-plane failure | `failed`; the error excludes tokens and URL query strings. |
| Cancellation | Workers exit, the session is released, state becomes `IDLE`. |

Candidates are switched in latency order only while no bytes have been delivered. After download produces bytes, later failures do not switch nodes.

## 9. Differences from the Go Implementation

| Item | Go Reference | C Version |
| --- | --- | --- |
| Built-in 722-node table | Yes | No; control-plane failure is reported directly. |
| speedtest.net | Unsupported | Unsupported (`backend=speedtest` is rejected). |
| ICMP | Supported | Not implemented. |
| Control-plane HTTPS | Go standard library | mbedTLS, `VERIFY_REQUIRED` + SNI. |
| Chunked download | Decoded | Data plane counts raw bytes; real nodes use Content-Length. |
| 403 | Worker exits and the phase waits for the window | Immediately fatal; fails fast. |
| dovalid `2` | Returns an error | Retries once. |
| Initial upload workers | min(workerLimit, NumCPU) | 1, increased gradually as described in section 5.3. |
| Node-table failover | Built-in table fallback | Control-plane mirrors only. |
| State interface | None | `/tmp/speedtest/state.json` + ubus. |

## 10. Fixed Vectors and Tests

- Token: see section 2.
- Control-plane IP sample: `192.0.2.10|["中国","辽宁","","","联通"]|2|联通|34447`.
- The mock node validates `flag/model/imei/time/bandwidth/token/pkg` byte by byte and returns `-1-` on any mismatch; integration tests require `tokens_bad == 0`.
- The mock counts issued/released sessions and uploaded payload bytes to validate session lifecycle and confirmed-upload accounting.
