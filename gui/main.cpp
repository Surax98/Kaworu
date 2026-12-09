// kaworu-gui: Qt6 front end of libkaworu_core.
//   kaworu-gui                    normal start
//   kaworu-gui --selftest [png]   scripted test cycles (used by ctest, offscreen); fails on any Qt warning
#include "mainwindow.h"
#include <QApplication>
#include <QDirIterator>
#include <QFontDatabase>
#include <QStandardPaths>
#include <QStyleFactory>
#include <atomic>
#include <clocale>
#include <csignal>

static std::atomic<int> qtWarnings { 0 };

static void onSignal(int)
{
    kaworu::Pages::get().restore();   // THP settings back even when killed
    _exit(130);
}

int main(int argc, char **argv)
{
    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext &ctx, const QString &msg) {
        // Plugin noise, not ours to fix: offscreen lacks size hints; qtwayland's text input complains when a
        // focused field is disabled while the compositor withheld keyboard focus (focus-stealing prevention).
        const QLatin1StringView cat(ctx.category ? ctx.category : "");
        const bool pluginLimit = (msg.contains("does not support propagateSizeHints") && QGuiApplication::platformName() == "offscreen") ||
                                 (cat == QLatin1StringView("qt.qpa.wayland.textinput") && msg.contains("but 0x0 is focused"));
        if (type != QtDebugMsg && type != QtInfoMsg && !pluginLimit) qtWarnings++;
        fprintf(stderr, "qt: [%s] %s\n", ctx.category ? ctx.category : "", qPrintable(msg));
    });
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGHUP, onSignal);
    // before QApplication: Qt registers the app id with the desktop portal once, at construction
    QApplication::setApplicationName("Kaworu");
    // claim the app id only when installed: the portal rejects ids without a .desktop file (build-dir runs)
    if (!QStandardPaths::locate(QStandardPaths::ApplicationsLocation, "kaworu-gui.desktop").isEmpty())
        QApplication::setDesktopFileName("kaworu-gui");
    QApplication app(argc, argv);
    setlocale(LC_NUMERIC, "C");   // Qt set the user locale; the core's printf/strtod must keep '.' (shared files with the CLI)
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    for (QDirIterator it(":/fonts", { "*.ttf" }); it.hasNext();)   // bundled Inter + JetBrains Mono; system fonts if one fails
        if (QFontDatabase::addApplicationFont(it.next()) < 0) fprintf(stderr, "kaworu: can't load font %s\n", qPrintable(it.filePath()));
    QFont ui("Inter");
    ui.setPixelSize(14);
    QApplication::setFont(ui);
    MainWindow w;
    if (argc >= 2 && QString(argv[1]) == "--selftest") {
        int fails = w.selfTest(argc >= 3 ? argv[2] : "");
        w.close();
        QApplication::processEvents();
        fprintf(stderr, "selftest: %d failure(s), %d Qt warning(s)\n", fails, qtWarnings.load());
        return fails || qtWarnings ? 1 : 0;
    }
    w.show();
    return app.exec();
}
