// SPDX-License-Identifier: MIT
#include <QAbstractScrollArea>
#include <QApplication>
#include <QComboBox>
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
    if (check.width() < 16 || check.height() < 16 || !item.rect.contains(check) ||
        check.right() >= icon.left() || icon.right() >= text.left() ||
        width() - plainWidth != text.left() - plainText.left())
        return false;

    // A table column with nothing but the checkbox
    item.rect.setWidth(20);
    if (!item.rect.contains(rect(QStyle::SE_ItemViewItemCheckIndicator)))
        return false;

    // Icons above their text
    item.rect = QRect(0, 0, 100, 80);
    item.decorationPosition = QStyleOptionViewItem::Top;
    item.decorationAlignment = Qt::AlignCenter;
    const auto topCheck = rect(QStyle::SE_ItemViewItemCheckIndicator);
    return topCheck.width() >= 16 && item.rect.contains(topCheck) &&
        !topCheck.intersects(rect(QStyle::SE_ItemViewItemDecoration));
}

// Named like Dolphin's widgets, which the style recognizes by class.
class DolphinView : public QWidget
{
    Q_OBJECT
};

class KItemListContainer : public QAbstractScrollArea
{
    Q_OBJECT
public:
    using QAbstractScrollArea::QAbstractScrollArea;
};

// The strip around the scrollbars continues the file view's color, which
// Dolphin makes translucent in an inactive split pane, and no other view's.
static bool fileViewFillsScrollBarStrip()
{
    const auto stripMatches = [](QWidget &parent, const QColor &base) {
        KItemListContainer container(&parent);
        container.setFrameShape(QFrame::NoFrame);
        container.setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
        QPalette palette = container.viewport()->palette();
        palette.setColor(QPalette::Window, Qt::black);
        parent.setPalette(palette);
        parent.setAutoFillBackground(true);
        palette.setColor(QPalette::Base, base);
        container.viewport()->setPalette(palette);
        container.viewport()->setBackgroundRole(QPalette::Base);
        container.viewport()->setAutoFillBackground(true);
        container.resize(200, 100);
        parent.resize(200, 100);
        parent.show();
        QApplication::processEvents();
        const auto matches = [&] {
            const auto image = parent.grab().toImage();
            const int y = image.height() / 2;
            return image.pixel(image.width() - 2, y) == image.pixel(2, y);
        };
        const bool before = matches();
        // Dolphin changes it when the other pane becomes active.
        palette.setColor(QPalette::Base, Qt::red);
        container.viewport()->setPalette(palette);
        QApplication::processEvents();
        return before && matches();
    };
    DolphinView active, inactive;
    QWidget panel;
    return stripMatches(active, Qt::white) && stripMatches(inactive, QColor(255, 255, 255, 150)) &&
        !stripMatches(panel, Qt::white);
}

// The spacing beside a combo box's arrow is all on the side of the text.
static bool comboBoxArrowIsAtTheEnd(QStyle *plainUnion)
{
    QComboBox box;
    box.resize(200, box.sizeHint().height());
    box.show();
    QApplication::processEvents();
    QStyleOptionComboBox option;
    option.initFrom(&box);
    option.subControls = QStyle::SC_All;
    const QRect space = box.style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, &box);
    const QRect start(space.topLeft(), QSize(space.width() - 16, space.height()));
    const QRect end(space.right() - 15, space.top(), 16, space.height());
    const auto hasInk = [&box](const QRect &area) {
        const auto image = box.grab(area).toImage();
        for (int x = 0; x < image.width(); ++x)
            for (int y = 0; y < image.height(); ++y)
                if (image.pixel(x, y) != image.pixel(0, 0))
                    return true;
        return false;
    };
    const bool atTheEnd = space.width() > 16 && !hasInk(start) && hasInk(end);
    // Union draws no arrow at all without a platform theme that has icons.
    box.setStyle(plainUnion);
    return atTheEnd || !hasInk(space);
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

    if (!headerFollowsFocus() || !listCheckBoxesHaveRoom() || !fileViewFillsScrollBarStrip() ||
        !comboBoxArrowIsAtTheEnd(QStyleFactory::create(QStringLiteral("union"))))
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

#include "qt-style.moc"
