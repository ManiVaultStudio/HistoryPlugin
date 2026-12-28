#include "HistoryWidget.h"
#include "HistoryExport.h"
#include "HistoryModel.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFrame>
#include <QGridLayout>
#include <QHeaderView>
#include <QHelpEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTextLayout>
#include <QToolButton>
#include <QToolTip>
#include <QTreeView>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QWidgetAction>

#include <algorithm>
#include <functional>

namespace history {
namespace {

struct Criteria {
    QString view, dataset;
    QSet<Activity> excluded;
    bool bookmarksOnly = false;
    bool background = false;
    bool follow = false;

    bool restricted() const
    {
        return follow || !view.isEmpty() || !dataset.isEmpty() || bookmarksOnly || !excluded.isEmpty();
    }
    bool active() const { return restricted() || background; }
};

class HistoryFilter final : public QSortFilterProxyModel
{
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

    bool active() const { return _criteria.active(); }
    bool canJump() const { return _criteria.restricted() || !filterRegularExpression().pattern().isEmpty(); }

    void apply(const Criteria& criteria)
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
#endif
        _criteria = criteria;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        endFilterChange(Direction::Rows);
#else
        invalidateRowsFilter();
#endif
    }

protected:
    bool filterAcceptsRow(int row, const QModelIndex& parent) const override
    {
        if (!parent.isValid()) {
            const auto entry = sourceModel()->index(row, 0).data(HistoryModel::Entry).value<Record>();
            if ((_criteria.bookmarksOnly && !entry.bookmarked) ||
                (!_criteria.background && entry.background) || _criteria.excluded.contains(entry.activity) ||
                (!_criteria.view.isEmpty() && !entry.views.contains(_criteria.view)) ||
                (!_criteria.dataset.isEmpty() && !entry.datasets.contains(_criteria.dataset)))
                return false;
        }
        return QSortFilterProxyModel::filterAcceptsRow(row, parent);
    }

private:
    Criteria _criteria;
};

// Build choices from retained entries, including closed views and removed
// datasets. Resolve names only for display. Selection always uses the ID.
void fillChoices(QComboBox* box, const NamedIds& names, int fixedRows)
{
    const QSignalBlocker blocker(box);
    const auto oldId = box->currentData().toString();
    const auto oldText = box->currentText();
    const int oldIndex = box->currentIndex();
    while (box->count() > fixedRows)
        box->removeItem(box->count() - 1);
    auto ids = names.keys();
    std::sort(ids.begin(), ids.end(), [&](const QString& a, const QString& b) {
        const auto order = QString::localeAwareCompare(names.value(a), names.value(b));
        return order == 0 ? a < b : order < 0;
    });
    QHash<QString, int> counts, prefixes;
    for (const auto& id : ids) {
        ++counts[names.value(id)];
        ++prefixes[id.left(8)];
    }
    for (const auto& id : ids) {
        const auto name = names.value(id);
        const auto suffix = prefixes.value(id.left(8)) > 1 ? id : id.left(8);
        const auto label = counts.value(name) > 1 ? QString("%1 · %2").arg(name, suffix) : name;
        box->addItem(label, id);
        box->setItemData(box->count() - 1, name + "\n" + id, Qt::ToolTipRole);
    }
    if (oldIndex < fixedRows)
        box->setCurrentIndex(qMax(0, oldIndex));
    else {
        // A selected entry may just have aged out of the history.
        if (!names.contains(oldId))
            box->addItem(oldText, oldId);
        box->setCurrentIndex(box->findData(oldId));
    }
}

// Return the same reset operation for Jump, preserving background visibility.
std::function<void()> installFilters(QToolButton* button, HistoryModel& history, HistoryFilter* filter,
                                     const std::function<void()>& refresh)
{
    auto* menu = new QMenu(button);
    auto* content = new QWidget(menu);
    auto* action = new QWidgetAction(menu);
    action->setDefaultWidget(content);
    menu->addAction(action);
    auto* grid = new QGridLayout(content);
    grid->setContentsMargins(12, 10, 12, 10);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(7);
    auto* views = new QComboBox(content);
    auto* datasets = new QComboBox(content);
    views->setAccessibleName(QObject::tr("View"));
    datasets->setAccessibleName(QObject::tr("Dataset"));
    views->addItem(QObject::tr("All views"));
    views->addItem(QObject::tr("Follow active view"));
    views->setToolTip(QObject::tr("Filter by view, including shared selections and linked changes."));
    views->setItemData(0, QObject::tr("Remove the view filter."), Qt::ToolTipRole);
    views->setItemData(1, QObject::tr("Switch the filter as you switch views."), Qt::ToolTipRole);
    datasets->addItem(QObject::tr("All datasets"));
    datasets->setToolTip(QObject::tr("Show activity associated with a dataset."));
    datasets->setItemData(0, QObject::tr("Remove the dataset filter."), Qt::ToolTipRole);
    for (auto* box : { views, datasets }) {
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(16);
    }
    auto* viewLabel = new QLabel(views->accessibleName(), content);
    auto* datasetLabel = new QLabel(datasets->accessibleName(), content);
    viewLabel->setToolTip(views->toolTip());
    datasetLabel->setToolTip(datasets->toolTip());
    grid->addWidget(viewLabel, 0, 0);
    grid->addWidget(views, 0, 1, 1, 2);
    grid->addWidget(datasetLabel, 1, 0);
    grid->addWidget(datasets, 1, 1, 1, 2);

    auto* bookmarksOnly = new QCheckBox(QObject::tr("Bookmarks only"), content);
    bookmarksOnly->setToolTip(QObject::tr("Show only bookmarked entries."));
    grid->addWidget(bookmarksOnly, 2, 0, 1, 3);
    auto* separator = new QFrame(content);
    separator->setFrameShape(QFrame::HLine);
    separator->setFrameShadow(QFrame::Sunken);
    grid->addWidget(separator, 3, 0, 1, 3);

    auto* all = new QCheckBox(QObject::tr("All activities"), content);
    all->setToolTip(QObject::tr("Select or clear all activity categories."));
    all->setChecked(true);
    grid->addWidget(all, 4, 0, 1, 3);
    struct ActivityOption {
        Activity category;
        QString toolTip;
    };
    const ActivityOption options[] = {
        {Activity::Views, QObject::tr("Opening and closing views.")},
        {Activity::Datasets, QObject::tr("Creating, importing, assigning and removing datasets.")},
        {Activity::Selection, QObject::tr("Changing selections and adjusting selection tools.")},
        {Activity::Navigation, QObject::tr("Zooming, panning and resetting the view.")},
        {Activity::Analysis, QObject::tr("Settings and runs of analysis plugins.")},
        {Activity::Other, QObject::tr("Dimension changes, visual settings and other commands.")}
    };
    QMap<Activity, QCheckBox*> activities;
    const int firstActivityRow = grid->rowCount();
    int i = 0;
    for (const auto& [category, toolTip] : options) {
        auto* box = new QCheckBox(activityLabel(category), content);
        box->setToolTip(toolTip);
        box->setChecked(true);
        grid->addWidget(box, firstActivityRow + i / 2, i % 2 ? 2 : 0, 1, i % 2 ? 1 : 2);
        activities.insert(category, box);
        ++i;
    }
    auto* background = new QCheckBox(QObject::tr("Show background updates"), content);
    background->setToolTip(QObject::tr("Include updates with no clear user action."));
    const int backgroundRow = grid->rowCount();
    grid->addWidget(background, backgroundRow, 0, 1, 3);
    auto* reset = new QPushButton(QObject::tr("Reset filters"), content);
    reset->setToolTip(QObject::tr("Restore default filters and keep the search text."));
    auto* done = new QPushButton(QObject::tr("Done"), content);
    done->setToolTip(QObject::tr("Close the panel. Filters apply immediately."));
    grid->addWidget(reset, backgroundRow + 1, 0, 1, 2);
    grid->addWidget(done, backgroundRow + 1, 2);

    const auto apply = [=, &history] {
        Criteria criteria;
        criteria.follow = views->currentIndex() == 1;
        criteria.view = criteria.follow ? history.activeViewId() : views->currentData().toString();
        criteria.dataset = datasets->currentData().toString();
        criteria.bookmarksOnly = bookmarksOnly->isChecked();
        criteria.background = background->isChecked();
        for (auto it = activities.cbegin(); it != activities.cend(); ++it)
            if (!it.value()->isChecked())
                criteria.excluded.insert(it.key());
        all->setCheckState(criteria.excluded.isEmpty() ? Qt::Checked :
                           criteria.excluded.size() == activities.size() ? Qt::Unchecked : Qt::PartiallyChecked);
        reset->setEnabled(criteria.active());
        button->setChecked(criteria.active());
        QStringList summary{ QObject::tr("Filter by view, dataset, bookmarks or activity.") };
        if (views->currentIndex() > 0)
            summary << views->currentText();
        if (datasets->currentIndex() > 0)
            summary << datasets->currentText();
        if (criteria.bookmarksOnly)
            summary << bookmarksOnly->text();
        if (!criteria.excluded.isEmpty())
            summary << QObject::tr("Hidden categories · %1").arg(criteria.excluded.size());
        if (criteria.background)
            summary << background->text();
        button->setToolTip(summary.join('\n'));
        filter->apply(criteria);
        refresh();
    };
    const auto follow = [=, &history] {
        views->setItemText(1, history.activeViewId().isEmpty() ? QObject::tr("Follow active view") :
                           QObject::tr("Follow · %1").arg(history.activeViewName()));
        if (views->currentIndex() == 1)
            apply();
    };
    const auto clearRestrictions = [=] {
        views->setCurrentIndex(0);
        datasets->setCurrentIndex(0);
        bookmarksOnly->setChecked(false);
        for (auto* box : activities)
            box->setChecked(true);
        apply();
    };
    const auto clear = [=] {
        background->setChecked(false);
        clearRestrictions();
    };
    QObject::connect(&history, &HistoryModel::activeViewChanged, menu, follow);
    QObject::connect(&history, &HistoryModel::modelReset, menu, clear);
    QObject::connect(views, &QComboBox::activated, menu, apply);
    QObject::connect(datasets, &QComboBox::activated, menu, apply);
    QObject::connect(bookmarksOnly, &QCheckBox::clicked, menu, apply);
    QObject::connect(background, &QCheckBox::clicked, menu, apply);
    for (auto* box : activities)
        QObject::connect(box, &QCheckBox::clicked, menu, apply);
    QObject::connect(all, &QCheckBox::clicked, menu, [=](bool enabled) {
        for (auto* box : activities)
            box->setChecked(enabled);
        apply();
    });
    QObject::connect(reset, &QPushButton::clicked, menu, clear);
    QObject::connect(done, &QPushButton::clicked, menu, &QMenu::close);
    QObject::connect(menu, &QMenu::aboutToShow, menu, [=, &history] {
        NamedIds viewNames, datasetNames;
        for (int row = 0; row < history.rowCount(); ++row) {
            const auto entry = history.index(row, 0).data(HistoryModel::Entry).value<Record>();
            viewNames.insert(entry.views);
            datasetNames.insert(entry.datasets);
        }
        fillChoices(views, viewNames, 2);
        fillChoices(datasets, datasetNames, 1);
    });
    button->setCheckable(true);
    QObject::connect(button, &QToolButton::clicked, menu, [=] {
        button->setChecked(filter->active());
        menu->popup(button->mapToGlobal(QPoint(0, button->height())));
    });
    follow();
    apply();
    return clearRestrictions;
}

// Align the star with the title and the activity icon with the subtitle.
QRect bookmarkRect(const QRect& row, int lineHeight)
{
    return QRect(row.left() + 4, row.top() + 5, lineHeight, lineHeight).adjusted(-2, -2, 2, 2);
}

bool bookmarked(const QModelIndex& index)
{
    return index.data(HistoryModel::Entry).value<Record>().bookmarked;
}

QString bookmarkAction(const QModelIndex& index)
{
    return bookmarked(index) ? QObject::tr("Remove bookmark") : QObject::tr("Add bookmark");
}

QString annotationAction(const Record& record)
{
    return record.annotation.isEmpty() ? QObject::tr("Add annotation") : QObject::tr("Edit annotation");
}

class HistoryTree final : public QTreeView
{
public:
    HistoryTree(HistoryModel& history, HistoryFilter* filter, QWidget* parent) :
        QTreeView(parent), _history(history), _filter(filter)
    {
        setModel(filter);
        setMouseTracking(true);
        viewport()->setAttribute(Qt::WA_Hover);
        const auto updatePreview = [this](const QModelIndex& index) {
            if (!index.data(HistoryModel::Entry).value<Record>().annotation.isEmpty())
                scheduleDelayedItemsLayout();
        };
        connect(this, &QTreeView::expanded, this, updatePreview);
        connect(this, &QTreeView::collapsed, this, updatePreview);
        connect(header(), &QHeaderView::sectionResized, this, [this] {
            scheduleDelayedItemsLayout();
        });

        _highlight.setDuration(1800);
        _highlight.setStartValue(1.0);
        _highlight.setKeyValueAt(0.65, 1.0);
        _highlight.setEndValue(0.0);
        connect(&_highlight, &QVariantAnimation::valueChanged, this, [this] {
            if (_destination.isValid())
                update(_destination);
        });

        // A jump near the end may leave the scrollbar at its maximum.
        // Resume following the bottom once the user navigates again.
        const auto leaveDestination = [this] {
            if (_destination.isValid()) {
                update(_destination);
                _destination = QModelIndex{};
            }
        };
        connect(verticalScrollBar(), &QScrollBar::actionTriggered, this, leaveDestination);
        connect(selectionModel(), &QItemSelectionModel::currentChanged, this, leaveDestination);
        connect(filter, &QAbstractItemModel::rowsInserted, this, [this] {
            const auto* bar = verticalScrollBar();
            if (!_destination.isValid() && _highlight.state() != QAbstractAnimation::Running && bar->value() == bar->maximum())
                scrollToBottom();
        });
    }

