// GAIA Studio: the Qt 6 desktop program on top of the model and sim layers.
#include "blockcanvas.hpp"
#include "mainwindow.hpp"
#include "paths.hpp"
#include "script.hpp"
#include "selftest.hpp"
#include "studio.hpp"
#include "theme.hpp"
#include "toolstrip.hpp"

#include <QApplication>
#include <QCommandLineParser>
#include <QEvent>
#include <QLocale>
#include <QTabWidget>
#include <QTimer>
#include <cstdio>
#include <cstring>

namespace {
// A screenshot must not depend on where the mouse is: no hover read-out in a plot, no tooltip, no highlight.
class IgnoreMouse : public QObject {
public:
    bool eventFilter(QObject*, QEvent* e) override
    {
        switch (e->type()) {
        case QEvent::MouseMove:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonRelease:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::HoverEnter:
        case QEvent::HoverMove:
        case QEvent::HoverLeave:
        case QEvent::Enter:
        case QEvent::Leave:
        case QEvent::ToolTip:
        case QEvent::ContextMenu:
            return true;
        default:
            return false;
        }
    }
};

int fail(const QString& text)
{
    std::fprintf(stderr, "gaia_studio: %s\n", text.toUtf8().constData());
    return 2;
}
}  // namespace

int main(int argc, char** argv)
{
    // "GAIA Studio <version>" and out, before any window code. The exe is a GUI program, so a console shows nothing:
    // capture it with Start-Process -Wait -RedirectStandardOutput <file>.
    for (int i = 1; i < argc; ++i)
        if (std::strcmp(argv[i], "--version") == 0) {
            std::printf("GAIA Studio %s\n", GAIA_STUDIO_VERSION);
            std::fflush(stdout);
            return 0;
        }

    QApplication app(argc, argv);
    app.setOrganizationName("GAIA");
    app.setApplicationName("Studio");
    app.setApplicationVersion(GAIA_STUDIO_VERSION);
    QLocale::setDefault(QLocale::c());  // one decimal point everywhere: inspector, spin boxes, tables
    paths::init();  // before anything is loaded: a data folder next to the exe
    applyTheme(app);

    QCommandLineParser cli;
    cli.addHelpOption();
    cli.addOption({"script", "Commands run in order, separated by ';': pack=, current=, profile=, ambient=, run=, fault=, resetfault, cell=, socbench=, select=.", "commands"});
    cli.addOption({"tab", "Toolstrip tab to show: Simulation, Cell Lab, SOC Lab or View.", "name"});
    cli.addOption({"centre", "Centre tab to show: System, Pack, Cell Lab or SOC Lab.", "name"});
    cli.addOption({"screenshot", "Run the script without the timer, save a 1440 x 900 screenshot and exit.", "file"});
    cli.addOption({"bottom", "Bottom dock tab in front, shown if hidden: Scopes or Diagnostics.", "name"});
    cli.addOption({"size", "Window size of the screenshot, WxH (default 1440x900).", "WxH"});
    cli.addOption({"selftest", "Run the self-test without a window and exit."});
    cli.process(app);

    if (cli.isSet("selftest")) return runSelfTest();

    const bool screenshot = cli.isSet("screenshot");
    IgnoreMouse ignoreMouse;
    if (screenshot) app.installEventFilter(&ignoreMouse);
    MainWindow win;
    win.setPersistLayout(!screenshot);
    Studio studio(win);

    if (cli.isSet("tab") && !win.toolstrip()->setCurrentTab(cli.value("tab"))) return fail("unknown toolstrip tab " + cli.value("tab"));
    if (cli.isSet("centre") && !win.showCentre(cli.value("centre"))) return fail("unknown centre tab " + cli.value("centre"));

    if (!screenshot) win.restoreSavedLayout();
    else {
        const QStringList wh = cli.value("size").split('x');
        win.resize(wh.size() == 2 && wh[0].toInt() > 0 && wh[1].toInt() > 0 ? QSize(wh[0].toInt(), wh[1].toInt()) : QSize(1440, 900));
    }
    win.show();
    if (cli.isSet("bottom")) {  // after show(): the tab bar of the tabbed docks exists only then
        app.processEvents();
        if (!win.showBottom(cli.value("bottom"))) return fail("unknown bottom dock " + cli.value("bottom"));
    }

    if (cli.isSet("script")) {
        app.processEvents();
        QString error;
        if (!runScript(studio, cli.value("script"), &error)) return fail(error);
    }
    if (screenshot) {
        for (int i = 0; i < 3; ++i) {
            app.processEvents();
            win.canvas()->fitAll();
        }
        studio.refresh(true);
        app.processEvents();
        return win.grab().save(cli.value("screenshot")) ? 0 : 1;
    }
    QTimer::singleShot(0, win.canvas(), &BlockCanvas::fitAll);
    return app.exec();
}
