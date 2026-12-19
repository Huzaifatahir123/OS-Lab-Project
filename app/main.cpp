#include <QApplication>
#include <QMainWindow>
#include <QTabBar>
#include <QVBoxLayout>
#include <QWebEngineView>
#include <QWebEnginePage>
#include <QUrl>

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
    return application.exec();
}
