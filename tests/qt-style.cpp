// SPDX-License-Identifier: MIT
#include <QApplication>
#include <QListWidget>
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

// Union gives a list item's checkbox no size: it could not be clicked and
// covered the icon.
static bool listCheckBoxesHaveRoom()
{
    QListWidget list;
    QPixmap pixmap(16, 16);
    pixmap.fill(Qt::red);
    QStyleOptionViewItem item;
    item.initFrom(&list);
    item.widget = &list;
    item.rect = QRect(0, 0, 200, 28);
    item.decorationSize = pixmap.size();
    item.icon = pixmap;
    item.text = QStringLiteral("Item");
    item.checkState = Qt::Checked;
    item.features = QStyleOptionViewItem::HasDisplay | QStyleOptionViewItem::HasDecoration;
    const auto rect = [&](QStyle::SubElement element) {
        return list.style()->subElementRect(element, &item, &list);
    };
    const auto width = [&] {
        return list.style()->sizeFromContents(QStyle::CT_ItemViewItem, &item, QSize(), &list).width();
    };
    const auto plainText = rect(QStyle::SE_ItemViewItemText);
    const auto plainWidth = width();
    item.features |= QStyleOptionViewItem::HasCheckIndicator;
    const auto check = rect(QStyle::SE_ItemViewItemCheckIndicator);
    const auto icon = rect(QStyle::SE_ItemViewItemDecoration);
    const auto text = rect(QStyle::SE_ItemViewItemText);
    return check.width() >= 16 && check.height() >= 16 && item.rect.contains(check) &&
        check.right() < icon.left() && icon.right() < text.left() &&
        width() - plainWidth == text.left() - plainText.left();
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

    if (!headerFollowsFocus() || !listCheckBoxesHaveRoom())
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
