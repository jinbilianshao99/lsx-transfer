# lsx-transfer 项目文档

## 适用范围

lsx-transfer 面向能够通过 IPv4 互访的设备。桌面版和 CLI 共用传输核心。支持普通文件批量传输、文本剪贴板、加密、文件校验、断点续传和历史记录。v1.1.0 的二进制包面向 Windows x64 和 Manjaro x86_64。既有 v1.1.0 发布版的 Windows 原生验证使用 VirtualBox Windows 10 客体，Manjaro 是宿主机。本次优化快照沿用 1.1.0 版本号，不沿用旧版二进制的验收结论。文件预览和发送结果输出均为客户端功能，不修改 v1 传输协议，不增加第三方依赖。

## 桌面版使用

1. 启动两端应用。在一端的「设置」中生成共享密钥，经可信渠道将密钥填入另一端。保存时可以设置设备名、接收目录、端口、压缩格式和文件传输模式。
2. 在左侧选中设备。点击「发送文件」或将文件拖入窗口，核对发送预览后点击「确认发送」。接收方默认需要确认，也可在设置中允许已使用同一共享密钥的设备自动传入。
3. 「发送剪贴板」读取当前的文本剪贴板。单次上限为 256 KiB。Windows 客体通过系统剪贴板 API 收发文本。
4. 接收端在接收目录中按批次建子目录。文件传输中断时，使用同一发送端配置并按同样的顺序重发内容相同的文件，接收端会报告已有的断点。全部文件通过 SHA-256 校验后，批次才会出现在接收目录的正式子目录中。
5. 在「传输队列」看当次进度，在「历史记录」看已保存的传输结果。若提示历史写入失败，请以本次传输的确认状态为准，不要仅因历史里没有记录就重发。

### 发送前核对文件

点击「发送文件」、双击设备选择文件，或拖入本地文件，都会先打开「确认发送文件」。例如要发 `报告.pdf` 和 `图片.png`，请按下面三步核对：

1. **发给谁？** 看设备名和 IPv4 地址、端口。如果选中的设备过期，程序会取消选中，不会改选相邻设备。若选文件、确认或读取剪贴板后发现接收设备或地址已变化，本次不会发送。请重新选择设备。
2. **发什么？** 看文件数、总大小和列表。预览列出前 12 项的文件名及大小，更多文件显示剩余数量。请留意总数；没有列出的文件仍属于本批。要逐一确认时，可拆成小批发送。
3. **发不发？** 点击「确认发送」后，程序会在后台再次核对整批文件的大小和修改时间，包括未列出的文件。发现变化会刷新预览，请重新确认；复核通过才排队。复核期间仍可取消，关闭预览会放弃本批。拖放只接受复制，不请求移动源文件。确认发送不代表对方已经接收，请在传输队列核对结果。

预览只在后台读取文件属性，不提前读取正文、计算摘要或遍历目录。程序会把所有文件放进同一批次目录，不保留源目录层次。不同文件夹中同名的文件会在预检时被拒绝，请改名或分批发送。每批最多选择 10,000 个普通文件，文件清单过长还需拆批。若含目录或非普通文件、文件不存在、无法获取大小或修改时间，或累计大小超过上限，预览会标注「总大小未知」。如果还有可用文件，括号中的「已统计」只代表这些文件的小计。「确认发送」保持不可用，请取消后重新选择。预览不是文件快照，确认后仍可能因文件变化、权限或网络问题失败。发送剪贴板不会弹出文件预览。

**遇到“未确认”时如何操作？** 接收端 `committed_unconfirmed` 表示文件已发布或剪贴板已应用，但最终确认没有送达；发送端 `unconfirmed` 表示不知道对方是否已完成。先向对方核对结果。文件可用同一份内容按原顺序重发核验；不要自动重放剪贴板。发送期间请勿修改源文件。接收目录和暂存目录应仅供可信账户使用；暂存批次含额外文件时会拒绝发布，先人工备份核对，不要直接删除。批次提交不是源文件快照，也不代表突然断电仍能保留所有数据。

### 文件传输模式

| 模式 | 适用情况 | 接收端要求 |
| --- | --- | --- |
| TCP · 通用 | 普通局域网，默认选项 | 开放传输端口的 TCP |
| HRUFT · 弱网 | 需要使用可靠 UDP 传输的链路 | 运行含 UDT4 的 lsx-transfer，开放传输端口的 UDP |

