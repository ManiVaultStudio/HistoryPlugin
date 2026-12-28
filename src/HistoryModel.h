#pragma once

#include "ClusterSelection.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QMap>
#include <QSet>
#include <QStandardItemModel>
#include <QTimer>

namespace history {

// Roles of shared ManiVault controls, independent of the plugin hosting them.
enum class Setting { Parameter, Choice, Dataset, Zoom, Viewport, Tool };
enum class Activity { Views, Datasets, Selection, Navigation, Analysis, Other };
QString activityLabel(Activity activity);

struct Context {
    QString pluginId, name;
    bool isView = false;
    Activity activity = Activity::Other;
    NamedIds datasets;
    QString publicActionId;
};

struct Change {
    QString key, title, source, before, after;
    Setting setting;
    Context context;
    QString beforeId, afterId;
};

struct Selection {
    QString name, type;
    int count;
    std::optional<ClusterSelection> clusters;
};

struct Command {
    QString key, title, source;
    Context context;
};

// Value snapshots only. Closing a view, unlinking controls or renaming data
// must never change which filters match a past interaction.
struct Record {
    quint64 id = 0;
    QDateTime timestamp;
    Activity activity = Activity::Other;
    bool background = false;
    bool bookmarked = false;
    QString annotation;
    Interaction input;
    QString actionId;
    NamedIds plugins, views, datasets;
    QList<Change> changes;
    QMap<QString, Selection> selections;
    QList<Command> commands;

    void include(const Context& context);
};

class HistoryModel final : public QStandardItemModel
{
    Q_OBJECT

public:
    enum Role { Subtitle = Qt::UserRole + 1, Time, IconName, SearchText, Background, Entry, AnnotationRow, WrappedDetail };
    enum class Outcome { Finished, Aborted, Interrupted, Paused };
    static constexpr int maximumEntries = 5000;

    HistoryModel();
    bool isPaused() const { return _paused; }
    void setPaused(bool paused);
    void clearHistory();
    void toggleBookmark(const QModelIndex& index);
    void setAnnotation(const QModelIndex& index, const QString& text);
    bool hasBookmarks() const { return _bookmarkCount > 0; }
    int bookmarkCount() const { return _bookmarkCount; }
    bool hasAnnotations() const { return _annotationCount > 0; }
    void setActiveView(const QString& id, const QString& name);
    const QString& activeViewId() const { return _activeViewId; }
    const QString& activeViewName() const { return _activeViewName; }
    void nameView(const QString& id, const QString& name);
    void bindPicker(const QString& viewId, const QString& pickerId, const NamedIds& datasets);
    void forgetDrops(const QString& viewId);
    void forgetView(const QString& viewId);
    void forgetDataset(const QString& datasetId);
    void resetProject();
    void openView(const QString& pluginId, const QString& name);
    void addEvent(const QString& icon, const QString& title, const QString& subtitle,
                  const QStringList& details = {}, const Context& context = {});
    void addChange(const QString& key, const QString& title, const QString& source,
                   const QString& before, const QString& after, const Interaction& input = {},
                   const Context& context = {}, Setting setting = Setting::Parameter,
                   const QString& beforeId = {}, const QString& afterId = {});
    void addSelection(const QString& datasetId, const QString& name, const QString& type,
                      int count, const Interaction& input = {}, std::optional<ClusterSelection> clusters = {});
    void addCommand(const QString& key, const QString& title, const QString& source,
                    const Interaction& input, const Context& context = {});
    void flush();

    // Each run owns a stable row even if other actions arrive before it finishes.
    void beginRun(const QString& id, const QString& name, const QString& output,
                  const QStringList& details, bool alreadyRunning = false, const Context& context = {});
    void requestStop(const QString& id);
    void finishRun(const QString& id, Outcome outcome, const QString& output = {});
    bool hasRun(const QString& id) const { return _runs.contains(id); }

signals:
    void pausedChanged(bool paused);
    void activeViewChanged();

private:
    struct ViewData {
        QString name;
        QHash<QString, NamedIds> pickers, drops;
    };
    struct Pending {
        Interaction input;
        QString key;
        Context openedView;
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
    void associate(Record& record);
    QStandardItem* appendEntry(const QString& icon, const QString& title, const QString& subtitle,
                               const QStringList& details, Record record);
    void setEntry(QStandardItem* entry, const QString& icon, const QString& title,
                  const QString& subtitle, const QStringList& details);

    bool _paused = false;
    int _bookmarkCount = 0;
    int _annotationCount = 0;
    quint64 _nextId = 1;
    QString _activeViewId, _activeViewName;
    QHash<QString, ViewData> _viewData;
    QTimer _timer, _updateTimer;
    Pending _pending, _updates;
    QSet<QString> _nonEmptySelections;
    QHash<QString, Run> _runs;
};

} // namespace history

Q_DECLARE_METATYPE(history::Record)
