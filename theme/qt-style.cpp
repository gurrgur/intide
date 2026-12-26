// SPDX-License-Identifier: MIT
#include <QEvent>
#include <QMenuBar>
#include <QPainter>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStylePlugin>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>
#include <QtGlobal>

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
        if (isFileView(widget)) {
            // Dolphin leaves the strip around its file view's scrollbars in
            // the window color.
            widget->setBackgroundRole(QPalette::Base);
            widget->setAutoFillBackground(true);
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
        if (isFileView(widget)) {
            widget->setBackgroundRole(QPalette::NoRole);
            widget->setAutoFillBackground(false);
        }
        QProxyStyle::unpolish(widget);
    }

    bool eventFilter(QObject *object, QEvent *event) override
    {
        // Header bars have another color in inactive windows. Qt repaints a
        // widget on focus changes only when its palette's active and inactive
        // colors differ, and those of Intide's platform theme do not: the bar
        // would keep its old color, except behind buttons that repaint.
        if (event->type() == QEvent::WindowActivate || event->type() == QEvent::WindowDeactivate)
            static_cast<QWidget *>(object)->update();
        return QProxyStyle::eventFilter(object, event);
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
        QProxyStyle::drawControl(element, option, painter, widget);
    }

private:
    static bool isHeaderBar(const QWidget *widget)
    {
        return qobject_cast<const QToolBar *>(widget) || qobject_cast<const QMenuBar *>(widget);
    }

    static bool isFileView(const QWidget *widget)
    {
        return widget->inherits("KItemListContainer");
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
