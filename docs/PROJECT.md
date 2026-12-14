# lsx-transfer 项目文档

[第一次互传和「能看到但传不了」的逐步排查](USER_GUIDE.md)

这份文档面向两类读者：**想立刻用起来的人**，请按顺序读「这是什么」到「网络和故障排查」；**想参与开发或自己打包的人**，从「代码结构」往后看。两段之间没有依赖，按需取用。

## 这是什么

lsx-transfer 是一个跑在局域网里的传输工具：桌面版用 Qt 6 写的，负责日常的点对点互传；CLI 负责脚本化和无图形环境的场景。两者共用同一套传输核心。

它解决的问题很具体——两台互相信任的电脑之间，文件和文本的搬运不应该经过任何第三方。所以它的安全模型是**共享密钥**：你在一台设备上生成密钥，手工分发到另一台，之后所有传输会话都基于这个密钥做 HMAC 认证。没有服务器，没有账号，没有中转。

支持的内容和边界，先说清楚：

- **能传**：批量普通文件（每批至多 10,000 个）、文本剪贴板（单次 256 KiB）。
- **默认行为**：文件和剪贴板内容用 AES-256-CBC 加密；会话建立后的传输帧做 HMAC-SHA256 认证，即使你关掉内容加密，认证也不会关。
- **断点续传**：传输中断后，用同一发送端配置、按同样顺序重发内容相同的文件，接收端会报告已有进度，从断点继续。
- **历史记录**：每次传输的摘要（方向、对端、大小、结果）存进本地 SQLite，方便对账。

本次合并版本为 v1.3.0，发布目标为 Windows x64 与 Manjaro x86_64。v1.1.0 的 Windows 互传曾在 VirtualBox Windows 10 客体中验收；本次诊断、配置和传输修复需分别按下文测试步骤重新验证。新增连接诊断和 CLI JSON 均为客户端功能，不修改 v1 传输协议。

## 第一次使用（桌面版走查）

以下假设两台电脑在同一个可信、可互访的局域网里。无需互联网，也不以 ping 作为判断依据：实际传输端口和应用响应更有用。

### 第 1 步：两端启动，生成密钥

两端都启动应用。在任意一端点「设置」→「共享密钥」一行的「生成」和「复制」，把生成的 Base64 字符串复制下来。已有一端配好时直接复制，不要重生成。这条密钥是整个信任模型的根：**谁拿到它，谁就能伪装成你**。所以别走群聊，别提交进 git，别贴进 issue。我的习惯是当面或者通过加密渠道传。

把它粘贴到另一端设置的同一位置，两端都保存。保存时顺带检查设备名（对方列表里显示的就是它）、接收目录和端口。

### 第 2 步：等设备出现，或者直连

正常情况下，两端会通过 UDP 广播自动发现对方（端口 45678）。设备列表是空的？点「刷新」；还不行，看后面的「网络和故障排查」。

等不及广播，或者跨网段时，用「IP 直连」：在对端点「本机地址」看它的 IPv4 和端口，填进来。

