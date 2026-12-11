# 测试说明

## 1. 快速命令

```sh
make -f Makefile.dev test          # 单元测试
make -f Makefile.dev integration   # mock 节点端到端
make -f Makefile.dev test-all      # 两者
make -f Makefile.dev asan          # ASan + UBSan 单元测试
make -f Makefile.dev size          # 去符号后的体积门禁
```

测试依赖 Python 3（标准库即可）与 pthread；不需要网络。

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

- `native`：静态检查（JS/JSON/shell/Python）、`-Werror` 构建、单元、端到端、体积门禁
- `sanitizers`：ASan + UBSan 构建、单元、端到端（`detect_leaks=1`）
- `tls`：安装 `libmbedtls-dev` 后 `TLS=1` 构建、单元、端到端，覆盖 mbedTLS 分支
- `openwrt`：23.05.5 / 24.10.0 x86_64 SDK，构建 `speedtestd` 与 `luci-app-speedtest`，上传 ipk/apk

## 7. 尚未覆盖

| 项目 | 说明 |
| --- | --- |
| OpenWrt SDK 构建 | CI 已配置 x86_64 的 23.05.5/24.10.0 构建；本机未实际执行 |
| 真机/真实节点 | 未对 CAICT 生产节点跑精度对比（目标 ±5% / ping ±2 ms） |
| TLS 实际握手 | 本机无 mbedTLS 头文件；CI 会编译并跑 TLS 构建的集成测试，但未做真实 CA 握手 |
| ICMP / speedtest.net | 未实现 |
| 24 h soak / MIPS 性能 | 未执行 |
| 与 Go 的差分字节统计 | 仅 token 固定向量对齐；字节统计由 mock 语义验证 |

这些是发布前需要补的验收项，已在 README 与本文中明确。

## 8. 增加测试

- 纯函数/解析器：加 `tests/unit_tests.c` 用例；固定向量优先。
- 协议行为：优先扩展 `tests/mock_node.py` 的开关（如延迟、断流、chunked），再在 `tests/integration.py` 加场景。
- 新阶段/新后端：先在 mock 里实现最小响应，再写 C 侧，最后补差分断言。