弱网模式沿用 HRUFT 的 UDT4 方案及窗口调优，保留 lsx-transfer 的认证、压缩、加密、文件校验和续传。接收方同时监听 TCP 和可用的 UDT4 端口，发送方的设置决定文件走哪一个协议。剪贴板始终走 TCP。HRUFT 独立命令行工具有自己的应用层协议，互传双方请运行 lsx-transfer。

### 网络和故障排查

| 用途 | 默认端口或地址 |
| --- | --- |
| IPv4 发现 | UDP 45678，子网广播、有限广播和多播 `239.255.42.99` |
| TCP 和剪贴板 | TCP 45679，端口可在设置里修改 |
| HRUFT 文件传输 | 与 TCP 同号的 UDP 端口，默认 UDP 45679 |

- **设备列表为空**。先确认两端应用正在运行，再点击「刷新」。确认 Windows 防火墙允许该应用在可信网络接收流量。跨子网、隔离 Wi-Fi、部分 VPN 和 VirtualBox NAT 会影响广播；只要对端 IPv4 和端口可达，也可以使用「本机地址」与「IP 直连」。
- **虚拟机里能上网，但主客机找不到**。用主机专用网卡让两端进入可互访的网段，或使用允许主客机互访的桥接网卡。测试时保持应用端口和防火墙规则一致。
- **设备可见但发送失败**。逐项核对对端监听状态、端口和共享密钥。发现报文不参与密钥验证，连接后的传输会验证密钥。未配置密钥的桌面端不会对外公告；`--discover` 的诊断实例不作为正常发送目标。接收端会拒绝未经确认的请求。
- **TCP 能用，HRUFT 失败**。确认两端均包含 UDT4，并放行接收端对应 UDP 端口。应用重启监听后，UDT4 可能短时占用原端口，后台会自动重试。
- **同机演示**。通过 `LSX_TRANSFER_CONFIG` 给两个实例指定不同配置文件，端口也应不同。`45678` 留给设备发现。

## 命令行

```sh
# 在一端生成密钥，另一端从标准输入粘贴同一密钥
./build/lsx-transfer-cli --generate-key
./build/lsx-transfer-cli --set-key

# 在接收端执行
./build/lsx-transfer-cli --listen --accept "$HOME/Downloads/received"

# 从发送端执行
./build/lsx-transfer-cli --send 192.168.1.25 45679 "报告.pdf" "图片.png"
printf '%s' '局域网剪贴板' | ./build/lsx-transfer-cli --clipboard 192.168.1.25 45679

# 诊断
./build/lsx-transfer-cli --discover "Manjaro" 45679
./build/lsx-transfer-cli --history
./build/lsx-transfer-cli --selftest
./build/lsx-transfer-cli --version
```

`--listen --accept` 为当前监听进程启用自动接收已认证请求。CLI 接收剪贴板时写入标准输出。Windows CLI 使用同名 `.exe`，剪贴板命令从标准输入读取 UTF-8。CLI 文件模式由配置中的 `[transfer]` → `transport` 决定。

- `--listen` 的状态和诊断写入标准错误；标准输出只包含收到的 UTF-8 文本，每条追加一个 LF。多行内容或自动化程序可用 `--listen --framed`：每条为 4 字节大端长度，随后是指定字节数的原文，不加 LF。
- `--listen --no-discovery` 关闭设备发现，仍可从另一台机器用 IP 直连。`--listen --loopback-only` 只监听本机回环地址，并关闭设备发现。调试脚本时优先选择后者。
- 路径以 `-` 开头时，用 `--` 结束选项，例如 `--send 127.0.0.1 45679 -- -notes.txt` 或 `--listen --accept --loopback-only -- -inbox`。显式传给 CLI 的相对路径以当前工作目录为准。

### 脚本读取发送结果

原来的发送命令照常使用。需要结构化结果时，仅给**单次发送**的 `--send` 或 `--clipboard` 加一次 `--json`，放在端口后、文件列表前。下例假设接收端已启动、配对并允许接收；用你自己的接收端地址和文件替换示例值。

```sh
# 文件批次。文件名以 - 开头时，--json 写在独立的 -- 前面。
./build/lsx-transfer-cli --send 192.168.1.25 45679 --json -- "报告.pdf" "-补充.txt"

# 文本从标准输入读入。发送端不弹窗；对方仍按自身设置决定是否接收。
printf '%s' '构建完成' | ./build/lsx-transfer-cli --clipboard 192.168.1.25 45679 --json
```