    void setupFilters(QToolButton* button, QLineEdit* search, const std::function<void()>& refresh)
    {
        const auto clearRestrictions = installFilters(button, _history, _filter, refresh);
        _showTimeline = [search, clearRestrictions] {
            search->clear();
            clearRestrictions();
        };
    }

    qreal highlight(const QModelIndex& index) const
    {
        return index == _destination ? _highlight.currentValue().toReal() : 0.0;
    }

protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        const auto index = starAt(event->position().toPoint());
        if (event->button() == Qt::LeftButton && index.isValid()) {
            setCurrentIndex(index);
            _pressed = index;
            event->accept();
            return;
        }
        QTreeView::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton && _pressed.isValid()) {
            const auto index = starAt(event->position().toPoint());
            const bool clicked = index == _pressed;
            _pressed = QModelIndex{};
            event->accept();
            if (clicked)
                toggleBookmark(_filter->mapToSource(index));
            return;
        }
        QTreeView::mouseReleaseEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (starAt(event->position().toPoint()).isValid()) {
            event->accept();
            return;
        }
        QTreeView::mouseDoubleClickEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        const bool keyboard = event->reason() == QContextMenuEvent::Keyboard;
        auto index = keyboard ? currentIndex() : indexAt(event->pos());
        if (index.data(HistoryModel::AnnotationRow).toBool())
            index = index.parent();
        if (!index.isValid() || index.parent().isValid())
            return;

