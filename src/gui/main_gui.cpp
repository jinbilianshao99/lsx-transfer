#include "gui/MainWindow.h"

#include <QApplication>
#include <QMessageBox>

#ifdef __MINGW32__
#include <windows.h>
#include <shellapi.h>
#include <QByteArray>
#endif

static int run(int argc, char** argv)
{
    QApplication app(argc, argv);
    app.setApplicationName("lsx-transfer");
    app.setOrganizationName("lsx");
    try {
        MainWindow window;
        window.show();
        return app.exec();
    } catch (const std::exception& error) {
        QMessageBox::critical(nullptr, QObject::tr("lsx-transfer 启动失败"), QString::fromUtf8(error.what()));
        return 1;
    }
}

#ifdef __MINGW32__
// 用当前工具链的 CRT 进入 GUI，兼容由其他 CRT 构建的 Qt SDK。
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
    int argc = 0;
    auto deleter = [](wchar_t** value) { LocalFree(value); };
    std::unique_ptr<wchar_t*, decltype(deleter)> wide(CommandLineToArgvW(GetCommandLineW(), &argc), deleter);
    if (!wide || argc == 0) return 1;
    std::vector<QByteArray> storage;
    storage.reserve(argc);
    for (int i = 0; i < argc; ++i) storage.push_back(QString::fromWCharArray(wide.get()[i]).toUtf8());
    std::vector<char*> argv;
    argv.reserve(argc + 1);
    for (auto& arg : storage) argv.push_back(arg.data());
    argv.push_back(nullptr);
    return run(argc, argv.data());
}
#else
int main(int argc, char** argv) { return run(argc, argv); }
#endif
