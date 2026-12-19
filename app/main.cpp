#include <QApplication>
#include <QMainWindow>
#include <QTabBar>
#include <QVBoxLayout>
#include <QWebEngineView>
#include <QWebEnginePage>
#include <QUrl>
#include <QTimer>
#include <QDebug>

// One web view keeps all three panels on the same polling and event timeline.
int main(int argc, char **argv) {
    QApplication application(argc, argv);
    QMainWindow window;
    auto *content = new QWidget(&window);
    auto *layout = new QVBoxLayout(content);
    auto *tabs = new QTabBar(content);
    auto *view = new QWebEngineView(content);
    const QStringList anchors{"acceptor", "cgi", "cache", "shield", "overview"};
    for (const QString &title : QStringList{"Acceptor", "CGI", "Cache", "Rate Shield", "Overview"})
        tabs->addTab(title);
    tabs->setCurrentIndex(4);
    layout->addWidget(tabs);
    layout->addWidget(view,1);
    window.setCentralWidget(content);
    window.setWindowTitle("B15 | Mini Web Request Server");
    window.resize(1280,840);
    QObject::connect(tabs, &QTabBar::currentChanged, view, [view,anchors](int i) {
        if (i>=0 && i<anchors.size())
            view->page()->runJavaScript(QStringLiteral("document.getElementById('%1')?.scrollIntoView()").arg(anchors.at(i)));
    });
    view->setUrl(QUrl("http://127.0.0.1:8081/"));
    window.show();
    // Optional integration test. Run with a live local server and sample traffic.
    if (application.arguments().contains("--smoke-test")) {
        auto *timer = new QTimer(&window);
        timer->setInterval(1400);
        QObject::connect(timer, &QTimer::timeout, &window,
                         [&, timer, view, tabs, anchors, step = -1, pending = false]() mutable {
            if (pending) return;
            pending = true;
            const QString target = anchors.at(step < 0 ? 4 : step);
            const QString check = QStringLiteral(R"JS(
                (function(){
                    const text = id => document.getElementById(id)?.textContent.trim();
                    const box = document.getElementById('%1')?.getBoundingClientRect();
                    if (!box || box.bottom <= 0 || box.top >= innerHeight) return '';
                    if (!(Number(text('workersOnline')) > 0 &&
                          Number(text('cacheHits').replace(/,/g,'')) > 0 &&
                          text('cgiRuntime').endsWith('ms') &&
                          text('shieldState') === 'ACTIVE')) return '';
                    return [text('workersOnline'), text('cacheHits'), text('cgiRuntime'),
                            text('shieldState')].join(' / ');
                })()
            )JS").arg(target);
            view->page()->runJavaScript(check, [&, target, tabs, timer](const QVariant &result) {
                pending = false;
                if (result.toString().isEmpty()) return;
                if (step >= 0) {
                    qInfo().noquote() << "PASS" << target << result.toString();
                }
                if (++step == 5) {
                    timer->stop();
                    // Let the compositor present the final frame after scrolling.
                    QTimer::singleShot(12000, &window, [&window, &application]() {
                        application.exit(window.grab().save("qt-overview.png") ? 0 : 2);
                    });
                } else {
                    tabs->setCurrentIndex(step);
                }
            });
        });
        QTimer::singleShot(180000, &window, [&application]() {
            qWarning("Smoke test timed out. Check server traffic and panel visibility.");
            application.exit(1);
        });
        timer->start();
    }
    return application.exec();
}
