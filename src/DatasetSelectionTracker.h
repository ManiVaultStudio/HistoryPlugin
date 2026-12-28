#pragma once

#include "ClusterSelection.h"

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QTimer>

#include <functional>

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
    using ClusterReader = std::function<std::optional<ClusterSelection>()>;

    struct Match {
        Interaction input;
        std::optional<ClusterSelection> clusters;
    };

    template<typename Snapshot>
    void watch(const QList<QAbstractItemView*>& views, const Interaction& input, Snapshot snapshot,
               const ClusterReader& readClusters = {})
    {
        stopWatching();
        const auto before = snapshot();
        const auto sourceId = before.value(input.selectionDatasetId);
        if (!sourceId.isEmpty() && _expected.value(sourceId).input.selectionDatasetId != input.selectionDatasetId)
            return;
        const auto changed = [this, input, snapshot, before, sourceId, readClusters]
                             (const QItemSelection& selected, const QItemSelection& deselected) {
            if (selected.isEmpty() && deselected.isEmpty())
                return;
            const auto after = snapshot();
            const auto source = after.value(input.selectionDatasetId);
            if (source.isEmpty() || (!sourceId.isEmpty() && source != sourceId))
                return;

            // Read the dataset after the editor has applied its change. A sorted
            // or filtered widget's row numbers are not cluster indices.
            const Match match{input, readClusters ? readClusters() : std::nullopt};

            // A second edit can arrive before Core broadcasts the first.
            // Carry forward its linked selections, never unrelated pending work.
            for (auto it = after.cbegin(); it != after.cend(); ++it) {
                if (!before.contains(it.key()) || _expected.value(it.value()).input.selectionDatasetId == input.selectionDatasetId)
                    _expected.insert(it.value(), it.value() == source ? match : Match{input});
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
    Match matchFor(const QString& selectionId, const QString& datasetId, const ClusterReader& readClusters = {})
    {
        auto match = _expected.value(selectionId);
        if (match.input.sequence && _expiry.interval() != 0)
            _expiry.start(0);
        if (match.clusters) {
            const auto current = match.input.selectionDatasetId == datasetId && readClusters ? readClusters() : std::nullopt;
            if (!current)
                match.clusters.reset();
            else if (current->names.keys() != match.clusters->names.keys())
                // A different selection can have the same count. Never attach stale names.
                match.clusters->names.clear();
        }
        return match;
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
    QHash<QString, Match> _expected;
};

} // namespace history
