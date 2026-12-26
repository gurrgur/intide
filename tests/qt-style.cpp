// SPDX-License-Identifier: MIT
#include <QApplication>
#include <QMainWindow>
#include <QMenuBar>
#include <QPaintEvent>
#include <QPalette>
#include <QPluginLoader>
#include <QStyleFactory>
#include <QStylePlugin>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>

template<typename Bar>
class CountingBar : public Bar
{
public:
    int fullPaints = 0;

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (event->rect() == this->rect())
            ++fullPaints;
        Bar::paintEvent(event);
    }
};

// The header has its own color in inactive windows, so the whole bar has to be
// repainted when the window gains or loses focus. Qt only does that by itself
// when the palette's active and inactive colors differ; ours do not.
template<typename Bar>
static bool repaintsOnFocusChange(CountingBar<Bar> &bar)
{
    for (auto type : {QEvent::WindowActivate, QEvent::WindowDeactivate}) {
        QApplication::processEvents();
        bar.fullPaints = 0;
        QEvent event(type);
        QApplication::sendEvent(&bar, &event);
        QApplication::processEvents();
        if (!bar.fullPaints)
            return false;
    }
    return true;
}

static bool headerFollowsFocus()
{
    QMainWindow window;
    QPalette palette = window.palette();
    for (int role = 0; role < QPalette::NColorRoles; ++role) {
        const auto colorRole = static_cast<QPalette::ColorRole>(role);
        palette.setBrush(QPalette::Inactive, colorRole, palette.brush(QPalette::Active, colorRole));
    }
    window.setPalette(palette);
    auto *menuBar = new CountingBar<QMenuBar>;
    menuBar->addMenu(QStringLiteral("File"));
    window.setMenuBar(menuBar);
    auto *toolBar = new CountingBar<QToolBar>;
    toolBar->addAction(QStringLiteral("Back"));
    window.addToolBar(toolBar);
    window.resize(400, 200);
    window.show();
    return repaintsOnFocusChange(*menuBar) && repaintsOnFocusChange(*toolBar);
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    if (!QStyleFactory::keys().contains(QStringLiteral("union"), Qt::CaseInsensitive))
        return 77;

    QPluginLoader loader(QString::fromLocal8Bit(argv[1]));
    auto *plugin = qobject_cast<QStylePlugin *>(loader.instance());
    if (!plugin)
        return 1;
    auto *style = plugin->create(QStringLiteral("intide-union"));
    if (!style)
        return 1;
    app.setStyle(style);

    if (!headerFollowsFocus())
        return 1;

    QTabWidget tabs;
    tabs.setDocumentMode(true);
    tabs.tabBar()->setExpanding(true); // Dolphin's View settings
    tabs.addTab(new QWidget, QStringLiteral("General"));
    tabs.addTab(new QWidget, QStringLiteral("Details"));
    tabs.resize(800, 240);
    tabs.show();
    app.processEvents();
    auto *bar = tabs.tabBar();
    if (bar->width() != tabs.width() || bar->tabRect(1).right() >= bar->width() / 2)
        return 1;
    const auto rendered = bar->grab().toImage();
    const auto y = rendered.height() - 1;
    const auto x = rendered.width() / 2;
    if (rendered.pixel(x, y) == rendered.pixel(x, y - 1) ||
        rendered.pixel(x, y) != rendered.pixel(rendered.width() - 1, y))
        return 1;
    tabs.resize(150, 240);
    app.processEvents();
    return bar->width() > tabs.width();
}
