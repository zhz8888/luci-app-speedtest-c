# speedtestd

CAICT（全球网测）测速后端的 C11 重写，供 OpenWrt 上的 LuCI 使用。目标是替代 Go 二进制、降低安装体积，并避开 OpenWrt 自带 Go 工具链版本过旧的问题。

方案与背景见参考仓库的 `docs/c_rewrite_plan.md`（本项目的设计依据）。

## 组成

```text
speedtestd/          C11 测量进程 speedtestd、procd 脚本、UCI 默认配置
luci/                LuCI 表盘视图、CSS、菜单、ACL、rpcd ucode 插件
tests/               单元测试、mock 节点、端到端测试、LuCI 渲染 harness
docs/                协议、架构、测试说明
Makefile.dev         本机构建/测试入口
```

两个子目录各自带有 OpenWrt Makefile，可把本仓库整体作为一个 feed 使用。

## 已实现

- 控制面 `getIpLocSP.php` / `mobilematch_many.php`，含 `dlcv2` → 厂商镜像的故障转移
- token 计算、`dovalid` 会话签发/释放，响应 `1-{uuid}` / `0` / `2` / `-1-` 完整映射
- HTTP 与 TCP 两种延迟探测（10 次、200 ms 间隔、4 s 超时）
- 多线程下载，按正文原始字节计数，1 s 峰值统计
- 自适应 multipart 上传：载荷 4 KB–4 MB、按请求耗时缩放，worker 1 逐步增加/回退
- 上传只统计收到 2xx 的“已确认字节”，与 Go 的 `Confirmed` 语义一致
- 250 ms 状态采样、Welford/EWMA 与 Go 公式对齐、状态 JSON 原子替换
- `SIGINT/SIGTERM` 取消：停止 worker、释放会话、状态回到 `IDLE`
- procd 生命周期、`rpcd-mod-ucode` 的 `speedtest.status/start/stop/backend`、LuCI 全屏表盘
- mbedTLS 可选编译，强制证书与主机名校验（OpenWrt 包默认启用）

## 未实现（首版范围外）

- speedtest.net / Ookla 后端（`backend=speedtest` 会被拒绝）
- ICMP 延迟探测
- 内置 722 节点表（控制面失败时直接报错）
- IPv6 优先、源地址绑定、代理、多节点并发测速
- 历史数据库、图表、定时任务

## 本机构建与测试

依赖：C11 编译器、pthread、GNU make、Python 3；TLS 构建还需要 mbedTLS 开发包。

```sh
make -f Makefile.dev            # build/speedtestd，无 TLS
make -f Makefile.dev test       # 单元测试
make -f Makefile.dev integration# mock 节点端到端测试
make -f Makefile.dev test-all   # 两者
make -f Makefile.dev size       # 去掉调试符号后的体积门禁（≤ 300 KB）
make -f Makefile.dev TLS=1      # 需要 libmbedtls-dev
```

Windows 上建议在 WSL（Ubuntu 24.04）中执行；本机验证即使用该方式。

## OpenWrt 打包

仓库布局符合 feed 约定：`speedtestd/` 与 `luci/` 各是一个包。

```sh
# 在 OpenWrt 源码树或 SDK 中
echo "src-link speedtest-c /path/to/luci-app-speedtest-c" >> feeds.conf
./scripts/feeds update speedtest-c
./scripts/feeds install -a -p speedtest-c

make menuconfig     # Network -> speedtestd
                    # LuCI -> Applications -> luci-app-speedtest
make package/speedtestd/compile V=s
make package/luci/compile V=s
```

依赖关系：

- `speedtestd`：`+libmbedtls +ca-bundle`（OpenWrt 的 `libmbedtls` 包同时提供 mbedtls/x509/crypto 三个库）
- `luci-app-speedtest`：`+luci-base +rpcd-mod-ucode +speedtestd`

`luci-app-speedtest` 使用 `luci.mk`，需要 LuCI feed（SDK 中先 `./scripts/feeds update luci`）。

## 运行

CLI：