        const QPersistentModelIndex source = _filter->mapToSource(index);
        auto* menu = new QMenu(this);
        menu->setAttribute(Qt::WA_DeleteOnClose);
        if (_filter->canJump()) {
            menu->addAction(tr("Jump to entry"), this, [this, source] { jumpToEntry(source); });
            menu->addSeparator();
        }
        menu->addAction(bookmarkAction(index), this, [this, source] { toggleBookmark(source); });
        const auto record = source.data(HistoryModel::Entry).value<Record>();
        if (record.bookmarked) {
            menu->addSeparator();
            menu->addAction(annotationAction(record) + QStringLiteral("…"), this, [this, source] { editAnnotation(source); });
            if (!record.annotation.isEmpty())
                menu->addAction(tr("Remove annotation"), this, [this, source] { removeAnnotation(source, false); });
        }
        menu->popup(keyboard ? viewport()->mapToGlobal(visualRect(index).center()) : event->globalPos());
    }

    bool viewportEvent(QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip) {
            auto* help = static_cast<QHelpEvent*>(event);
            const auto index = starAt(help->pos());
            if (index.isValid()) {
                QToolTip::showText(help->globalPos(), bookmarkAction(index), viewport(),
                                   bookmarkRect(visualRect(index), fontMetrics().height()));
                return true;
            }
        }
        return QTreeView::viewportEvent(event);
    }

