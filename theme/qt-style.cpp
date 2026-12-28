// SPDX-License-Identifier: MIT
#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QEvent>
#include <QLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QPainter>
#include <QPlainTextEdit>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStylePlugin>
#include <QTabBar>
#include <QTabWidget>
#include <QTextEdit>
#include <QToolBar>
#include <QtGlobal>

#include "qt-path-bar.h"

class IntideStyle final : public QProxyStyle
{
public:
    explicit IntideStyle(QStyle *base) : QProxyStyle(base) {}

    using QProxyStyle::polish;
    using QProxyStyle::unpolish;

    void polish(QWidget *widget) override
    {
        QProxyStyle::polish(widget);
        if (isHeaderBar(widget))
            widget->installEventFilter(this);
        if (isFileView(widget) || isFileView(viewportOwner(widget)))
            widget->installEventFilter(this);
        if (PathBar::isBar(widget) || PathBar::isButton(widget))
            widget->installEventFilter(this);
        if (PathBar::isBar(widget))
            PathBar::updateMargins(widget);
        if (hasPaleSelection(widget)) {
            widget->installEventFilter(this);
            setSelectedTextColor(widget, widget->palette().color(QPalette::Text));
        } else if (selectsText(widget) && isInPaleSelection(widget)) {
            // Such as an editor, which inherited the color of the view.
            setSelectedTextColor(widget, QApplication::palette().color(QPalette::HighlightedText));
        }
        auto *bar = qobject_cast<QTabBar *>(widget);
        const auto *tabs = bar ? qobject_cast<const QTabWidget *>(bar->parentWidget()) : nullptr;
        if (tabs && tabs->documentMode() &&
            (tabs->tabPosition() == QTabWidget::North || tabs->tabPosition() == QTabWidget::South)) {
            // Keep the bar full width for the baseline, without stretching individual tabs.
            bar->setExpanding(false);
        }
    }

    void unpolish(QWidget *widget) override
    {
        if (isHeaderBar(widget))
            widget->removeEventFilter(this);
        if (isFileView(widget) || isFileView(viewportOwner(widget)))
            widget->removeEventFilter(this);
        if (PathBar::isBar(widget) || PathBar::isButton(widget))
            widget->removeEventFilter(this);
        if (PathBar::isBar(widget) && widget->layout())
            widget->layout()->setContentsMargins(0, 0, 0, 0);
        if (hasPaleSelection(widget))
            widget->removeEventFilter(this);
        QProxyStyle::unpolish(widget);
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        auto *widget = static_cast<QWidget *>(object);
        // Header bars have another color in inactive windows. Qt repaints a
        // widget on focus changes only when its palette's active and inactive
        // colors differ, and those of Intide's platform theme do not: the bar
        // would keep its old color, except behind buttons that repaint.
        if (isHeaderBar(widget) &&
            (event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate))
            widget->update();
        if (event->type() == QEvent::Paint && isFileView(widget))
            paintAroundViewport(static_cast<const QAbstractScrollArea *>(widget));
        // Dolphin tints the viewport of an inactive split pane.
        if (event->type() == QEvent::PaletteChange && isFileView(viewportOwner(widget)))
            widget->parentWidget()->update();
        if (PathBar::isBar(widget) || PathBar::isButton(widget))
            PathBar::handleEvent(widget, event);
        if (event->type() == QEvent::PaletteChange && hasPaleSelection(widget))
            setSelectedTextColor(widget, widget->palette().color(QPalette::Text));
        return QProxyStyle::eventFilter(object, event);
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget) const override
    {
        if (element == PE_PanelLineEdit && PathBar::isBar(widget)) {
            QProxyStyle::drawPrimitive(element, option, painter, widget);
            const_cast<QWidget *>(widget)->setProperty(PathBar::HasFrame, true);
            drawPathBarHighlights(painter, widget);
            return;
        }
        if (element == PE_PanelButtonCommand && PathBar::isButton(widget) &&
            widget->parentWidget()->property(PathBar::HasFrame).toBool()) {
            PathBar::buttonPaintsPanel(const_cast<QWidget *>(widget));
            return;
        }
        if ((element == PE_IndicatorArrowRight || element == PE_IndicatorArrowLeft) && option &&
            PathBar::isMenuButton(widget)) {
            // Center the arrow in the fill instead of the button.
            QStyleOption arrow(*option);
            arrow.rect.translate(-PathBar::Padding / 2, 0);
            QProxyStyle::drawPrimitive(element, &arrow, painter, widget);
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    void drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                     const QWidget *widget) const override
    {
        const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option);
        if ((element == CE_TabBarTab || element == CE_TabBarTabLabel) && tab &&
            (tab->shape == QTabBar::RoundedNorth || tab->shape == QTabBar::RoundedSouth ||
             tab->shape == QTabBar::TriangularNorth || tab->shape == QTabBar::TriangularSouth)) {
            if (element == CE_TabBarTab)
                QProxyStyle::drawControl(CE_TabBarTabShape, option, painter, widget);
            // Center the visible label ink, not just its font line box.
            painter->save();
            painter->translate(0, 1);
            QProxyStyle::drawControl(CE_TabBarTabLabel, option, painter, widget);
            painter->restore();
            return;
        }
        const auto *item = checkableItem(option);
        if (element == CE_ItemViewItem && item) {
            drawCheckableItem(*item, painter, widget);
            return;
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }

    QRect subElementRect(SubElement element, const QStyleOption *option, const QWidget *widget) const override
    {
        if (const auto *item = checkableItem(option)) {
            if (element == SE_ItemViewItemCheckIndicator)
                return itemCheckRect(*item);
            if (element == SE_ItemViewItemDecoration || element == SE_ItemViewItemText) {
                const auto content = itemBesideCheck(*item, widget);
                return QProxyStyle::subElementRect(element, &content, widget);
            }
        }
        return QProxyStyle::subElementRect(element, option, widget);
    }

    QSize sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size,
                           const QWidget *widget) const override
    {
        const auto *item = checkableItem(option);
        if (type != CT_ItemViewItem || !item)
            return QProxyStyle::sizeFromContents(type, option, size, widget);
        const auto content = itemBesideCheck(*item, widget);
        QSize result = QProxyStyle::sizeFromContents(type, &content, size, widget);
        result.rwidth() += itemCheckIndent(*item, widget);
        return result;
    }

