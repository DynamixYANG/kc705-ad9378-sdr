// kc705-gui: Qt configuration tool for KC705 + AD9378-2 (status, LO, gains, profiles, use cases,
// calibrations, JESD, DDR3 capture, registers, BIST placeholders). Usage: kc705-gui [libkc705 args]
//   kc705-gui transport=pcie            (default)
//   kc705-gui transport=sfp,addr=192.168.10.2
//   kc705-gui transport=mock            (simulated board, no hardware)
#include <QApplication>
#include <QPushButton>
#include <QDir>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTimer>

#include <functional>

#include "MainWindow.hpp"

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    QApplication::setApplicationName("kc705-gui");
    QString args;
    bool autoConnect = false;
    QString shots; // --shots DIR: connect, exercise INIT / LO / capture, save a PNG of every tab, quit
    for (int i = 1; i < argc; i++) {
        const QString a = argv[i];
        if (a == "--connect") autoConnect = true;
        else if (a == "--shots" && i + 1 < argc) shots = argv[++i];
        else args = a;
    }
    if (!shots.isEmpty()) autoConnect = true;
    MainWindow w(args);
    w.show();
    if (autoConnect) QTimer::singleShot(0, &w, [&w] { w.findChild<QPushButton *>("connectButton")->click(); });
    if (!shots.isEmpty()) {
        QDir().mkpath(shots);
        auto *tabs = w.findChild<QTabWidget *>();
        auto click = [&w](const QString &text) {
            for (auto *b : w.findChildren<QPushButton *>())
                if (b->text() == text) {
                    b->click();
                    return;
                }
        };
        // script driven by the log: each step starts when the previous one reported back (the real board's
        // INIT takes ~35 s, the mock's well under a second); gives up after 180 s
        auto *timer = new QTimer(&w);
        auto *stage = new int(0);
        auto *elapsed = new int(0);
        QObject::connect(timer, &QTimer::timeout, &w, [&, timer, stage, elapsed] {
            const QString log = w.findChild<QPlainTextEdit *>()->toPlainText();
            *elapsed += 250;
            if (*stage == 0 && log.contains("已连接")) {
                click("INIT（完整 bring-up）");
                *stage = 1;
            } else if (*stage == 1 && log.contains("INIT") && log.contains(" 完成")) {
                click("设置 RF LO");
                *stage = 2;
            } else if (*stage == 2 && log.contains("RF LO 读回")) {
                tabs->setCurrentIndex(5);
                click("采集");
                *stage = 3;
            } else if ((*stage == 3 && log.contains("采集完成")) || log.contains("[错误]") || *elapsed > 180000) {
                timer->stop();
                QTimer::singleShot(1500, &w, [&] { // let the status poll refresh
                    for (int i = 0; i < tabs->count(); i++) {
                        tabs->setCurrentIndex(i);
                        QApplication::processEvents();
                        w.grab().save(QString("%1/tab%2.png").arg(shots).arg(i));
                    }
                    const QString l = w.findChild<QPlainTextEdit *>()->toPlainText();
                    fprintf(stderr, "%s\n", l.toUtf8().constData());
                    const bool ok = l.contains("已连接") && l.contains(" 完成") && l.contains("RF LO 读回") &&
                                    l.contains("采集完成") && !l.contains("[错误]");
                    fprintf(stderr, "self-test %s\n", ok ? "PASSED" : "FAILED");
                    app.exit(ok ? 0 : 1);
                });
            }
        });
        timer->start(250);
    }
    return app.exec();
}