正常可写时，标准输出只有一行 UTF-8 JSON，进度和诊断仍写入标准错误。JSON 模式下的中间进度会合并，脚本不要依赖每个分块都输出一行。其他命令不支持 `--json`，误用会退出 1 且标准输出为空。不要用 `2>&1` 将二者混在一起。独立的 `--` 后都是字面文件名，包括名为 `--json` 的文件。`--listen --framed` 是**接收端**剪贴板输出格式，与此选项无关。

两个文件合计 7 字节、接收端已确认时，结果示例：

```json
{"version":1,"kind":"files","ok":true,"status":"ok","confirmation":"confirmed","file_count":2,"total_bytes":7}
```

| 字段 | 如何解释 |
| --- | --- |
| `version`、`kind` | 结果格式版本为整数 1，不是程序版本。文件为 `files`，文本为 `clipboard`。 |
| `ok`、`status` | `ok` 为布尔值。状态 `ok` 表示已确认；`invalid_arguments` 是参数错误，`preflight_error` 是发送准备失败，`failed` 是发送失败，`partial` 是中途未完成，`unconfirmed` 是最终确认不明。 |
| `confirmation` | 成功为 `confirmed`；`unconfirmed` 为 `unknown`，对方可能已经收到。其余为 `none`，没有获得成功确认。 |
| `file_count` | 请求发送的文件数，剪贴板为 0，参数无效为 `null`。不是对端已保存的文件数。 |
| `total_bytes` | 文件清单总字节数或剪贴板输入字节数。不是已发送量；未知或剪贴板超限时为 `null`，与零字节不同。 |

脚本应同时检查退出码和结果：成功且结果写入完成时返回 0，失败返回 1。若标准错误提示「传输已确认，但 JSON 写入失败」，请勿重复发送。若管道中断或没有可解析结果，**不要据此推断对端一定没收到**。先核对对端，再决定是否重试。不要自动重发剪贴板。JSON 不包含路径、设备、密钥、批次标识或剪贴板正文；分享标准错误或日志前仍应检查内容。

`--clipboard` 只有在标准输入正常结束时才会发送读到的文本；输入为空与读取失败不同，后者不发送。使用 `--set-key` 时输入 32 字节密钥对应的 44 个标准 Base64 字符，不要附加引号或空格。若传输结束后出现「历史记录写入失败」，以上述传输结果判断对方是否确认，不要仅因未记入历史就重新发送。

## 配置和数据

Linux 默认使用 `$XDG_DATA_HOME/lsx-transfer`，未设置时使用 `~/.local/share/lsx-transfer`。Windows 默认使用 `%APPDATA%\lsx-transfer`。该目录下保存 `settings.ini`、`history.db` 和默认的 `received/`。配置文件可通过 `LSX_TRANSFER_CONFIG` 另行指定，接收和历史的位置由配置决定。共享密钥保存在本机配置文件中，分享排障信息时请删去该字段。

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

配置升级注意事项：

- `destination`、`db_path` 与桌面版目录输入支持开头的 `~`，相对路径按 INI 文件的父目录解析。若旧配置依赖启动目录，请先写回原来的绝对路径；不会自动搬迁历史库或已接收文件。端口 45678 留给发现服务，不可新选；历史配置使用该端口仅限 TCP。
- 保存时使用同名 `.lock` 辅助文件；留在磁盘上是正常现象。同一字段被另一个实例改动，或配置文件中的设备 ID 已更换时，请重新加载后再保存。无有效改动时不重写 INI。手动设置 `auto_accept`、`require_encryption` 请使用 `true` 或 `false`；无效布尔值会报错，不再回退为默认值。前后带空格、包含可能被解析为注释的 ` #` 或 ` ;` 的名称、路径按字段编码，旁边有 `<字段名>_encoding = base64`。手工改回原文时一并移除该标记。Base64 不是加密。
- 历史只存摘要，不保存剪贴板正文或额外的显示名；不需要迁移历史数据库。共享密钥应按敏感信息保护。

## 代码结构