    void drawComplexControl(ComplexControl control, const QStyleOptionComplex *option, QPainter *painter,
                            const QWidget *widget) const override
    {
        const auto *comboBox = qstyleoption_cast<const QStyleOptionComboBox *>(option);
        if (control == CC_ComboBox && comboBox) {
            drawComboBox(*comboBox, painter, widget);
            return;
        }
        // Union draws a spin box's arrows itself, as hairlines as wide as the
        // buttons, whatever the stylesheet says. Draw the chevrons of the other
        // controls in their place.
        const auto *spinBox = qstyleoption_cast<const QStyleOptionSpinBox *>(option);
        if (control != CC_SpinBox || !spinBox || spinBox->buttonSymbols != QAbstractSpinBox::UpDownArrows) {
            QProxyStyle::drawComplexControl(control, option, painter, widget);
            return;
        }
        const QIcon up = QIcon::fromTheme(QStringLiteral("intide-chevron-up-symbolic"));
        const QIcon down = QIcon::fromTheme(QStringLiteral("intide-chevron-down-symbolic"));
        if (up.isNull() || down.isNull()) {
            QProxyStyle::drawComplexControl(control, option, painter, widget);
            return;
        }
        QStyleOptionSpinBox field(*spinBox);
        field.buttonSymbols = QAbstractSpinBox::NoButtons;
        QProxyStyle::drawComplexControl(control, &field, painter, widget);
        drawSpinButton(SC_SpinBoxUp, up, *spinBox, painter, widget);
        drawSpinButton(SC_SpinBoxDown, down, *spinBox, painter, widget);
    }

private:
    static constexpr int ComboArrowSize = 16;

    // Union gives the checkbox of a list item an empty rectangle and paints it
    // from the middle of its space. It cannot be clicked and covers the icon.
    // Lay such items out here: the checkbox, then the item as if it had none.
    static constexpr int ItemCheckSize = 16;
    static constexpr int ItemCheckSpacing = 8;

    static const QStyleOptionViewItem *checkableItem(const QStyleOption *option)
    {
        const auto *item = qstyleoption_cast<const QStyleOptionViewItem *>(option);
        return item && item->features & QStyleOptionViewItem::HasCheckIndicator ? item : nullptr;
    }

    static QRect itemCheckRect(const QStyleOptionViewItem &item)
    {
        // Centered in cells too narrow for the spacing.
        const int margin = qBound(0, (item.rect.width() - ItemCheckSize) / 2, ItemCheckSpacing);
        const QRect rect(item.rect.x() + margin, item.rect.y() + (item.rect.height() - ItemCheckSize) / 2,
                         ItemCheckSize, ItemCheckSize);
        return visualRect(item.direction, item.rect, rect);
    }

    // How far the icon or text has to move to follow the checkbox.
    int itemCheckIndent(const QStyleOptionViewItem &item, const QWidget *widget) const
    {
        // An icon above or below its text is centered with it in the space left.
        if (item.decorationPosition == QStyleOptionViewItem::Top ||
            item.decorationPosition == QStyleOptionViewItem::Bottom)
            return ItemCheckSpacing + ItemCheckSize;
        QStyleOptionViewItem plain(item);
        plain.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        plain.direction = Qt::LeftToRight;
        plain.rect = QRect(0, 0, 1000, 100);
        const bool iconFirst = item.features & QStyleOptionViewItem::HasDecoration &&
            item.decorationPosition == QStyleOptionViewItem::Left;
        const QRect first = QProxyStyle::subElementRect(iconFirst ? SE_ItemViewItemDecoration : SE_ItemViewItemText,
                                                        &plain, widget);
        return qMax(0, ItemCheckSpacing + ItemCheckSize + ItemCheckSpacing - first.x());
    }

