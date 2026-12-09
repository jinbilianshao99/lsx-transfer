# lsx-transfer

局域网文件与文本剪贴板互传工具。Linux 和 Windows 使用同一套 Qt 6 Widgets 界面，CLI 可脱离 Qt 使用。核心依赖相邻的 liblsx 0.8 源码目录。官方发布构建使用 [liblsx v0.8.0](https://github.com/jinbilianshao99/liblsx/tree/v0.8.0)。

## 开始使用

1. 启动 `lsx-transfer`。在一台设备的「设置」生成并复制共享密钥，通过可信渠道将它填入另一台设备的设置。保存后，同一局域网内的两台设备会出现在设备列表中。
2. 选中对端，点击「发送文件」或把文件拖入窗口。也可以点击「发送剪贴板」发送当前文本。接收方默认需要确认。
3. 接收目录下会按批次创建文件夹。同一设备以相同顺序重发同一批文件会继续已有的断点。接收完成后，批次只保留已通过 SHA-256 校验的原始文件名。
4. 在「历史记录」查看发送和接收结果。托盘可用时会显示完成通知，主窗口状态栏也会显示结果。

设备发现使用 IPv4 UDP 45678。接收文件和文本默认使用 TCP 45679，可在设置中修改。同机开两个完整实例时，使用不同的配置文件和 TCP 端口。

## Linux 构建

需要 CMake、C/C++17 编译器、Ninja、OpenSSL 开发库，以及桌面版所需的 Qt 6 Widgets。默认使用 liblsx 随附的 Linux SQLite 静态库。请先把 liblsx v0.8.0 源码放到与本项目同级的 `liblsx` 目录。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/lsx-transfer
```

只构建 CLI 时加 `-DBUILD_GUI=OFF`。非相邻路径可传 `-DLIBLSX_ROOT=/path/to/liblsx`。使用预先编好的目标平台静态库时，再加 `-DLIBLSX_LIBRARY=/path/to/liblsx.a`。

## CLI

```sh
./build/lsx-transfer-cli --generate-key       # 在一端生成并显示密钥
./build/lsx-transfer-cli --set-key            # 在另一端通过标准输入粘贴密钥并回车
./build/lsx-transfer-cli --listen --accept ~/Downloads/received
./build/lsx-transfer-cli --send 192.168.1.25 45679 "报告.pdf" "图片.png"
printf '%s' "局域网剪贴板" | ./build/lsx-transfer-cli --clipboard 192.168.1.25 45679
./build/lsx-transfer-cli --history
./build/lsx-transfer-cli --selftest
```

`--discover [NAME] [PORT]` 用于单独调试双进程发现。CLI 接收剪贴板时将文本输出到标准输出，桌面版接收时写入系统剪贴板。单条剪贴板文本最多 256 KiB。配置文件可通过 `LSX_TRANSFER_CONFIG` 指定。默认位置在 `$XDG_DATA_HOME/lsx-transfer/settings.ini`，未配置 XDG 时使用 `~/.local/share`，Windows 使用 `%APPDATA%\lsx-transfer\settings.ini`。

默认进行 AES-256-CBC 加密和 HMAC-SHA256 认证。关闭加密仍需共享密钥，帧继续经 HMAC 认证。文件清单和发现公告是明文。配置文件会在本机保存共享密钥。压缩默认为 Deflate，可在设置中切换到 Gzip。接收方自动识别压缩格式。

## Windows x64

可在 Windows 本机使用目标平台的 Qt 6 和 SQLite 构建，或在 Linux 使用下列方式交叉编译。liblsx 随附的 x86 SQLite 静态库是 ELF，所以 Windows 需要目标平台的 SQLite 包，或从官方 SQLite 页面下载并校验 amalgamation，将 `sqlite3.c`、`sqlite3.h` 放在同一目录。构建系统从 liblsx 源树编译应用实际使用的模块。

```sh
cmake -S . -B build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw.cmake \
  -DSQLITE_AMALGAMATION_DIR=/path/to/sqlite-amalgamation \
  -DCMAKE_PREFIX_PATH=/path/to/Qt6-mingw \
  -DCMAKE_FIND_ROOT_PATH=/path/to/Qt6-mingw \
  -DQT_HOST_PATH=/usr
cmake --build build-mingw
wine build-mingw/lsx-transfer-cli.exe --selftest
```

`QT_HOST_PATH` 指向同版本的 Linux Qt 安装。若只构建 CLI，可以省略 Qt 的参数并加 `-DBUILD_GUI=OFF`。GUI 要和 Qt DLL、Windows 平台插件一起运行。使用匹配 Qt SDK 的 MinGW 运行库归档后，可生成便携目录。

```sh
cmake -DBUILD_DIR=build-mingw -DQT_SDK_DIR=/path/to/Qt6-mingw \
  -DQT_RUNTIME_DIR=/path/to/Qt-mingw-runtime -P cmake/package-windows.cmake
```

完成后在 Windows 打开 `build-mingw/portable/lsx-transfer.exe`。依赖来源见 [SQLite 官方下载](https://sqlite.org/download.html) 和 [Qt 官方 MinGW 组件目录](https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/qt6_6120/qt6_6120_mingw/)。

## 验证

网络用例需要有权创建 UDP 和 TCP socket。Qt 集成测试使用 Qt Test，默认离屏运行，也可在 X11 会话直接运行测试程序。

```sh
ctest --test-dir build --output-on-failure
python3 tests/discovery_process.py ./build/lsx-transfer-cli
./build/lsx-transfer-gui-test
```

CTest 覆盖协议往返、截断、10 万轮随机输入、Deflate/Gzip、加密与篡改拒绝、10 MiB 文件、空文件、断点续传、三个并发传输、剪贴板、历史持久化和 GUI 交互。

```sh
cmake -S . -B build-sanitizers -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_FLAGS="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer" \
  -DCMAKE_CXX_FLAGS="-O1 -fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-sanitizers
ctest --test-dir build-sanitizers --output-on-failure
```

## 许可证

项目源码使用 [MIT](LICENSE)。第三方组件见 [许可说明](THIRD_PARTY_NOTICES.md)。