| 路径 | 职责 |
| --- | --- |
| `src/gui/` | Qt Widgets 界面、设备选择、系统剪贴板、进度和历史表格 |
| `src/gui/TransferStatus.h` | 传输状态到界面文案的映射（含 `unconfirmed`） |
| `src/cli/` | 命令行入口、监听与诊断 |
| `src/DiscoveryRole.h` | 识别 CLI 探测用的 `probe-` 设备标识 |
| `src/core/Discovery.*` | 枚举 IPv4 网卡、按网卡广播和多播、单播应答 |
| `src/core/Transfer.*` | 配对会话、文件分块、断点、并发、批次校验与发布 |
| `src/core/TcpSocket.*`、`UdtSocket.*` | TCP 和 UDT4 流式传输 |
| `src/core/Protocol.*`、`Crypto.*` | 帧与载荷编解码、压缩、AES-256-CBC、HMAC-SHA256 |
| `src/core/Settings.*`、`History.*` | INI 配置和 SQLite 历史 |
| `cmake/`、`tests/` | 依赖适配、跨平台构建、便携打包和回归测试 |

发现和传输数据走独立端口。传输会话用共享密钥完成认证，默认对文件内容和文本剪贴板加密。关闭加密时帧仍做 HMAC 认证。设备发现公告和文件清单为明文。收端先写暂存文件，按批次加锁，校验后发布文件。桌面界面通过 Qt 队列接收核心回调。

**两端都保留 `require_encryption=true`。** v1 在发送正文前不协商策略；即使接收方拒绝未加密的内容，也不能撤回已上网的数据。出现 `E_ENCRYPTION` 应打开发送端加密，不要关闭接收端要求。详见[协议、错误提示与跨版本边界](PROTOCOL_V1.md)。

直接使用 C++ 核心时，可将文件路径列表传给 `lsx::transfer::checkFileSelection(paths)`，预检文件名、重名、数量和清单长度。预检失败抛出 `std::runtime_error`；通过不代表文件存在或可读。实际发送仍需调用 `TransferManager::sendFiles`，它会再次检查清单、读取和校验文件。

接收回调在工作线程执行。可从回调调用 `requestStop()`；此时 `stop()` 也只请求停止。应在所有者线程调用 `stop()` 等待工作线程和回调完成，另行等待应用自己启动的发送任务。不要在自身回调里销毁管理器或重新开始监听。TCP 默认一次确认一个分块，嵌入式调用者可在两端兼容性验证后用 `TransferOptions::tcp_window` 选择 1–8；该字段不是 INI 开关。UDT 传输窗口不由此控制。

## 从源码构建