    QStyleOptionViewItem itemBesideCheck(const QStyleOptionViewItem &item, const QWidget *widget) const
    {
        QStyleOptionViewItem content(item);
        content.features &= ~QStyleOptionViewItem::HasCheckIndicator;
        const int indent = qMin(itemCheckIndent(item, widget), item.rect.width());
        const bool rightToLeft = item.direction == Qt::RightToLeft;
        // Without a rectangle, as in size hints, there is nothing to move.
        if (indent > 0)
            content.rect.adjust(rightToLeft ? 0 : indent, 0, rightToLeft ? -indent : 0, 0);
        return content;
    }

    void drawCheckableItem(const QStyleOptionViewItem &item, QPainter *painter, const QWidget *widget) const
    {
        QStyleOptionViewItem row(item);
        row.features &= ~(QStyleOptionViewItem::HasCheckIndicator | QStyleOptionViewItem::HasDecoration |
                          QStyleOptionViewItem::HasDisplay);
        row.text.clear();
        row.icon = QIcon();
        QProxyStyle::drawControl(CE_ItemViewItem, &row, painter, widget);

        // The row has its background and focus frame already.
        QStyleOptionViewItem content = itemBesideCheck(item, widget);
        content.features &= ~QStyleOptionViewItem::Alternate;
        content.state &= ~(State_Selected | State_MouseOver | State_HasFocus);
        content.backgroundBrush = Qt::NoBrush;
        if (!content.rect.isEmpty())
            QProxyStyle::drawControl(CE_ItemViewItem, &content, painter, widget);

        QStyleOptionButton check;
        check.rect = itemCheckRect(item);
        check.direction = item.direction;
        check.palette = item.palette;
        check.state = item.state & (State_Enabled | State_Active);
        check.state |= item.checkState == Qt::Checked ? State_On
            : item.checkState == Qt::Unchecked ? State_Off : State_NoChange;
        QProxyStyle::drawPrimitive(PE_IndicatorCheckBox, &check, painter, widget);
    }

    // Union leaves the spacing on both sides of a combo box's arrow, which moves
    // it away from the edge. Qt Quick has it only between text and arrow. Paint
    // the plain area around the arrow that much further to the right.
    void drawComboBox(const QStyleOptionComboBox &option, QPainter *painter, const QWidget *widget) const
    {
        // Union mirrors the arrow's rectangle, but not what it paints.
        QStyleOptionComboBox unmirrored(option);
        unmirrored.direction = Qt::LeftToRight;
        const QRect space = proxy()->subControlRect(CC_ComboBox, &unmirrored, SC_ComboBoxArrow, widget);
        const int spacing = (space.width() - ComboArrowSize) / 2;
        // In a very narrow box the left border would move into view.
        if (spacing <= 0 || space.left() - spacing <= option.rect.left() + 1) {
            QProxyStyle::drawComplexControl(CC_ComboBox, &option, painter, widget);
            return;
        }
        painter->save();
        painter->setClipRegion(QRegion(option.rect) - space, Qt::IntersectClip);
        QProxyStyle::drawComplexControl(CC_ComboBox, &option, painter, widget);
        painter->restore();
        painter->save();
        painter->setClipRect(space, Qt::IntersectClip);
        painter->translate(spacing, 0);
        QProxyStyle::drawComplexControl(CC_ComboBox, &option, painter, widget);
        painter->restore();
    }

    void drawPathBarHighlights(QPainter *painter, const QWidget *bar) const
    {
        for (const auto *button : bar->findChildren<QAbstractButton *>(Qt::FindDirectChildrenOnly)) {
            if (!button->isVisible() || PathBar::highlightOf(button) == PathBar::NoHighlight)
                continue;
            QStyleOptionButton fill;
            fill.initFrom(button);
            fill.rect = PathBar::fillRect(button);
            fill.features = QStyleOptionButton::Flat;
            fill.state |= State_MouseOver;
            if (PathBar::highlightOf(button) == PathBar::Pressed)
                fill.state |= State_Sunken;
            QProxyStyle::drawPrimitive(PE_PanelButtonCommand, &fill, painter, button);
        }
    }

