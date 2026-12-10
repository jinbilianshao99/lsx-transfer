# lsx-transfer 项目文档

## 适用范围

lsx-transfer 面向能够通过 IPv4 互访的设备。桌面版和 CLI 共用传输核心。支持普通文件批量传输、文本剪贴板、加密、文件校验、断点续传和历史记录。v1.1.0 的二进制包面向 Windows x64 和 Manjaro x86_64。Windows 原生验证使用 VirtualBox Windows 10 客体，Manjaro 是宿主机。

## 桌面版使用

1. 启动两端应用。在一端的「设置」中生成共享密钥，经可信渠道将密钥填入另一端。保存时可以设置设备名、接收目录、端口、压缩格式和文件传输模式。
2. 在左侧选中设备。点击「发送文件」或将文件拖入窗口。接收方默认需要确认，也可在设置中允许已使用同一共享密钥的设备自动传入。
3. 「发送剪贴板」读取当前的文本剪贴板。单次上限为 256 KiB。Windows 客体通过系统剪贴板 API 收发文本。
4. 接收端在接收目录中按批次建子目录。文件传输中断时，使用同一发送端配置并按同样的顺序重发内容相同的文件，接收端会报告已有的断点。全部文件通过 SHA-256 校验后，批次才会出现在接收目录的正式子目录中。
5. 在「传输队列」看当次进度，在「历史记录」看已保存的传输结果。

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
- **设备可见但发送失败**。逐项核对对端监听状态、端口和共享密钥。发现报文不参与密钥验证，连接后的传输会验证密钥。接收端会拒绝未经确认的请求。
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

## 配置和数据

Linux 默认使用 `$XDG_DATA_HOME/lsx-transfer`，未设置时使用 `~/.local/share/lsx-transfer`。Windows 默认使用 `%APPDATA%\lsx-transfer`。该目录下保存 `settings.ini`、`history.db` 和默认的 `received/`。配置文件可通过 `LSX_TRANSFER_CONFIG` 另行指定，接收和历史的位置由配置决定。共享密钥保存在本机配置文件中，分享排障信息时请删去该字段。

| 配置项 | 默认值或作用 |
| --- | --- |
| `[device] name / tcp_port` | 本机主机名 / 45679 |
| `[device] id` | 首次启动生成，供设备识别及续传 |
| `[transfer] transport` | `tcp`，也可设为 `hruft` |
| `[transfer] chunk_size / max_parallel` | 262144 字节 / 3 个并发 |
| `[transfer] auto_accept / compression` | `false` / `deflate`，压缩也可设为 `gzip` |
| `[transfer] destination` | 默认数据目录下的 `received/` |
| `[security] require_encryption / shared_key_b64` | `true` / 两端相同的 32 字节 Base64 密钥 |
| `[history] db_path` | 默认数据目录下的 `history.db` |

## 代码结构

| 路径 | 职责 |
| --- | --- |
| `src/gui/` | Qt Widgets 界面、设备选择、系统剪贴板、进度和历史表格 |
| `src/cli/` | 命令行入口、监听与诊断 |
| `src/core/Discovery.*` | 枚举 IPv4 网卡、按网卡广播和多播、单播应答 |
| `src/core/Transfer.*` | 配对会话、文件分块、断点、并发、批次校验与发布 |
| `src/core/TcpSocket.*`、`UdtSocket.*` | TCP 和 UDT4 流式传输 |
| `src/core/Protocol.*`、`Crypto.*` | 帧与载荷编解码、压缩、AES-256-CBC、HMAC-SHA256 |
| `src/core/Settings.*`、`History.*` | INI 配置和 SQLite 历史 |
| `cmake/`、`tests/` | 依赖适配、跨平台构建、便携打包和回归测试 |

发现和传输数据走独立端口。传输会话用共享密钥完成认证，默认对文件内容和文本剪贴板加密。关闭加密时帧仍做 HMAC 认证。设备发现公告和文件清单为明文。收端先写暂存文件，按批次加锁，校验后发布文件。桌面界面通过 Qt 队列接收核心回调。

## 从源码构建

构建需要 CMake、支持 C++17 的编译器及 Ninja。桌面版需要 Qt 6 Widgets，Linux 需要 OpenSSL 开发库。发布构建依赖 liblsx v0.8.0 和 UDT4 的固定提交。可将源码放在项目旁边，也可用 `LIBLSX_ROOT` 和 `UDT_ROOT` 指定路径。[liblsx v0.8.0](https://github.com/jinbilianshao99/liblsx/tree/v0.8.0) · [UDT4 固定提交](https://github.com/jinbilianshao99/udt4/tree/82e1832dca04260a0539861ecebafe19cb2a3c93)

### Linux

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DENABLE_HRUFT=ON
cmake --build build
./build/lsx-transfer
```

`-DBUILD_GUI=OFF` 只构建 CLI，`-DENABLE_HRUFT=OFF` 则构建无 UDT4 版本。Linux 优先使用 liblsx 随附的对应架构 SQLite 静态库。

### Windows x64 便携版

使用同一 ABI 的 LLVM MinGW UCRT 工具链、Windows Qt 6.12 LLVM MinGW SDK 和对应的 C++ 运行时。跨编译还需要同版本的 Linux Qt 工具与 SQLite amalgamation，后者目录中须有 `sqlite3.c` 和 `sqlite3.h`。[Qt SDK 目录](https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_6120/qt6_6120_llvm_mingw/) · [SQLite 下载页](https://sqlite.org/download.html)

```sh
cmake -S . -B build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release \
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

把 `build-mingw/portable/` 中的文件一起分发。Windows 用户解包后运行目录里的 `lsx-transfer.exe`。只构建 CLI 可以加 `-DBUILD_GUI=OFF`，并省略 Qt 路径参数。

## 测试和发布

```sh
ctest --test-dir build --output-on-failure
python3 tests/discovery_process.py ./build/lsx-transfer-cli
./build/lsx-transfer-gui-test
```

需要允许本机占用测试用 TCP 和 UDP 端口。Qt Test 可用时注册 GUI 测试，CTest 默认离屏运行，也可在实际桌面直接运行 GUI 测试程序。测试覆盖协议边界、压缩与认证、空文件、多文件、并发、传输中断恢复、长路径、剪贴板、配置与历史。

发布前同时检查源码、Windows 便携包和 Manjaro 归档。验证真实 Windows 与 Linux 之间能双向发现，TCP、HRUFT 和文本剪贴板能双向发送。对每个归档生成 SHA-256，并核对 GitHub Release 上的文件摘要。Qt 对应源码和第三方许可随发布提供。
