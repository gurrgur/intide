// SPDX-License-Identifier: MIT
#pragma once

#include <QAbstractButton>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QLayout>
#include <QResizeEvent>
#include <QTimer>
#include <QVariant>
#include <QWidget>

// The path bar of Dolphin and of KDE's file dialogs, KUrlNavigator. Its buttons
// leave 5px beside their text, whatever the style says, and fill their whole
// height when hovered, over the border of the bar. Make them wider, and let the
// bar paint the fill below them: it can start a bit before the button.
namespace PathBar
{
constexpr int Inset = 3; // from the bar's edge to the fill
constexpr int Padding = 4; // on top of KDE's
constexpr int LongestName = 150; // KDE lets longer ones shrink to this

constexpr char HasFrame[] = "_intide_has_frame";
constexpr char HighlightProperty[] = "_intide_highlight";
constexpr char PaintedPanel[] = "_intide_painted_panel";

enum Highlight { NoHighlight, Hovered, Pressed };

inline int highlightOf(const QWidget *button)
{
    return button->property(HighlightProperty).toInt();
}

inline bool isBar(const QWidget *widget)
{
    return widget && widget->inherits("KUrlNavigator");
}

inline bool isMenuButton(const QWidget *widget)
{
    return widget && widget->inherits("KDEPrivate::KUrlNavigatorDropDownButton");
}

// Shows an icon instead of text. Dolphin has it while its places panel is hidden.
inline bool isPlacesButton(const QWidget *widget)
{
    return widget && widget->inherits("KDEPrivate::KUrlNavigatorPlacesSelector");
}

inline bool isButton(const QWidget *widget)
{
    return widget && isBar(widget->parentWidget()) &&
        (widget->inherits("KDEPrivate::KUrlNavigatorButton") ||
         widget->inherits("KDEPrivate::KUrlNavigatorSchemeCombo") || isMenuButton(widget) || isPlacesButton(widget));
}

// Without its text field, which has a frame of its own.
inline bool showsButtons(const QWidget *bar)
{
    const auto *field = bar->findChild<QComboBox *>(Qt::FindDirectChildrenOnly);
    return !field || field->isHidden();
}

inline bool startsWithPlaces(const QWidget *bar)
{
    for (const auto *button : bar->findChildren<QAbstractButton *>(Qt::FindDirectChildrenOnly))
        if (isPlacesButton(button))
            return !button->isHidden();
    return false;
}

// KDE has more space on the right of the text, in right-to-left layouts too.
inline QRect fillRect(const QWidget *button)
{
    return button->geometry().adjusted(isPlacesButton(button) ? 0 : -Padding, Inset, 0, -Inset);
}

inline void updateMargins(QWidget *bar)
{
    if (!bar->layout())
        return;
    QMargins margins;
    if (showsButtons(bar)) {
        if (bar->layoutDirection() == Qt::RightToLeft)
            margins.setRight(Inset);
        else
            margins.setLeft(startsWithPlaces(bar) ? Inset : Inset + Padding);
    }
    if (bar->layout()->contentsMargins() != margins)
        bar->layout()->setContentsMargins(margins);
}

// KDE decides by the minimum widths which buttons fit, but sets them before it
// knows the height, which the width of the arrow depends on.
inline void updateWidth(QWidget *button)
{
    QWidget *bar = button->parentWidget();
    if (isPlacesButton(button) || button->height() != bar->height())
        return;
    const int width = qMin(button->sizeHint().width(), LongestName) + Padding;
    if (button->minimumWidth() == width)
        return;
    button->setMinimumWidth(width);
    QCoreApplication::postEvent(bar, new QResizeEvent(bar->size(), bar->size()));
}

inline void setHighlight(QWidget *button, Highlight highlight)
{
    if (highlightOf(button) == highlight)
        return;
    button->setProperty(HighlightProperty, int(highlight));
    // Not at once: this happens while the button paints.
    QTimer::singleShot(0, button, [button] { button->parentWidget()->update(fillRect(button)); });
}

// Only the button knows whether it is highlighted, for it also is while its
// menu is open or a file is dragged over it. It tells by painting its panel.
inline void buttonPaintsPanel(QWidget *button)
{
    button->setProperty(PaintedPanel, true);
    setHighlight(button, static_cast<QAbstractButton *>(button)->isDown() ? Pressed : Hovered);
}

inline void buttonIsAboutToPaint(QWidget *button)
{
    if (highlightOf(button) == NoHighlight)
        return;
    button->setProperty(PaintedPanel, false);
    QTimer::singleShot(0, button, [button] {
        if (!button->property(PaintedPanel).toBool())
            setHighlight(button, NoHighlight);
    });
}

inline void handleEvent(QWidget *widget, const QEvent *event)
{
    if (isBar(widget)) {
        // Set again if the bar paints one. Apps can turn it off.
        if (event->type() == QEvent::Paint)
            widget->setProperty(HasFrame, false);
        if (event->type() != QEvent::LayoutRequest)
            return;
        updateMargins(widget);
        for (auto *child : widget->findChildren<QWidget *>(Qt::FindDirectChildrenOnly))
            if (isButton(child))
                updateWidth(child);
        return;
    }
    switch (event->type()) {
    case QEvent::Resize:
        updateWidth(widget);
        [[fallthrough]];
    case QEvent::Move:
    case QEvent::Hide:
        // Qt repaints where the button was, but the fill reaches further.
        if (highlightOf(widget) != NoHighlight)
            widget->parentWidget()->update();
        break;
    case QEvent::Paint:
        buttonIsAboutToPaint(widget);
        break;
    default:
        break;
    }
}
}