```sh
speedtestd --control-url https://dlcv2.cnspeedtest.cn:8443 \
           --state /tmp/speedtest/state.json \
           --log /tmp/speedtest/run.log \
           --duration 10 --threads 0 --bandwidth 500
```

UCI（`/etc/config/speedtest`）：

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

```sh
/etc/init.d/speedtest start
/etc/init.d/speedtest stop
```

常用调试参数：

- `--custom-url 127.0.0.1:8080`：跳过控制面，直接测一个节点（仅 http）
- `--server <hostid>`：指定控制面返回的节点
- `--no-download` / `--no-upload`：跳过某一方向
- `--verbose`：调试日志（不会打印 token/IMEI）

退出码：`0` 成功，`1` 失败/取消，`2` 参数错误，`3` 已有实例在运行。

## 状态文件

`/tmp/speedtest/state.json`（目录 `0700`、文件 `0600`，每次用 `*.tmp` + `rename()` 原子替换）：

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

阶段：`IDLE → CONNECTING → PING → DOWNLOAD → UPLOAD → DONE`，任意阶段可进入 `FAILED`；取消回到 `IDLE`。

## ubus 接口

| 方法 | 参数 | 结果 |
| --- | --- | --- |
| `speedtest.status` | — | 状态对象，额外带 `installed` |
| `speedtest.start` | `backend`（可选） | `{ ok: true }` 或 `{ ok: false, error }` |
| `speedtest.stop` | — | `{ ok: true }` |
| `speedtest.backend` | `backend` | `{ ok: true }`；仅 `global` 可用 |

`status` 发现“阶段仍在运行但 PID 已不是 speedtestd”时，会把状态补成 `FAILED` 并写入 `failed_phase`。

ACL 只授予登录用户这四个方法与 `speedtest` UCI 配置的访问权。

## 设计说明

- 自写 HTTP/1.1 客户端，避免 libcurl；控制面小响应会解 chunked，下载路径只按原始正文计数
- TLS 使用 mbedTLS，`VERIFY_REQUIRED` + SNI，CA 默认 `/etc/ssl/certs/ca-certificates.crt`
- 一次性进程 + procd，不做常驻 daemon；C 进程不实现 ubus，由 ucode 插件做网关
- 上传 worker 从 1 开始，按确认速率提升；每个请求的载荷随耗时 500 ms/2 s 阈值翻倍或减半
- 最终速率使用与 Go 相同的 Welford 5 s 窗口 + EWMA（50 ms 采样）

更细的协议与模块说明见 [`docs/protocol.md`](docs/protocol.md) 与 [`docs/architecture.md`](docs/architecture.md)。

## 测试

```sh
make -f Makefile.dev test          # MD5/token/URL/JSON/Welford/状态文件
make -f Makefile.dev integration   # 完整测速、chunked、custom、取消、busy、拒绝
make -f Makefile.dev asan          # ASan + UBSan 单元测试
```

测试覆盖与未覆盖项见 [`docs/testing.md`](docs/testing.md)。

## CI

`.github/workflows/ci.yml` 在每次 push、PR 和手动触发时运行：

| Job | 内容 |
| --- | --- |
| `native` | JS/JSON/shell/Python 静态检查、`-Werror` 构建、单元、端到端、体积门禁 |
| `sanitizers` | ASan + UBSan 构建、单元、端到端（`detect_leaks=1`） |
| `tls` | 安装 `libmbedtls-dev`，`TLS=1` 构建、单元、端到端 |
| `openwrt` | 23.05.5 / 24.10.0 x86_64 SDK 构建两个包，上传 ipk/apk |

`openwrt` 依赖 `native` 通过；首次运行需下载 SDK 与 LuCI feed，通常 10–30 分钟。产物以 `openwrt-<release>-packages` 上传，保留 14 天。

## 与 Go 版本的关系

Go 实现保留为参考与回滚路径。C 版是 OpenWrt 专用后端，两者共享协议文档与测试向量；差异（无内置节点表、无 ICMP、403 快速失败等）记录在协议文档的“与 Go 的差异”一节。

## 许可

MIT，见 [`LICENSE`](LICENSE)。
