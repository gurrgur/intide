// SPDX-License-Identifier: MIT
#include <QAbstractScrollArea>
#include <QApplication>
#include <QComboBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QMenuBar>
#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QPluginLoader>
#include <QPushButton>
#include <QStyleFactory>
#include <QStylePlugin>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>
#include <QTreeWidget>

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

// Named like the path bar of KDE's file widgets and painted the same way.
class KUrlNavigator : public QWidget
{
    Q_OBJECT
public:
    using QWidget::QWidget;
    bool framed = true;
    int resizes = 0;

protected:
    void resizeEvent(QResizeEvent *) override { ++resizes; }
    void paintEvent(QPaintEvent *) override
    {
        if (!framed)
            return;
        QPainter painter(this);
        QStyleOptionFrame option;
        option.initFrom(this);
        option.frameShape = QFrame::StyledPanel;
        style()->drawPrimitive(QStyle::PE_PanelLineEdit, &option, &painter, this);
    }
};

namespace KDEPrivate
{
class KUrlNavigatorButton : public QPushButton
{
    Q_OBJECT
public:
    explicit KUrlNavigatorButton(QWidget *parent)
        : QPushButton(parent)
    {
        setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
        setMinimumHeight(28);
    }
    QSize sizeHint() const override { return {60, 28}; }
    bool highlighted = false;

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        QStyleOptionButton option;
        option.initFrom(this);
        option.features = QStyleOptionButton::Flat;
        option.state |= QStyle::State_MouseOver;
        if (highlighted)
            style()->drawPrimitive(QStyle::PE_PanelButtonCommand, &option, &painter, this);
    }
};
}

// Path bar buttons are wider than KDE makes them. Their fill starts before the
// button, keeps clear of the bar's border and follows the button's state.
static bool pathBarButtonsHaveRoom()
{
    // Union crashes when a field has no parent.
    QWidget window;
    KUrlNavigator bar(&window);
    auto *layout = new QHBoxLayout(&bar);
    layout->setSpacing(0);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *first = new KDEPrivate::KUrlNavigatorButton(&bar);
    auto *second = new KDEPrivate::KUrlNavigatorButton(&bar);
    layout->addWidget(first);
    layout->addWidget(second);
    layout->addStretch();
    bar.setFixedSize(300, 28);
    window.show();
    // Changes of the fill are painted after the button.
    const auto settledImage = [&bar] {
        for (int i = 0; i < 3; ++i) {
            bar.grab();
            QApplication::processEvents();
        }
        return bar.grab().toImage();
    };
    const auto plain = settledImage();
    if (first->x() <= 0 || first->width() <= first->sizeHint().width() || second->x() != first->geometry().right() + 1)
        return false;

    const auto changedArea = [&plain](const QImage &image) {
        QRect area;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                if (image.pixel(x, y) != plain.pixel(x, y))
                    area |= QRect(x, y, 1, 1);
        return area;
    };
    const auto isFill = [&](const QRect &area) {
        return second->geometry().adjusted(-4, 3, 0, -3).contains(area) && area.left() < second->x();
    };
    second->highlighted = true;
    const auto hovered = settledImage();
    second->setDown(true);
    const auto pressed = settledImage();
    if (!isFill(changedArea(hovered)) || !isFill(changedArea(pressed)) || pressed == hovered)
        return false;
    second->setDown(false);
    second->highlighted = false;
    if (settledImage() != plain)
        return false;

    // KDE goes back to its own width with every new text. It has to lay out the
    // bar again then, because it hides the buttons that do not fit.
    const int width = second->width();
    bar.resizes = 0;
    second->setMinimumWidth(second->sizeHint().width());
    settledImage();
    if (second->width() != width || !bar.resizes)
        return false;

    // Without its frame, the bar does not paint and the button has to.
    bar.framed = false;
    const auto frameless = settledImage();
    second->highlighted = true;
    if (settledImage() == frameless)
        return false;

    // The text field that replaces the buttons has a frame of its own.
    first->hide();
    second->hide();
    auto *field = new QComboBox(&bar);
    layout->insertWidget(0, field);
    field->show();
    settledImage();
    return field->x() == 0;
}

// Selected items are pale, selected text has the accent color: their texts need
// different colors, in the editor of an item too. Some widgets, like KDE's text
// field, answer every new palette with one of their own. That must not go on
// forever.
class StubbornView : public QListWidget
{
protected:
    void changeEvent(QEvent *event) override
    {
        QListWidget::changeEvent(event);
        if (event->type() != QEvent::PaletteChange)
            return;
        QPalette own = palette();
        own.setColor(QPalette::HighlightedText, Qt::red);
        setPalette(own);
    }
};

static bool selectedTextIsLegible()
{
    const QPalette original = QApplication::palette();
    QPalette palette = original;
    palette.setColor(QPalette::Text, QColor(50, 50, 55));
    palette.setColor(QPalette::HighlightedText, Qt::white);
    QApplication::setPalette(palette);
    const auto selectedText = [](const QWidget &widget) { return widget.palette().color(QPalette::HighlightedText); };

    // Union crashes when a field has no parent.
    QWidget window;
    QLineEdit field(&window);
    window.show();
    QListWidget list;
    auto *item = new QListWidgetItem(QStringLiteral("Item"), &list);
    item->setFlags(item->flags() | Qt::ItemIsEditable);
    list.show();
    list.editItem(item);
    QApplication::processEvents();
    const auto *editor = list.findChild<QLineEdit *>();
    if (selectedText(field) != Qt::white || selectedText(list) != QColor(50, 50, 55) || !editor ||
        selectedText(*editor) != Qt::white)
        return false;

    // As when the color scheme changes
    palette.setColor(QPalette::Text, QColor(10, 20, 30));
    QApplication::setPalette(palette);
    QApplication::processEvents();
    if (selectedText(list) != QColor(10, 20, 30) || selectedText(*editor) != Qt::white)
        return false;

    // Dolphin paints the names of files itself.
    KItemListContainer files;
    QLabel label(QStringLiteral("Label"), &files);
    label.setTextInteractionFlags(Qt::TextSelectableByMouse);
    files.show();
    QApplication::processEvents();
    if (selectedText(files) != QColor(10, 20, 30) || selectedText(label) != Qt::white)
        return false;

    // Union takes a palette of its own as a reason to ignore the stylesheet.
    QTreeWidget tree;
    tree.show();
    QApplication::processEvents();
    if (tree.header()->testAttribute(Qt::WA_SetPalette) || selectedText(tree) != QColor(10, 20, 30))
        return false;

    StubbornView stubborn;
    stubborn.show();
    QApplication::processEvents();
    QApplication::setPalette(original);
    return true;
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
        !comboBoxArrowIsAtTheEnd(QStyleFactory::create(QStringLiteral("union"))) || !pathBarButtonsHaveRoom() ||
        !selectedTextIsLegible())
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
