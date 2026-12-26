#pragma once

#include "Interaction.h"

#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QStandardItemModel>
#include <QTimer>

namespace history {

// Roles of shared ManiVault controls, independent of the plugin hosting them.
enum class Setting { Parameter, Choice, Dataset, Zoom, Viewport, Tool };

class HistoryModel final : public QStandardItemModel
{
    Q_OBJECT

public:
    enum Role { Subtitle = Qt::UserRole + 1, Time, IconName, SearchText, Background };
    enum class Outcome { Finished, Aborted, Interrupted, Paused };
    static constexpr int maximumEntries = 5000;

    HistoryModel();
    bool isPaused() const { return _paused; }
    void setPaused(bool paused);
    void clearHistory();
    void openView(const QString& pluginId, const QString& name);
    void addEvent(const QString& icon, const QString& title, const QString& subtitle,
                  const QStringList& details = {});
    void addChange(const QString& key, const QString& title, const QString& source,
                   const QString& before, const QString& after, const Interaction& input = {},
                   const QString& pluginId = {}, Setting setting = Setting::Parameter);
    void addSelection(const QString& datasetId, const QString& name, const QString& type,
                      int count, const Interaction& input = {});
    void forgetSelection(const QString& datasetId) { _nonEmptySelections.remove(datasetId); }
    void addCommand(const QString& key, const QString& title, const QString& source,
                    const Interaction& input);
    void flush();

    // Each run owns a stable row even if other actions arrive before it finishes.
    void beginRun(const QString& id, const QString& name, const QString& output,
                  const QStringList& details, bool alreadyRunning = false);
    void requestStop(const QString& id);
    void finishRun(const QString& id, Outcome outcome, const QString& output = {});
    bool hasRun(const QString& id) const { return _runs.contains(id); }

signals:
    void pausedChanged(bool paused);

private:
    struct Change {
        QString key, title, source, before, after;
        Setting setting;
    };
    struct Selection {
        QString name, type;
        int count;
    };
    struct Command {
        QString key, title, source;
    };
    struct Pending {
        Interaction input;
        QString key, openedView;
        QList<Change> changes;
        QMap<QString, Selection> selections;
        QList<Command> commands;
    };
    struct Run {
        QPersistentModelIndex index;
        QElapsedTimer elapsed;
        QString name, output;
        QStringList details;
        bool stopRequested = false;
    };

    Pending& prepare(const QString& key, const Interaction& input);
    void commit(Pending batch);
    QStandardItem* appendEntry(const QString& icon, const QString& title, const QString& subtitle,
                               const QStringList& details, bool background = false);
    void setEntry(QStandardItem* entry, const QString& icon, const QString& title,
                  const QString& subtitle, const QStringList& details);

    bool _paused = false;
    QTimer _timer, _updateTimer;
    Pending _pending, _updates;
    QSet<QString> _nonEmptySelections;
    QHash<QString, Run> _runs;
};

} // namespace history