private:
    void jumpToEntry(const QPersistentModelIndex& source)
    {
        if (!source.isValid())
            return;

        _highlight.stop();
        _highlight.start();
        _showTimeline();
        const auto index = _filter->mapFromSource(source);
        if (!index.isValid())
            return;

        setFocus(Qt::OtherFocusReason);
        selectionModel()->setCurrentIndex(index, QItemSelectionModel::Clear);
        scrollTo(index, QAbstractItemView::PositionAtCenter);
        _destination = index;
        update(_destination);
    }

    void toggleBookmark(const QPersistentModelIndex& source)
    {
        if (!source.data(HistoryModel::Entry).value<Record>().annotation.isEmpty())
            removeAnnotation(source, true);
        else
            _history.toggleBookmark(source);
    }

    void removeAnnotation(const QPersistentModelIndex& source, bool removeBookmark)
    {
        const auto title = removeBookmark ? tr("Remove bookmark") : tr("Remove annotation");
        const auto message = removeBookmark ? tr("Remove this bookmark and its annotation?")
                                            : tr("Remove this annotation and keep the bookmark?");
        if (QMessageBox::question(this, title, message, QMessageBox::Yes | QMessageBox::Cancel,
                                  QMessageBox::Cancel) != QMessageBox::Yes)
            return;

        _history.setAnnotation(source, {});
        if (removeBookmark)
            _history.toggleBookmark(source);
    }

    void editAnnotation(const QPersistentModelIndex& source)
    {
        const auto record = source.data(HistoryModel::Entry).value<Record>();
        if (!record.bookmarked)
            return;

        auto* dialog = new QDialog(this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(annotationAction(record));
        auto* layout = new QVBoxLayout(dialog);
        auto* label = new QLabel(dialog);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        label->setText(QStringList{ source.data().toString(), source.data(HistoryModel::Subtitle).toString() }
                           .join('\n').trimmed());
        layout->addWidget(label);
        auto* editor = new QPlainTextEdit(dialog);
        editor->setAccessibleName(tr("Annotation"));
        editor->setPlainText(record.annotation);
        layout->addWidget(editor);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, dialog);
        layout->addWidget(buttons);

        auto* save = buttons->button(QDialogButtonBox::Save);
        const auto updateSave = [editor, save] { save->setEnabled(!editor->toPlainText().trimmed().isEmpty()); };
        connect(editor, &QPlainTextEdit::textChanged, dialog, updateSave);
        updateSave();
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(&_history, &HistoryModel::modelReset, dialog, &QDialog::reject);
        connect(dialog, &QDialog::accepted, this, [this, source, editor] {
            _history.setAnnotation(source, editor->toPlainText());
        });
        dialog->resize(380, 210);
        editor->setFocus();
        dialog->open();
    }

    QModelIndex starAt(const QPoint& pos) const
    {
        const auto index = indexAt(pos);
        if (index.isValid() && !index.parent().isValid() && bookmarkRect(visualRect(index), fontMetrics().height()).contains(pos))
            return index;
        return {};
    }

    HistoryModel& _history;
    HistoryFilter* _filter;
    std::function<void()> _showTimeline;
    QVariantAnimation _highlight;
    QPersistentModelIndex _destination;
    QPersistentModelIndex _pressed;
};

