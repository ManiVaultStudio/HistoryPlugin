#include "HistoryWidget.h"
#include "HistoryModel.h"

#include <QApplication>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>

namespace history {
namespace {

// Two lines keep the action and its result readable in a narrow dock.
// Expanded detail rows use the ordinary Qt delegate.
class EntryDelegate final : public QStyledItemDelegate
{
public:
    EntryDelegate(HistoryWidget::IconProvider icon, QObject* parent) :
        QStyledItemDelegate(parent), _icon(icon) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (index.parent().isValid())
            return QStyledItemDelegate::sizeHint(option, index) + QSize(0, 4);
        return { 160, 2 * option.fontMetrics.height() + 12 };
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        if (index.parent().isValid()) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }

        QStyleOptionViewItem row(option);
        initStyleOption(&row, index);
        row.text.clear();
        const auto* style = row.widget ? row.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &row, painter, row.widget);

        painter->save();
        painter->setClipRect(row.rect);
        const auto selected = row.state.testFlag(QStyle::State_Selected);
        const auto foreground = row.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
        painter->setPen(foreground);

        const int lineHeight = row.fontMetrics.height();
        const auto bounds = row.rect.adjusted(4, 5, -8, -5);
        const auto iconName = index.data(HistoryModel::IconName).toString();
        if (!_icons.contains(iconName))
            _icons.insert(iconName, _icon(iconName));
        _icons[iconName].paint(painter, QRect(bounds.topLeft(), QSize(lineHeight, lineHeight)),
                               Qt::AlignCenter, selected ? QIcon::Selected : QIcon::Normal);

        const int left = bounds.left() + lineHeight + 8;
        const int width = qMax(0, bounds.right() - left);
        const QRect line(left, bounds.top(), width, lineHeight);
        const auto time = index.data(HistoryModel::Time).toString();
        const int timeWidth = row.fontMetrics.horizontalAdvance(time);
        const bool showTime = width >= timeWidth + 76;
        QFont titleFont = row.font;
        titleFont.setWeight(QFont::DemiBold);
        painter->setFont(titleFont);
        const auto title = QFontMetrics(titleFont).elidedText(index.data().toString(), Qt::ElideRight,
                                                            width - (showTime ? timeWidth + 10 : 0));
        painter->drawText(line, Qt::AlignLeft | Qt::AlignVCenter, title);

        painter->setFont(row.font);
        if (!selected)
            painter->setOpacity(0.78);
        if (showTime)
            painter->drawText(line, Qt::AlignRight | Qt::AlignVCenter, time);

        const auto subtitle = index.data(HistoryModel::Subtitle).toString();
        painter->drawText(line.translated(0, lineHeight + 2), Qt::AlignLeft | Qt::AlignVCenter,
                          row.fontMetrics.elidedText(subtitle, Qt::ElideRight, width));
        painter->restore();
    }

private:
    HistoryWidget::IconProvider _icon;
    mutable QHash<QString, QIcon> _icons;
};

} // namespace

HistoryWidget::HistoryWidget(HistoryModel& history, IconProvider icon, QWidget* parent) :
    QWidget(parent)
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    auto* toolbar = new QHBoxLayout();
    auto* search = new QLineEdit(this);
    search->setPlaceholderText(tr("Search history"));
    search->setClearButtonEnabled(true);
    search->setMinimumWidth(60);
    auto* pause = new QToolButton(this);
    pause->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* clear = new QToolButton(this);
    clear->setIcon(icon("trash"));
    clear->setToolTip(tr("Clear session history"));
    clear->setAccessibleName(clear->toolTip());
    toolbar->addWidget(search, 1);
    toolbar->addWidget(pause);
    toolbar->addWidget(clear);
    layout->addLayout(toolbar);

    auto* filter = new QSortFilterProxyModel(this);
    filter->setSourceModel(&history);
    filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
    filter->setFilterRole(HistoryModel::SearchText);
    filter->setAutoAcceptChildRows(true);

    auto* pages = new QStackedWidget(this);
    auto* tree = new QTreeView(pages);
    tree->setAccessibleName(tr("History"));
    tree->setHeaderHidden(true);
    tree->setIndentation(16);
    tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree->setItemDelegate(new EntryDelegate(icon, tree));
    tree->setModel(filter);
    tree->header()->setSectionResizeMode(QHeaderView::Stretch);
    auto* empty = new QLabel(pages);
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    pages->addWidget(tree);
    pages->addWidget(empty);
    layout->addWidget(pages, 1);

    auto* status = new QLabel(this);
    status->setToolTip(tr("Only the latest %1 entries are kept. History is cleared when you open or create a project.")
                           .arg(HistoryModel::maximumEntries));
    layout->addWidget(status);

    const auto refreshPause = [pause, icon](bool paused) {
        pause->setText(paused ? tr("Resume") : tr("Pause"));
        pause->setIcon(icon(paused ? "play" : "pause"));
        pause->setToolTip(paused ? tr("Resume recording") : tr("Pause recording, including when this panel is closed"));
    };
    const auto refresh = [=, &history] {
        const bool paused = history.isPaused();
        clear->setEnabled(history.rowCount() > 0);
        pages->setCurrentWidget(filter->rowCount() ? static_cast<QWidget*>(tree) : empty);
        if (!filter->rowCount()) {
            empty->setText(history.rowCount() ? tr("No matching activity") :
                           paused ? tr("Recording paused") : tr("Open a view, select data or change a setting to start."));
        }
        const auto count = search->text().isEmpty() ? QString::number(history.rowCount())
                                                    : tr("%1 of %2").arg(filter->rowCount()).arg(history.rowCount());
        status->setText(tr("%1  ·  %2").arg(paused ? tr("Paused") : tr("This session"), count));
    };

    connect(search, &QLineEdit::textChanged, this, [filter, refresh](const QString& text) {
        filter->setFilterFixedString(text.trimmed());
        refresh();
    });
    connect(pause, &QToolButton::clicked, this, [&history] { history.setPaused(!history.isPaused()); });
    connect(clear, &QToolButton::clicked, this, [this, &history] {
        if (QMessageBox::question(this, tr("Clear history"), tr("Remove all entries from this session?"),
                                  QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes)
            history.clearHistory();
    });
    connect(&history, &HistoryModel::pausedChanged, this, refreshPause);
    connect(&history, &HistoryModel::pausedChanged, this, refresh);
    connect(&history, &QAbstractItemModel::modelReset, this, refresh);
    connect(&history, &QAbstractItemModel::rowsRemoved, this, refresh);
    connect(&history, &QAbstractItemModel::rowsInserted, this, refresh);
    // Finishing a run can move the existing row into or out of a search.
    connect(filter, &QAbstractItemModel::rowsRemoved, this, refresh);
    connect(filter, &QAbstractItemModel::rowsInserted, this, refresh);

    // Stay on the latest entry unless the user has scrolled back to read earlier steps.
    connect(filter, &QAbstractItemModel::rowsInserted, tree, [tree] {
        const auto* bar = tree->verticalScrollBar();
        if (bar->value() == bar->maximum())
            tree->scrollToBottom();
    });
    refreshPause(history.isPaused());
    refresh();
    tree->scrollToBottom();
}

} // namespace history
