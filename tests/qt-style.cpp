// SPDX-License-Identifier: MIT
#include <QApplication>
#include <QPluginLoader>
#include <QStyleFactory>
#include <QStylePlugin>
#include <QTabBar>
#include <QTabWidget>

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