构建需要 CMake ≥ 3.16、支持 C++17 的编译器及 Ninja；具体 Qt SDK 可能要求更高的 CMake 版本。桌面版需要 Qt 6 Widgets，Linux 需要 OpenSSL 开发库。发布构建依赖 liblsx v0.8.0 和 UDT4 的固定提交。可将源码放在项目旁边，也可用 `LIBLSX_ROOT` 和 `UDT_ROOT` 指定路径。[liblsx v0.8.0](https://github.com/jinbilianshao99/liblsx/tree/v0.8.0) · [UDT4 固定提交](https://github.com/jinbilianshao99/udt4/tree/82e1832dca04260a0539861ecebafe19cb2a3c93)

### Linux

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_HRUFT=ON
cmake --build build
./build/lsx-transfer
```

`-DBUILD_GUI=OFF` 只构建 CLI，`-DENABLE_HRUFT=OFF` 则构建无 UDT4 版本。Linux 的开发构建需要以下三种 SQLite 来源之一，配置输出会显示实际选择：

1. 显式传入 `-DSQLITE_AMALGAMATION_DIR=/path/to/sqlite-amalgamation`，同一目录必须同时包含 `sqlite3.c` 和 `sqlite3.h`；
2. 否则优先使用完整 liblsx 所附目标架构的 SQLite 静态库与头文件；
3. 精简源码不带此库时安装系统开发包，如 Debian/Ubuntu 的 `libsqlite3-dev`。只有运行库不够。

### 发布配置（不是发布操作）

用干净的外部构建目录和文档所列两个固定提交的洁净 Git 检出；发布检查不接受混用外部 `LIBLSX_LIBRARY`。Linux 要求上述随附 SQLite、Qt 6 Widgets 与 Qt Test、Python 3 及 OpenSSL。示例：

```sh
cmake -C cmake/release.cmake -S . -B build-release -G Ninja \
  -DLIBLSX_ROOT=/path/to/liblsx -DUDT_ROOT=/path/to/udt4
cmake --build build-release
(cd build-release && ctest --output-on-failure)
```

`-C cmake/release.cmake` 对新的构建目录启用 `LSX_RELEASE_CHECKS`。缺 GUI、测试、HRUFT 或依赖提交不符将中止配置。`build-manifest.txt` 记录目标、编译器、依赖、开关、SQLite 摘要和测试名。预设强制打开发布检查并清除缓存中的真实网络测试开关；若误用了缺少组件的旧开发目录，请换用新构建目录。配置后每次构建 liblsx、UDT4 或传输核心前，都会重新检查这两份 Git 检出的版本与工作树。请勿在构建期间切换或修改依赖。核对后再验收实机；记录测试入口不表示运行成功。普通开发构建允许切换依赖，请自行保证外部静态库与头文件和目标 ABI 匹配。

### Windows x64 便携版

使用同一 ABI 的 LLVM MinGW UCRT 工具链、Windows Qt 6.12 LLVM MinGW SDK 和对应的 C++ 运行时。跨编译还需要同版本的 Linux Qt 工具与 SQLite amalgamation，后者目录中须有 `sqlite3.c` 和 `sqlite3.h`。[Qt SDK 目录](https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_6120/qt6_6120_llvm_mingw/) · [SQLite 下载页](https://sqlite.org/download.html)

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

发布配置对 Windows 要求 Qt 6.12.0 与 SQLite 3.55.0。打包会核对 Qt SDK 的 `sbom/qtbase-6.12.0.spdx`、`config_qtbase.opt` 和 `config_qtbase.summary`，用支持 PE 的 objdump 检查已复制 EXE/DLL 的静态导入（可指定 `-DPE_OBJDUMP=/path/to/llvm-objdump`），生成 `SHA256SUMS` 后才改名为 `build-mingw/portable/`。Windows 发布构建链接后会为两个 EXE 分别写入 `.receipt`，包含对应程序和 `build-manifest.txt` 的 SHA-256。打包时必须与当前文件一致，缺失或不匹配请在新目录重新构建。这是防止误混产物的检查，不是数字签名或测试通过证明。包中文档和许可证按列明的文件名复制；若新增随包文件，请同步修改打包清单与测试。旧输出须先移走，脚本不会覆盖或清空它。缺少系统 DLL 识别项需人工核对，不可通过复制不明 DLL 绕开检查。运行时动态加载的插件仍需实机验收。

Windows 用户解包后运行目录里的 `lsx-transfer.exe`。开发包需显式指定 `-DLSX_DEVELOPMENT_PACKAGE=ON`，输出 `portable-dev/`，不能作为发布包。只开发 CLI 时省略 `-C cmake/release.cmake`、Qt 路径和打包步骤，加 `-DBUILD_GUI=OFF`。

## 测试和发布

```sh
(cd build && ctest --output-on-failure)
./build/lsx-transfer-cli --selftest
./build/lsx-transfer-tests Protocol.Roundtrip
```

按名称筛选时，拼错包含项或 `--exclude=套件.用例`、选中结果为空，均返回非零。原生构建中的 `build_contract` 核对发布预设和筛选行为，`package_manifest` 用替身文件检查分发清单，二者不会发布任何文件。

默认测试使用临时目录和回环连接，GUI 在 Qt offscreen 平台使用内存剪贴板和模拟对端。开发模式缺 Qt Test 或 Python 3 时可跳过相应分组；跨编译不运行目标 CLI 进程脚本，需在目标机另测。用 `(cd build && ctest -N)` 核对当前入口；HRUFT 构建应有独立的 `hruft` 用例。GUI 测试还需要 offscreen 平台插件，不能只靠 Windows 便携包中的 qwindows 插件。

**真实发现测试默认关闭。** 只在已授权的隔离网络用单独构建目录配置 `-DLSX_ENABLE_LAN_TEST=ON`，再构建并在该目录运行 `ctest -L lan --output-on-failure`。它会使用真实 UDP 广播/多播；开启该开关后，同目录不加筛选的 CTest 也会运行该项。

发布前同时检查源码、Windows 便携包和 Manjaro 归档。验证真实 Windows 与 Linux 之间能双向发现，TCP、HRUFT 和文本剪贴板能双向发送。对每个归档生成 SHA-256，并核对 GitHub Release 上的文件摘要。Qt 对应源码和第三方许可随发布提供。