同一设备的多个网卡地址分行显示。若同一地址和端口出现不同身份，请先按[手册](USER_GUIDE.md#第一次互传)核对实际设备 ID，不能仅靠名称或公告先后决定。

在发送端选中设备，点击「测试连接」。通过仅说明 TCP 连接和 v1 初始握手有响应，尚未验证设备身份、密钥、写盘或 HRUFT。先用 TCP 传一个小文件。若实际传输异常，双击「传输队列」中的对应行看阶段和建议。

### 第 3 步：发送文件

选中设备，点「发送文件」或把文件拖进窗口。这时会弹出「确认发送文件」预览。别嫌它烦，这个对话框是我特意加的，因为发错人比发失败糟糕得多：

1. **发给谁？** 核对设备名和 IPv4 地址、端口。如果选中的设备过期了，程序会取消选中而不是改选别的设备；如果确认期间对端变了，本次直接不发送。
2. **发什么？** 预览列出前 12 项的文件名和大小，更多文件会显示「另有 N 项」。注意总数——没列出的文件也在这一批里。想逐一过目就拆小批。
3. **发不发？** 点「确认发送」后程序还会在后台复核整批文件的大小和修改时间，变了会刷新预览让你重新确认。复核过了才进队列。

几个容易踩的坑：所有文件会放进接收端的同一个批次目录，**不保留你本地的目录层次**；不同文件夹里的同名文件会被预检拒绝，先改名或者分批。拖放只接受复制，不会请求移动你的源文件。

### 第 4 步：接收与确认

接收端默认逐次弹窗确认。嫌烦的话，可以在设置里允许「自动接收共享密钥已验证的设备」——注意这只对持有相同密钥的设备生效。

接收端把文件写进暂存目录，全部 SHA-256 校验通过后，批次才会出现在正式子目录里。**暂存目录里的东西别手删**：批次发布时会检查暂存内容，多出来的文件会被拒绝，先人工核对再处理。

### 第 5 步：剪贴板

「发送剪贴板」把当前文本剪贴板发给对端（256 KiB 上限）。剪贴板不走文件预览，也永远走 TCP，不受弱网模式影响。

### 传输结果怎么看

「传输队列」显示当次进度；「历史记录」是跨会话的账本。两个状态值值得单独解释：

- 接收端提示 `committed_unconfirmed`：**文件已经落地**，只是最终回执没送到发送端。不用重发。
- 发送端提示 `unconfirmed`：**不知道对方收没收到**。先问对方，或者把同一批文件按原顺序重发一遍核验（断点续传会告诉你哪些已存在）。

`partial` 只表示传输未完成。接收端的 `storage/file_io_failed` 指向本机 I/O，`storage/published_conflict` 表示原批次与本次请求不一致；前者先确认权限、空间和配额，后者优先保留并核对原件，另用空目录接收。对端看到的仍可能是概括性的 `peer_failed`，不是让你删除旧批次的指令。

如果提示历史写入失败，以传输本身的确认状态为准，别只因为历史里没记录就重发。

### 发送前核对文件的更多细节

预览只在后台读文件属性，不读正文、不先算摘要、不遍历目录——所以大文件秒开。但代价是：如果文件包含目录、非普通文件、不存在、拿不到大小或修改时间，或者累计超过上限，预览会标「总大小未知」，此时「确认发送」不可用，请取消后重新选择。括号里的「已统计」只是可用文件的小计。

预览不是快照。确认之后文件仍可能被别的程序改掉，发送时会再检查一遍，发现变化就中止——这是故意的，传一半的旧文件比传失败更糟。

## 命令行

CLI 适合批量收发和读取结构化结果。它没有桌面确认弹窗；剪贴板走标准输入输出，不会自动连接系统剪贴板。

先看一遍命令全景：

```sh
# 在一端生成密钥，另一端从标准输入粘贴同一密钥
./build/lsx-transfer-cli --generate-key
./build/lsx-transfer-cli --set-key

# 在接收端执行
./build/lsx-transfer-cli --listen --accept "$HOME/Downloads/received"

# 从发送端执行：请把示例地址和端口换成实际接收端的值，逐行检查结果
./build/lsx-transfer-cli --test-connection 192.168.1.25 45679
./build/lsx-transfer-cli --send 192.168.1.25 45679 "报告.pdf" "图片.png"
printf '%s' '局域网剪贴板' | ./build/lsx-transfer-cli --clipboard 192.168.1.25 45679

# 诊断
./build/lsx-transfer-cli --discover "Manjaro" 45679
./build/lsx-transfer-cli --history
./build/lsx-transfer-cli --selftest
./build/lsx-transfer-cli --version
```

几条经验：

- `--listen --accept` 打开自动接收，只对已认证请求生效。接收剪贴板时文本走标准输出，日志走标准错误——自动化脚本请守住这条边界，别用 `2>&1` 搅在一起。
- `--listen --framed` 让每条收到的剪贴板变成「4 字节大端长度 + 原文」，没有结尾换行。写解析器的人会感谢这个设计。
- `--discover` 用于排查地址。设备改名、换 IP、换端口或离线一段时间后重新出现时，会再打印一行。同一台电脑有两张网卡时，可能看到两个地址。看到设备名不代表共享密钥已匹配。
- `--history` 默认显示最近 100 条，每条记录占一行，按制表符分为开始时间（毫秒）、方向、状态、设备名、IP、文件数、总字节数和错误提示。字段内部的制表符、换行等显示为空格，数据库原文不变。历史库打不开时，`--history` 会报错并返回非零；收发操作仍会继续。连续写入失败只在标准错误提醒一次，后续传输会重试写入自己的记录，不会补录之前的失败项。
- `--no-discovery` 关广播但保留直连；`--loopback-only` 只听本机回环，连广播一起关。调试脚本我永远用后者，不会把测试数据广播到同事的机器上。
- 路径以 `-` 开头时用 `--` 结束选项：`--send 127.0.0.1 45679 -- -notes.txt`。显式传给 CLI 的相对路径按当前工作目录解析。
- CLI 发送文件用配置的 `[transfer] transport`。若与桌面版使用同一份配置，新启动的 CLI 也会读取桌面版保存的设置。

### 测试单台设备

用 `--test-connection IP PORT [--json]` 检查指定接收端的传输端口。先建立 TCP，再用随机数发起 v1 初始握手、等待 Challenge。这两步各有约 5 秒的超时限制。命令不载入本地配置、不发送身份或传输请求，也不要求接收确认或写入传输历史。旧接收端可能在标准错误记录对端提前断开。测试通过也不能证明密钥相同、文件可写、UDP 可用或远端可信。

加上 `--json` 时标准输出是一行 JSON。字段：`version=1`、`kind=connection`、`ok`（布尔）、`status`（`ok` / `failed` / `invalid_arguments`）、`stage`（`target` / `connect` / `handshake`）、`code`、`message`、`hint`。脚本判断退出码和稳定字段，不要匹配提示文本。测试通过为 0（`code=challenge_ok`），运行失败为 1，地址、端口或参数有误为 2。不要把这组退出码和字段用于发送命令。

### 脚本读取发送结果

需要程序化判断发送结果时，给单次 `--send` 或 `--clipboard` 加 `--json`（放在端口后、文件列表前）：

```sh
# 文件批次。文件名以 - 开头时，--json 写在独立的 -- 前面。
./build/lsx-transfer-cli --send 192.168.1.25 45679 --json -- "报告.pdf" "-补充.txt"

# 文本从标准输入读入。发送端不弹窗；对方仍按自身设置决定是否接收。
printf '%s' '构建完成' | ./build/lsx-transfer-cli --clipboard 192.168.1.25 45679 --json
```

发送命令的标准输出是一行 JSON。传输阶段和排查建议如有提供，会写到标准错误；不要用 `2>&1` 合并。发送成功示例：

```json
{"version":1,"kind":"files","ok":true,"status":"ok","confirmation":"confirmed","file_count":2,"total_bytes":7}
```

| 字段 | 如何解释 |
| --- | --- |
| `version`、`kind` | 结果格式版本固定为 1（不是程序版本）。`files` 或 `clipboard`。 |
| `ok`、`status` | `ok` 即已确认。`invalid_arguments` 参数错，`preflight_error` 准备失败，`failed` 发送失败，`partial` 中途未完成，`unconfirmed` 最终确认不明。 |
| `confirmation` | `confirmed` 成功；`unknown` 对方可能已收到；`none` 没有成功确认。 |
| `file_count` | 请求发送的文件数（剪贴板为 0，参数无效为 `null`）。不是对端实际保存数。 |
| `total_bytes` | 清单总字节数或剪贴板输入字节数。不是已发送量；未知或剪贴板超限时为 `null`。 |

写脚本时记住三条纪律：**同时检查退出码和 JSON**；**不要自动重发剪贴板**（重放一段文本给对方，比少发一段更难解释）；**JSON 写入失败**（标准错误有提示）时先核对对端再决定重试，那条提示是故意的——宁可让你多问一句，不让脚本盲目重试。JSON 本身不含路径、设备、密钥、批次标识或剪贴板正文，但分享标准错误前仍应检查。

`--clipboard` 只在标准输入正常结束时才发送；空输入和读取失败是两回事，后者不发送。`--set-key` 期望 44 个标准 Base64 字符（32 字节密钥），别带引号或空格。若原有 `shared_key_b64` 格式损坏，先备份配置，再显式使用 `--set-key` 通过标准输入替换；其他字段仍须有效。正常收发不会跳过密钥校验。接收端 `[auth/auth_failed]` 为限频提示，不能据此认定具体发送者。

## 配置和数据

Linux 默认数据目录是 `$XDG_DATA_HOME/lsx-transfer`（未设置时 `~/.local/share/lsx-transfer`），Windows 是 `%APPDATA%\lsx-transfer`。里面有三样东西：`settings.ini`（配置）、`history.db`（历史）、`received/`（默认接收目录）。配置文件可以用 `LSX_TRANSFER_CONFIG` 环境变量另指路径——同机跑两个实例演示时请同时指定不同端口、接收目录和历史路径。只改配置路径不会隔离默认数据目录。

| 配置项 | 默认值或作用 |
| --- | --- |
| `[device] name / tcp_port` | 本机主机名 / 45679 |
| `[device] id` | 首次启动生成，供设备识别及续传 |
| `[transfer] transport` | `tcp`，也可设为 `hruft` |
| `[transfer] chunk_size / max_parallel` | 262144 字节（1–262144）/ 3 个并发（1–32） |
| `[transfer] auto_accept / compression` | `false` / `deflate`，压缩也可设为 `gzip` |
| `[transfer] destination` | 默认数据目录下的 `received/` |
| `[security] require_encryption / shared_key_b64` | `true` / 两端相同的 32 字节 Base64 密钥 |
| `[history] db_path` | 默认数据目录下的 `history.db` |

请用 UTF-8 保存 INI，带或不带 BOM 都能读取。保存时保留原有的 BOM 选择。无实际改动时不重写文件；有改动或补全设备 ID 时会重新排版，可能改变注释、换行和空格。

手工编辑配置前要知道的三件事：

1. **路径**：`destination`、`db_path` 支持 `~` 开头；相对路径按 INI 文件的父目录解析。POSIX 下遇到 `符号链接/..`，交给文件系统逐级解析，不提前把两段抵消。若曾使用这类配置，升级前请核对实际收件位置和数据库位置；建议改用无歧义的绝对路径。旧配置如果依赖启动目录，先写回绝对路径——程序不会自动搬迁历史库或已接收文件。
2. **端口 45678 被发现服务占了**，不能新选；历史配置里带着这个端口的只允许继续用 TCP。
3. **编码标记**：名字或路径里带前后空格、` #`、` ;` 这类可能被 INI 解析器吃掉的字符时，字段旁边会出现 `<字段名>_encoding = base64`。手工改回原文时把这个标记一并删掉。注意 Base64 是转义不是加密。

端口、分块大小和并发数建议用不带前导零的十进制整数。比如 64 KiB 写成 `chunk_size=65536`，不要写成 `64KB`；旧配置的前导零按八进制解释。开关建议写 `true`/`false`，也兼容 `yes`/`no`、`on`/`off` 和 `1`/`0`。格式错误时，程序会指出具体字段，不会擅自改写配置。

保存时旁边会出现一个 `.lock` 文件，是正常的锁辅助文件，不用清理。同一字段的修改有冲突、或设备 ID 变了，程序会拒绝保存让你重新加载。如果你在输入 `--set-key` 时另一个实例换了密钥，请先核对双方设置，不要盲目重试。历史库只存摘要，不含剪贴板正文；迁移机器不用动它。**共享密钥按敏感信息对待。**

## 文件传输模式

| 模式 | 适用情况 | 接收端要求 |
| --- | --- | --- |
| TCP · 通用 | 普通局域网，默认选项 | 开放传输端口的 TCP |
| HRUFT · 弱网 | 丢包多、链路差的场景 | 运行含 UDT4 的 lsx-transfer，开放传输端口的 UDP |

弱网模式借用 HRUFT 项目验证过的 UDT4 方案和窗口调优，保留本项目的认证、压缩、加密、校验和续传。编入 UDT4 的接收端会尝试同时监听 TCP 和 UDT4；发送端的设置决定文件走哪条路。**剪贴板永远走 TCP**——它是小数据，不值得冒 UDP 的险。

## 网络和故障排查

| 用途 | 默认端口或地址 |
| --- | --- |
| IPv4 发现 | UDP 45678，子网广播、有限广播和多播 `239.255.42.99` |
| TCP 和剪贴板 | TCP 45679，端口可在设置里修改 |
| HRUFT 文件传输 | 与 TCP 同号的 UDP 端口，默认 UDP 45679 |

按症状查：

- **设备列表为空**：两端都在跑吗？点「刷新」。Windows 防火墙放行了吗（可信网络）？跨子网、访客 Wi-Fi、部分 VPN、VirtualBox NAT 都会吃掉广播。可用「IP 直连」绕过发现，再测试连接；传输仍需双方密钥匹配、接收端同意和存储可用。
- **虚拟机能上网但主客互相看不见**：VirtualBox 默认 NAT 是单向的。改用主机专用网卡（Host-only）或桥接网卡，让两端进同一可互访网段。
- **设备可见但发送失败**：先点「测试连接」，再看这次任务的阶段和错误码。[按结果排查](USER_GUIDE.md#按结果排查)。发现报文不验密钥，连接后的传输才验。没配密钥的桌面端不会对外公告自己。`--discover` 起的诊断实例不是合法发送目标。
- **TCP 好使 HRUFT 失败**：两端都编译了 UDT4 吗？接收端 UDP 端口放行了吗？接收端同号 UDP 端口临时不可用时，TCP 继续服务。含 HRUFT 且端口非预留时，先约每秒自动尝试一次（前 6 次），随后退避至约 2 秒、最多约 4 秒；「UDP 重试中」可点「刷新」提前重试，连续点击会合并。UDP 45678 保留给发现服务；纯 TCP 构建也不会重试。恢复后用未传过的小文件验证。
- **同机演示**：`LSX_TRANSFER_CONFIG` 给两个实例指定不同配置，端口也别一样，45678 留给发现。

## 代码结构

| 路径 | 职责 |
| --- | --- |
| `src/gui/` | Qt Widgets 界面、设备选择、系统剪贴板、进度和历史表格 |
| `src/gui/TransferStatus.h` | 传输状态到界面文案的映射（含 `unconfirmed`） |
| `src/cli/` | 命令行入口、监听与诊断 |
| `src/DiscoveryRole.h` | 识别 CLI 探测用的 `probe-` 设备标识 |
| `src/core/Discovery.*` | 枚举 IPv4 网卡、按网卡广播和多播、单播应答 |
| `src/core/Diagnostics.cpp` | 单设备连接测试、实际传输失败分类和排查建议 |
| `src/core/Transfer.*` | 配对会话、文件分块、断点、并发、批次校验与发布 |
| `src/core/TcpSocket.*`、`UdtSocket.*` | TCP 和 UDT4 流式传输 |
| `src/core/Protocol.*`、`Crypto.*` | 帧与载荷编解码、压缩、AES-256-CBC、HMAC-SHA256 |
| `src/core/Settings.*`、`History.*` | INI 配置和 SQLite 历史 |
| `cmake/`、`tests/` | 依赖适配、跨平台构建、便携打包和回归测试 |

安全模型一句话版：发现报文和文件清单是明文；传输会话用共享密钥做 HMAC 认证；文件和剪贴板正文默认 AES-256-CBC 加密；接收端先写暂存、按批次加锁、校验后发布。桌面界面通过 Qt 队列接收核心回调，核心不碰 UI。

**两端都保留 `require_encryption=true`。** v1 在发送正文前不协商策略——接收方就算拒绝未加密内容，那些字节也已经上过网了。见到 `E_ENCRYPTION` 请打开发送端加密，不要去关接收端的要求。细节见[协议、错误提示与跨版本边界](PROTOCOL_V1.md)。

直接用 C++ 核心的话，`lsx::transfer::checkFileSelection(paths)` 可以先做文件名、重名、数量和清单长度的预检（失败抛 `std::runtime_error`；通过不代表文件可读）。实际发送用 `TransferManager::sendFiles`，它还会再查一遍清单和文件。回调在工作线程执行，可以从回调调 `requestStop()`；`stop()` 要在所有者线程调。TCP 默认一次确认一个分块，两端兼容性验证过之后可以用 `TransferOptions::tcp_window`（1–8）放宽——它不是 INI 开关，UDT 的窗口也不归它管。扩展 TCP 窗口的未加密发送会先等首个非空块的确认，再继续流水发送，以便读到明确的加密策略拒绝。这不是发送前协商，不能阻止首块明文上网，应始终开启正文加密。

## 从源码构建

需要 CMake ≥ 3.16、C++17 编译器、Ninja；桌面版要 Qt 6 Widgets，Linux 要 OpenSSL 开发库。发布构建依赖 liblsx v0.8.0 和 UDT4 的固定提交（源码放项目旁边即可，或用 `LIBLSX_ROOT`/`UDT_ROOT` 指定）：[liblsx v0.8.0](https://github.com/jinbilianshao99/liblsx/tree/v0.8.0) · [UDT4 固定提交](https://github.com/jinbilianshao99/udt4/tree/82e1832dca04260a0539861ecebafe19cb2a3c93)

### Linux

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_HRUFT=ON
cmake --build build
./build/lsx-transfer
```

`-DBUILD_GUI=OFF` 只构建 CLI；`-DENABLE_HRUFT=OFF` 构建无 UDT4 版本。Linux 开发构建的 SQLite 三选一（配置输出会告诉你实际用了哪个）：

1. `-DSQLITE_AMALGAMATION_DIR=/path/to/sqlite-amalgamation`，目录里要有 `sqlite3.c` 和 `sqlite3.h`；
2. 完整 liblsx 自带的对应架构 SQLite 静态库和头文件；
3. 系统包（Debian/Ubuntu 的 `libsqlite3-dev`）。只有运行库不行。

**ARMv7 硬浮点（`arm-linux-gnueabihf`）：** 不能只看「ARM32」目录名判断 ABI。当前工具链需与 SQLite 使用相同的浮点调用约定。若内置归档试链接失败，保留目标工具链参数，在新构建目录指定 `-DSQLITE_AMALGAMATION_DIR=/path/to/sqlite-amalgamation-3480000`，让**目标**编译器编译 `sqlite3.c`；目录里需有同版 `sqlite3.h`。来源、版本和校验见 [第三方说明](../THIRD_PARTY_NOTICES.md)。不要关闭 ABI 检查或混入主机库。交叉链接通过也不代表板卡的 libc、动态加载器和运行环境满足要求。

如果使用随本轮修复提供的独立 ARM32 离线材料，可在源码根目录先核对，再按原来的交叉工具链配置构建。示例里的 `SDK_TOOLCHAIN` 是自己板卡工具链文件的绝对路径。不要把它设成主机的编译器。

```sh
# 先把离线源码解压到独立目录；请按实际解压位置和 SDK 修改这两行。
SQLITE_SRC=/path/to/sqlite-amalgamation-3480000
SDK_TOOLCHAIN=/path/to/toolchain-armhf.cmake
cmake -DSQLITE_AMALGAMATION_DIR="$SQLITE_SRC" -P cmake/VerifyArmSQLite.cmake
cmake -S . -B build-armhf -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$SDK_TOOLCHAIN" -DBUILD_GUI=OFF -DBUILD_TESTING=ON \
  -DSQLITE_AMALGAMATION_DIR="$SQLITE_SRC" -DENABLE_HRUFT=ON
cmake --build build-armhf --target lsx-transfer-cli lsx-transfer-tests
```

这是 CLI 和测试程序的交叉编译示例，需要本页前文的 liblsx、UDT4 及目标平台开发库；它不运行目标程序，也不是完整桌面发布构建。

### 发布配置（不是发布操作）

发布构建要求干净的外部构建目录、两个固定提交的洁净 Git 检出，且不接受外部 `LIBLSX_LIBRARY`。Linux 还需要随附 SQLite（ARM32 也可显式选择经校验的 3.48.0 合并源码）、Qt 6 Widgets 与 Qt Test、Python 3 和 OpenSSL：

```sh
cmake -C cmake/release.cmake -S . -B build-release -G Ninja \
  -DLIBLSX_ROOT=/path/to/liblsx -DUDT_ROOT=/path/to/udt4
cmake --build build-release
(cd build-release && ctest --output-on-failure)
```

`-C cmake/release.cmake` 会启用 `LSX_RELEASE_CHECKS`：缺 GUI、测试、HRUFT，或依赖提交不符，配置直接中止。每次构建 liblsx、UDT4 或传输核心前都会重查这两份 Git 检出，所以构建期间别动依赖。`build-manifest.txt` 记录目标、编译器、依赖、开关和测试名，供打包时对账。正常增量构建中，修改 SQLite 合并源码或头文件会自动重算校验值，Windows 发布构建也会重新核对 3.55.0 版本。如果误用了缺组件的旧开发目录，换新构建目录。记录测试入口不等于测试运行成功，核对完再上实机。

### Windows x64 便携版

需要同一 ABI 的 LLVM MinGW UCRT 工具链、Windows Qt 6.12 LLVM MinGW SDK（含 `sbom/` 记录）、对应 C++ 运行时；跨编译还要同版本的 Linux Qt 工具和 SQLite amalgamation（3.55.0）。[Qt SDK 目录](https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_6120/qt6_6120_llvm_mingw/) · [SQLite 下载页](https://sqlite.org/download.html)

```sh
cmake -C cmake/release.cmake -S . -B build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw.cmake \
  -DMINGW_ROOT=/path/to/llvm-mingw-ucrt \
  -DSQLITE_AMALGAMATION_DIR=/path/to/sqlite-amalgamation \
  -DCMAKE_PREFIX_PATH=/path/to/Qt-llvm-mingw \
  -DCMAKE_FIND_ROOT_PATH=/path/to/Qt-llvm-mingw \
  -DQT_HOST_PATH=/usr -DENABLE_HRUFT=ON
cmake --build build-mingw
cmake -DBUILD_DIR=build-mingw -DQT_SDK_DIR=/path/to/Qt-llvm-mingw \
  -DQT_RUNTIME_DIR=/path/to/llvm-mingw-ucrt/x86_64-w64-mingw32/bin \
  -P cmake/package-windows.cmake
```

打包脚本会核 Qt SDK 的 sbom 记录、用 PE objdump 检查所有 EXE/DLL 的 x64 架构和静态导入（`-DPE_OBJDUMP` 可指定路径）、比对新旧 receipt、生成 `SHA256SUMS`，全部通过才把产物改名成 `portable/`。链接后每个 EXE 旁边会有 `.receipt`（程序与 manifest 的 SHA-256），打包时必须一致，不一致请重新构建——这是防混产物的检查，不是数字签名。白名单外发现新的系统 DLL 导入时会要求人工核对，别复制来路不明的 DLL 绕检查。打包输入必须是普通文件，指向构建机的符号链接不能保证换台电脑后仍可用。旧输出目录不会被覆盖，先移走。

Windows 用户解包运行 `lsx-transfer.exe`。`-DLSX_DEVELOPMENT_PACKAGE=ON` 打开发包（输出 `portable-dev/`），不能当发布包。只开发 CLI 就省掉 `-C`、Qt 路径和打包步骤，加 `-DBUILD_GUI=OFF`。

## 测试和发布

```sh
(cd build && ctest --output-on-failure)
./build/lsx-transfer-cli --selftest
./build/lsx-transfer-tests Protocol.Roundtrip
```

筛选规则：拼错包含项或 `--exclude=套件.用例`、结果为空，一律返回非零——没有"静默空跑"这种绿灯。原生构建里的 `build_contract` 核对发布预设和筛选行为，`package_manifest` 用替身文件检查分发清单，两者不发布任何真实文件。

默认测试全部用临时目录和回环连接；GUI 测试跑在 Qt offscreen 平台，用内存剪贴板和模拟对端。开发构建缺 Qt Test 或 Python 3 时对应分组会跳过；跨编译不跑目标机 CLI 进程脚本，那要在目标机另测。`(cd build && ctest -N)` 列出入口；HRUFT 构建应有独立的 `hruft` 用例。

**真实发现测试默认关闭**——它会发真实的 UDP 广播/多播。只在已授权的隔离网络，用单独的原生构建目录同时配置 `-DBUILD_TESTING=ON -DLSX_ENABLE_LAN_TEST=ON`。关闭测试却单独开启 LAN 会在配置时被拒绝。构建后先用 `ctest -N -L lan` 确认列出了 `discovery_lan`，再用 `ctest -L lan --output-on-failure`。没有测试项不算通过。

发布前把三样都过一遍：源码、Windows 便携包、Manjaro 归档；真实 Windows 与 Linux 之间双向发现，TCP、HRUFT、剪贴板双向发送；每个归档生成 SHA-256 并与 GitHub Release 上的对账。Qt 对应源码和第三方许可随发布提供。
