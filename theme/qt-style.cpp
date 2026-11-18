// SPDX-License-Identifier: MIT
#include <QPainter>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStylePlugin>
#include <QTabBar>
#include <QTabWidget>

class WfdeStyle final : public QProxyStyle
{
public:
    explicit WfdeStyle(QStyle *base) : QProxyStyle(base) {}

    QRect subElementRect(SubElement element, const QStyleOption *option, const QWidget *widget) const override
    {
        if (element == SE_TabWidgetTabBar) {
            const auto *tabs = qobject_cast<const QTabWidget *>(widget);
            const auto *frame = qstyleoption_cast<const QStyleOptionTabWidgetFrame *>(option);
            if (tabs && frame && tabs->documentMode() &&
                (tabs->tabPosition() == QTabWidget::North || tabs->tabPosition() == QTabWidget::South)) {
                // Document mode tells Qt to span the page even when the labels are short.
                auto compact = *frame;
                compact.tabBarSize.setWidth(qMin(frame->tabBarSize.width(), tabs->tabBar()->sizeHint().width()));
                return QProxyStyle::subElementRect(element, &compact, widget);
            }
        }
        return QProxyStyle::subElementRect(element, option, widget);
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
};

class WfdeStylePlugin final : public QStylePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QStyleFactoryInterface" FILE "qt-style.json")

public:
    QStyle *create(const QString &key) override
    {
        if (key != QStringLiteral("wfde-union"))
            return nullptr;
        auto *base = QStyleFactory::create(QStringLiteral("union"));
        return base ? new WfdeStyle(base) : nullptr;
    }
};

#include "qt-style.moc"