    void drawSpinButton(SubControl button, const QIcon &icon, const QStyleOptionSpinBox &option, QPainter *painter,
                        const QWidget *widget) const
    {
        const bool isUp = button == SC_SpinBoxUp;
        const bool enabled = option.state & State_Enabled &&
            option.stepEnabled & (isUp ? QAbstractSpinBox::StepUpEnabled : QAbstractSpinBox::StepDownEnabled);
        // Keep clear of the field's border.
        const QRect rect = proxy()->subControlRect(CC_SpinBox, &option, button, widget)
                               .adjusted(2, isUp ? 2 : 0, -2, isUp ? 0 : -2);
        if (enabled && option.activeSubControls == button && option.state & (State_MouseOver | State_Sunken)) {
            QColor fill = option.palette.color(QPalette::Text);
            fill.setAlphaF(option.state & State_Sunken ? 0.14 : 0.08);
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            painter->setBrush(fill);
            painter->drawRoundedRect(rect, 2, 2);
            painter->restore();
        }
        QRect iconRect(0, 0, 16, 16);
        iconRect.moveCenter(rect.center());
        icon.paint(painter, iconRect, Qt::AlignCenter, enabled ? QIcon::Normal : QIcon::Disabled);
    }

    static bool isHeaderBar(const QWidget *widget)
    {
        return qobject_cast<const QToolBar *>(widget) || qobject_cast<const QMenuBar *>(widget);
    }

    // Dolphin's folder panel is the same class, but has the window color.
    static bool isFileView(const QWidget *widget)
    {
        return qobject_cast<const QAbstractScrollArea *>(widget) && widget->inherits("KItemListContainer") &&
            widget->parentWidget() &&
            widget->parentWidget()->inherits("DolphinView");
    }

    // The palette's color for selected text is meant for the accent color, but
    // the stylesheet fills the selected items of views in a pale one. Union uses
    // the stylesheet's text color. Dolphin and the delegates of some apps paint
    // the text themselves, in the color of the palette.
    static bool hasPaleSelection(const QWidget *widget)
    {
        // Union ignores the stylesheet's text color in widgets with a palette of
        // their own. Headers have a dim one, and nothing to select.
        if (qobject_cast<const QHeaderView *>(widget))
            return false;
        return qobject_cast<const QAbstractItemView *>(widget) || widget->inherits("KItemListContainer");
    }

    static bool isInPaleSelection(const QWidget *widget)
    {
        while (!widget->isWindow() && (widget = widget->parentWidget()))
            if (hasPaleSelection(widget))
                return true;
        return false;
    }

    static bool selectsText(const QWidget *widget)
    {
        if (const auto *label = qobject_cast<const QLabel *>(widget))
            return label->textInteractionFlags() & Qt::TextSelectableByMouse;
        return qobject_cast<const QLineEdit *>(widget) || qobject_cast<const QTextEdit *>(widget) ||
            qobject_cast<const QPlainTextEdit *>(widget);
    }

    static void setSelectedTextColor(QWidget *widget, const QColor &color)
    {
        // Some widgets answer a new palette with another one: do it only once.
        static bool changing = false;
        if (changing)
            return;
        QPalette palette = widget->palette();
        palette.setColor(QPalette::Active, QPalette::HighlightedText, color);
        palette.setColor(QPalette::Inactive, QPalette::HighlightedText, color);
        changing = true;
        widget->setPalette(palette);
        changing = false;
    }

    static const QWidget *viewportOwner(const QWidget *widget)
    {
        const auto *area = qobject_cast<const QAbstractScrollArea *>(widget->parentWidget());
        return area && area->viewport() == widget ? area : nullptr;
    }

    // Dolphin leaves the strip around its file view's scrollbars in the window
    // color. Continue the viewport's color there. The viewport is a scroll area
    // too and leaves a gap of its own.
    static void paintAroundViewport(const QAbstractScrollArea *area)
    {
        const QWidget *content = area->viewport();
        if (const auto *view = qobject_cast<const QAbstractScrollArea *>(content))
            content = view->viewport();
        QPainter painter(const_cast<QAbstractScrollArea *>(area));
        painter.setClipRegion(QRegion(area->rect()) - QRect(content->mapTo(area, QPoint()), content->size()));
        painter.fillRect(area->rect(), area->viewport()->palette().brush(QPalette::Base));
    }
};

class IntideStylePlugin final : public QStylePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QStyleFactoryInterface" FILE "qt-style.json")

public:
    QStyle *create(const QString &key) override
    {
        if (key != QStringLiteral("intide-union"))
            return nullptr;
        // The Union style name lives in an environment variable, which is easy
        // to lose for apps started outside the session manager.
        if (qEnvironmentVariableIsEmpty("UNION_STYLE_NAME"))
            qputenv("UNION_STYLE_NAME", "intide-win11");
        auto *base = QStyleFactory::create(QStringLiteral("union"));
        return base ? new IntideStyle(base) : nullptr;
    }
};

#include "qt-style.moc"
