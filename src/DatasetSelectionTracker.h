#pragma once

#include "Interaction.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QTimer>

namespace history {

// A dataset editor also highlights rows when another view changes the selection.
// Only observe its selection model during the input that could have changed it.
class DatasetSelectionTracker final : public QObject
{
public:
    DatasetSelectionTracker()
    {
        _expiry.setSingleShot(true);
        connect(&_expiry, &QTimer::timeout, this, [this] { _expected.clear(); });
    }

    static QList<QAbstractItemView*> targets(QWidget* receiver, const QEvent* event, QWidget* editor)
    {
        switch (event->type()) {
            case QEvent::MouseButtonPress:
            case QEvent::MouseButtonDblClick:
            case QEvent::MouseButtonRelease:
                if (static_cast<const QMouseEvent*>(event)->button() != Qt::LeftButton)
                    return {};
                break;
            case QEvent::MouseMove:
                if (!static_cast<const QMouseEvent*>(event)->buttons().testFlag(Qt::LeftButton))
                    return {};
                break;
            case QEvent::KeyPress:
            case QEvent::KeyRelease:
                break;
            default:
                return {};
        }

        // Selection buttons (e.g. select all or clear) act on the list in
        // the same editor. Text fields, headers and scroll bars are excluded.
        if (qobject_cast<QAbstractButton*>(receiver))
            return editor->findChildren<QAbstractItemView*>();
        auto* view = qobject_cast<QAbstractItemView*>(receiver);
        if (!view) {
            view = qobject_cast<QAbstractItemView*>(receiver->parentWidget());
            if (!view || view->viewport() != receiver)
                return {};
        }
        if (qobject_cast<QHeaderView*>(view) || event->type() == QEvent::KeyRelease)
            return {};
        return { view };
    }

    // The keys are dataset IDs. The values identify the underlying selection,
    // which can be shared by derived datasets with different dataset IDs.
    using Pending = QHash<QString, QString>;

    template<typename Snapshot>
    void watch(const QList<QAbstractItemView*>& views, const Interaction& input, Snapshot snapshot)
    {
        stopWatching();
        const auto before = snapshot();
        const auto changed = [this, input, snapshot, before](const QItemSelection& selected, const QItemSelection& deselected) {
            if (selected.isEmpty() && deselected.isEmpty())
                return;
            const auto after = snapshot();
            const auto source = after.value(input.selectionDatasetId);
            if (source.isEmpty() || (before.contains(input.selectionDatasetId) &&
                                     _expected.value(source).selectionDatasetId != input.selectionDatasetId))
                return;

            // A second edit can arrive before Core broadcasts the first.
            // Carry forward its linked selections, never unrelated pending work.
            for (auto it = after.cbegin(); it != after.cend(); ++it) {
                if (!before.contains(it.key()) || _expected.value(it.value()).selectionDatasetId == input.selectionDatasetId)
                    _expected.insert(it.value(), input);
            }
            _expiry.start(Interaction::settleMs);
        };
        for (auto* view : views) {
            if (qobject_cast<QHeaderView*>(view) || view->selectionMode() == QAbstractItemView::NoSelection || !view->selectionModel())
                continue;
            _connections << connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, this, changed);
        }
        QTimer::singleShot(0, this, [this, generation = _generation] {
            if (generation == _generation)
                stopWatching();
        });
    }

    void stopWatching()
    {
        ++_generation;
        for (const auto& connection : _connections)
            disconnect(connection);
        _connections.clear();
    }

    bool pending() const { return !_expected.isEmpty(); }

    // Keep the match until the end of the current Core polling pass, so a
    // notification for a derived dataset can arrive before or after its source.
    Interaction inputFor(const QString& selectionId)
    {
        const auto input = _expected.value(selectionId);
        if (input.sequence && _expiry.interval() != 0)
            _expiry.start(0);
        return input;
    }

    void reset()
    {
        stopWatching();
        _expiry.stop();
        _expected.clear();
    }

private:
    QList<QMetaObject::Connection> _connections;
    quint64 _generation = 0;
    QTimer _expiry;
    QHash<QString, Interaction> _expected;
};

} // namespace history