// Only annotated entries need a third line. Expanding one replaces that
// preview with the complete note above the ordinary activity details.
class EntryDelegate final : public QStyledItemDelegate
{
public:
    EntryDelegate(HistoryWidget::IconProvider icon, HistoryTree* tree) :
        QStyledItemDelegate(tree), _tree(tree), _icon(icon) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const bool note = index.data(HistoryModel::AnnotationRow).toBool();
        if (note || index.data(HistoryModel::WrappedDetail).toBool()) {
            const auto margins = note ? noteMargins : detailMargins;
            const int width = _tree->columnWidth(0) - 2 * _tree->indentation() - margins.left() - margins.right();
            return { 160, layoutText(index, option.font, width) + margins.top() + margins.bottom() };
        }
        if (index.parent().isValid())
            return QStyledItemDelegate::sizeHint(option, index) + QSize(0, 4);
        const int lineHeight = option.fontMetrics.height();
        const bool preview = !index.data(HistoryModel::Entry).value<Record>().annotation.isEmpty() && !_tree->isExpanded(index);
        return { 160, 2 * lineHeight + 12 + (preview ? lineHeight + 3 : 0) };
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const bool note = index.data(HistoryModel::AnnotationRow).toBool();
        const bool wrapped = index.data(HistoryModel::WrappedDetail).toBool();
        if (index.parent().isValid() && !note && !wrapped) {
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
        if (const auto opacity = _tree->highlight(index); opacity > 0) {
            painter->setOpacity(0.24 * opacity);
            painter->fillRect(row.rect, row.palette.highlight());
            painter->setOpacity(opacity);
            painter->fillRect(row.rect.left(), row.rect.top(), 3, row.rect.height(), row.palette.highlight());
            painter->setOpacity(1);
        }
        const auto selected = row.state.testFlag(QStyle::State_Selected);
        const auto foreground = row.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
        const auto color = row.palette.base().color().lightness() < 128 ? QColor("#ffca55") : QColor("#ad6700");
        painter->setPen(foreground);
        painter->setFont(row.font);
        const auto drawMarker = [&](const QRect& rect) {
            painter->fillRect(rect.left() - 8, rect.top() + 1, 2, rect.height() - 2, selected ? foreground : color);
        };
        if (note || wrapped) {
            const auto rect = row.rect.marginsRemoved(note ? noteMargins : detailMargins);
            if (note)
                drawMarker(rect);
            layoutText(index, row.font, rect.width(), painter, rect.topLeft());
            painter->restore();
            return;
        }

        const int lineHeight = row.fontMetrics.height();
        const auto bounds = row.rect.adjusted(4, 5, -8, -5);
        const auto iconName = index.data(HistoryModel::IconName).toString();
        if (!_icons.contains(iconName))
            _icons.insert(iconName, _icon(iconName));
        const QRect iconRect(bounds.left(), bounds.top() + lineHeight + 2, lineHeight, lineHeight);
        _icons[iconName].paint(painter, iconRect,
                               Qt::AlignCenter, selected ? QIcon::Selected : QIcon::Normal);

        const auto record = index.data(HistoryModel::Entry).value<Record>();
        const bool marked = record.bookmarked;
        if (marked || selected || row.state.testFlag(QStyle::State_MouseOver)) {
            const auto center = QRectF(bookmarkRect(row.rect, lineHeight)).center();
            QPolygonF star;
            for (int i = 0; i < 10; ++i) {
                const auto radius = lineHeight * (i % 2 ? 0.21 : 0.46);
                star << center + QLineF::fromPolar(radius, 90 - i * 36).p2();
            }
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(QPen(selected || !marked ? foreground : color, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter->setBrush(marked ? QBrush(color) : Qt::NoBrush);
            painter->drawPolygon(star);
            painter->restore();
        }

        const int left = bounds.left() + lineHeight + 8;
        const int width = qMax(0, bounds.right() - left);
        const QRect line(left, bounds.top(), width, lineHeight);
        const auto time = index.data(HistoryModel::Time).toString();
        const int timeWidth = row.fontMetrics.horizontalAdvance(time);
        QFont titleFont = row.font;
        titleFont.setWeight(QFont::DemiBold);
        painter->setFont(titleFont);
        const QFontMetrics metrics(titleFont);
        const bool showTime = width >= timeWidth + 10 + metrics.horizontalAdvance(index.data().toString());
        const auto title = metrics.elidedText(index.data().toString(), Qt::ElideRight,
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
        if (!record.annotation.isEmpty() && !_tree->isExpanded(index)) {
            painter->setOpacity(1);
            const auto preview = line.translated(0, 2 * lineHeight + 5);
            drawMarker(preview);
            painter->drawText(preview, Qt::AlignLeft | Qt::AlignVCenter,
                              row.fontMetrics.elidedText(record.annotation.simplified(), Qt::ElideRight, width));
        }
        painter->restore();
    }

private:
    // Measure and paint with the same wrapping, including explicit line
    // breaks and long identifiers that cannot fit on a single line.
    static int layoutText(const QModelIndex& index, const QFont& font, int width,
                          QPainter* painter = nullptr, const QPoint& origin = {})
    {
        QTextLayout layout(index.data().toString().replace('\n', QChar::LineSeparator), font);
        QTextOption options;
        options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        layout.setTextOption(options);
        qreal height = 0;
        layout.beginLayout();
        for (auto line = layout.createLine(); line.isValid(); line = layout.createLine()) {
            line.setLineWidth(qMax(1, width));
            line.setPosition(QPointF(0, height));
            height += line.height();
        }
        layout.endLayout();
        if (painter)
            layout.draw(painter, origin);
        return qCeil(height);
    }

    static constexpr QMargins noteMargins{ 12, 4, 8, 4 };
    static constexpr QMargins detailMargins{ 4, 2, 4, 2 };
    HistoryTree* _tree;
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
    auto* filters = new QToolButton(this);
    filters->setIcon(icon("filter"));
    filters->setAccessibleName(tr("Filter history"));
    auto* pause = new QToolButton(this);
    pause->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    auto* clear = new QToolButton(this);
    clear->setIcon(icon("trash"));
    clear->setToolTip(tr("Clear session history"));
    clear->setAccessibleName(clear->toolTip());
    toolbar->addWidget(search, 1);
    toolbar->addWidget(filters);
    toolbar->addWidget(pause);
    toolbar->addWidget(clear);
    layout->addLayout(toolbar);

    auto* filter = new HistoryFilter(this);
    filter->setSourceModel(&history);
    filter->setFilterCaseSensitivity(Qt::CaseInsensitive);
    filter->setFilterRole(HistoryModel::SearchText);
    filter->setAutoAcceptChildRows(true);

    auto* pages = new QStackedWidget(this);
    auto* tree = new HistoryTree(history, filter, pages);
    tree->setAccessibleName(tr("History"));
    tree->setHeaderHidden(true);
    tree->setIndentation(16);
    tree->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    tree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    tree->setItemDelegate(new EntryDelegate(icon, tree));
    tree->header()->setSectionResizeMode(QHeaderView::Stretch);
    auto* empty = new QLabel(pages);
    empty->setAlignment(Qt::AlignCenter);
    empty->setWordWrap(true);
    pages->addWidget(tree);
    pages->addWidget(empty);
    layout->addWidget(pages, 1);

    auto* status = new QLabel(this);
    status->setWordWrap(true);
    status->setToolTip(tr("This session keeps all bookmarks, their annotations and the latest %1 other entries. Opening or creating a project clears them.")
                           .arg(HistoryModel::maximumEntries));
    auto* exportButton = new QToolButton(this);
    exportButton->setText(tr("Export"));
    exportButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    exportButton->setToolTip(tr("Export history as Markdown."));
    installMarkdownExport(exportButton, history, *filter);
    auto* footer = new QHBoxLayout();
    footer->addWidget(status, 1);
    footer->addWidget(exportButton);
    layout->addLayout(footer);

    const auto refreshPause = [pause, icon](bool paused) {
        pause->setText(paused ? tr("Resume") : tr("Pause"));
        pause->setIcon(icon(paused ? "play" : "pause"));
        pause->setToolTip(paused ? tr("Resume recording") : tr("Pause recording, including when this panel is closed"));
    };
    const auto refresh = [=, &history] {
        const bool paused = history.isPaused();
        clear->setEnabled(history.rowCount() > 0);
        exportButton->setEnabled(history.rowCount() > 0);
        pages->setCurrentWidget(filter->rowCount() ? static_cast<QWidget*>(tree) : empty);
        if (!filter->rowCount()) {
            empty->setText(history.rowCount() && search->text().isEmpty() && !filter->active()
                           ? tr("Only background updates recorded. Use the filter button to show them.") :
                           history.rowCount() ? tr("No matching activity") :
                           paused ? tr("Recording paused") : tr("Open a view, select data or change a setting to start."));
        }
        const auto count = filter->rowCount() == history.rowCount() ? QString::number(history.rowCount())
                                                    : tr("%1/%2").arg(filter->rowCount()).arg(history.rowCount());
        status->setText(tr("%1 · %2").arg(paused ? tr("Paused") : tr("This session"), count));
    };

    tree->setupFilters(filters, search, refresh);
    connect(search, &QLineEdit::textChanged, this, [filter, refresh](const QString& text) {
        filter->setFilterFixedString(text.trimmed());
        refresh();
    });
    connect(pause, &QToolButton::clicked, this, [&history] { history.setPaused(!history.isPaused()); });
    connect(clear, &QToolButton::clicked, this, [this, &history] {
        const auto message = history.hasAnnotations() ? tr("Remove all entries, bookmarks and annotations from this session?") :
                             history.hasBookmarks() ? tr("Remove all entries and bookmarks from this session?") :
                                                      tr("Remove all entries from this session?");
        if (QMessageBox::question(this, tr("Clear history"), message,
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

    refreshPause(history.isPaused());
    refresh();
    tree->scrollToBottom();
}

} // namespace history
