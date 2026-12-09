# 第三方组件

本项目的源码使用 [MIT 许可证](LICENSE)。随构建产物使用的第三方组件适用各自的许可证。

- **liblsx v0.8.0** 使用 MIT 许可证，随包提供版权与许可文本。发布构建使用提交 `a091ef2703b88e1ece39c1fbe5f6525401fff139`。[源码](https://github.com/jinbilianshao99/liblsx/tree/v0.8.0)
- **miniz** 随 liblsx 提供，使用 MIT 许可证。**tiny-AES-c** 随 liblsx 提供并声明为公有领域代码。两者的对应源码位于该版本 liblsx 的 `src/third_party`。
- **SQLite** 为公有领域软件。Windows 发布版从 3.55.0 amalgamation 静态构建，Manjaro 构建使用 liblsx 随附的 Linux SQLite 库。[Windows 构建用对应源码](https://sqlite.org/2026/sqlite-amalgamation-3550000.zip)
- **Qt Core、Gui、Widgets 与 Windows 平台插件** 在 Windows 桌面包中作为可替换的动态库分发，可按 LGPL-3.0 使用。包内附有 LGPL 与 GPL 正文，并附有 Qt 官方 SDK 的构建参数与 SBOM。对应源码为 QtBase 提交 `025bdad181de241e81bf853c8a2d7bf3d19261a9`。可通过下方源码链接或包附带的对应源码归档获取。如需对应源码副本，可通过本项目的 GitHub Issues 联系维护者。你可以替换这些库并运行应用，也可以为调试改动而进行逆向工程。[QtBase 对应源码](https://github.com/qt/qtbase/archive/025bdad181de241e81bf853c8a2d7bf3d19261a9.tar.gz)
- **GCC 与 MinGW 运行时** 随 Windows 构建使用。GCC 运行库使用 GPL-3.0 及 GCC Runtime Library Exception，MinGW-w64 的许可随包提供。应用由 xPack GCC 15.2.0 构建，Windows 桌面包中的 Qt 运行库来自 Qt SDK 的 MinGW-w64 GCC 13.1.0 配套包。[GCC 15.2.0 源码](https://ftp.gnu.org/gnu/gcc/gcc-15.2.0/) · [GCC 13.1.0 源码](https://ftp.gnu.org/gnu/gcc/gcc-13.1.0/) · [MinGW-w64 源码](https://sourceforge.net/projects/mingw-w64/files/mingw-w64/)
- Linux 应用动态使用系统的 **Qt 6** 和 **OpenSSL**，Linux 发布包不包含这些系统库。
