# lsx-transfer

在 Windows 和 Linux 之间互传局域网文件与文本剪贴板。Qt 6 桌面版支持拖放、接收确认和传输历史，CLI 可独立运行。文件可用 TCP 通用模式，也可用 HRUFT 弱网模式（UDT4）。两种模式均支持加密和断点续传。

## 安装与配对

1. 从发布页下载对应平台的压缩包。Windows x64 解压后运行 `lsx-transfer.exe`。Manjaro x86_64 需要系统安装 Qt 6 Widgets 和 OpenSSL，解包后运行 `./lsx-transfer`。[GitHub Releases](https://github.com/jinbilianshao99/lsx-transfer/releases)
2. 在一台设备的「设置」中生成共享密钥，经可信渠道将同一密钥填入另一台设备。接收方默认逐次确认。
3. 选中对端，点「发送文件」或拖入文件。发送当前文本使用「发送剪贴板」。在「传输队列」查看进度，在「历史记录」查看结果。

找不到对端时，在对端点击「本机地址」，再输入该 IPv4 地址和端口使用「IP 直连」。VirtualBox 默认 NAT 会隔离局域网广播。主机与客体之间可使用主机专用网卡，或使用允许互访的桥接网络。

需要通过弱网发送文件时，在「设置 → 文件传输模式」选择「HRUFT · 弱网」。两端均需有 UDT4 支持，接收方防火墙需允许传输端口的 UDP 流量。剪贴板使用 TCP。

## 项目文档

- [使用、配置、架构、构建、测试与发布](docs/PROJECT.md)
- [第三方许可证及对应源码](THIRD_PARTY_NOTICES.md)

项目源码采用 [MIT 许可证](LICENSE)。
