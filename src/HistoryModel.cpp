#include "HistoryModel.h"

#include <QLocale>
#include <QTime>

#include <algorithm>
#include <utility>

namespace history {
namespace {

QString elapsedText(qint64 milliseconds)
{
    if (milliseconds < 1000)
        return QObject::tr("%1 ms").arg(milliseconds);
    if (milliseconds < 60000)
        return QObject::tr("%1 s").arg(QLocale().toString(milliseconds / 1000.0, 'f', 1));
    return QObject::tr("%1 min %2 s").arg(milliseconds / 60000).arg(milliseconds / 1000 % 60);
}

// Each entry describes the resulting selection, even when earlier entries
// are hidden by a filter or omitted from a bookmark export.
QString clusterTitle(const Selection& selection, QStringList& details)
{
    if (selection.count == 0)
        return QObject::tr("Selection cleared");

    const auto& names = selection.clusters->names;
    if (selection.count == 1)
        return names.isEmpty() ? QObject::tr("Selected 1 cluster") : QObject::tr("Selected %1").arg(names.first());

    if (std::cmp_greater(selection.count, ClusterSelection::maximumNamedClusters)) {
        details << QObject::tr("Names hidden above %1").arg(ClusterSelection::maximumNamedClusters);
    } else if (!names.isEmpty()) {
        auto labels = names.values();
        labels.sort(Qt::CaseInsensitive);
        details << QObject::tr("Selected · %1").arg(labels.join(", "));
    }
    return QObject::tr("Selected %1 clusters").arg(QLocale().toString(selection.count));
}

} // namespace

QString activityLabel(Activity activity)
{
    switch (activity) {
        case Activity::Views:      return QObject::tr("Views");
        case Activity::Datasets:   return QObject::tr("Datasets");
        case Activity::Selection:  return QObject::tr("Selection");
        case Activity::Navigation: return QObject::tr("Navigation");
        case Activity::Analysis:   return QObject::tr("Analysis");
        case Activity::Other:      return QObject::tr("Other");
    }
    return {};
}

void Record::include(const Context& context)
{
    if (!context.pluginId.isEmpty()) {
        plugins.insert(context.pluginId, context.name);
        if (context.isView)
            views.insert(context.pluginId, context.name);
    }
    datasets.insert(context.datasets);
}

HistoryModel::HistoryModel()
{
    _timer.setSingleShot(true);
    _timer.setTimerType(Qt::PreciseTimer);
    _updateTimer.setSingleShot(true);
    connect(&_timer, &QTimer::timeout, this, [this] { commit(std::exchange(_pending, Pending{})); });
    connect(&_updateTimer, &QTimer::timeout, this, [this] { commit(std::exchange(_updates, Pending{})); });
}

void HistoryModel::setPaused(bool paused)
{
    if (paused == _paused)
        return;

    flush();
    if (paused) {
        const auto ids = _runs.keys();
        for (const auto& id : ids)
            finishRun(id, Outcome::Paused);
    }
    _paused = paused;
    emit pausedChanged(paused);
}

void HistoryModel::setActiveView(const QString& id, const QString& name)
{
    if (_activeViewId == id && _activeViewName == name)
        return;
    _activeViewId = id;
    _activeViewName = name;
    emit activeViewChanged();
}

void HistoryModel::nameView(const QString& id, const QString& name)
{
    _viewData[id].name = name;
    if (_activeViewId == id)
        setActiveView(id, name);
}

void HistoryModel::bindPicker(const QString& viewId, const QString& pickerId, const NamedIds& datasets)
{
    auto& view = _viewData[viewId];
    if (datasets.isEmpty())
        view.pickers.remove(pickerId);
    else
        view.pickers.insert(pickerId, datasets);
}

void HistoryModel::forgetDrops(const QString& viewId)
{
    auto it = _viewData.find(viewId);
    if (it != _viewData.end())
        it->drops.clear();
}

void HistoryModel::forgetView(const QString& viewId)
{
    _viewData.remove(viewId);
    if (_activeViewId == viewId)
        setActiveView({}, {});
}

void HistoryModel::forgetDataset(const QString& datasetId)
{
    _nonEmptySelections.remove(datasetId);
    for (auto& view : _viewData) {
        for (auto& ids : view.pickers)
            ids.remove(datasetId);
        for (auto& ids : view.drops)
            ids.remove(datasetId);
    }
}

void HistoryModel::resetProject()
{
    // The host can already have populated the new project's pickers.
    for (auto& view : _viewData)
        view.drops.clear();
    setActiveView({}, {});
    clearHistory();
}

void HistoryModel::clearHistory()
{
    _timer.stop();
    _updateTimer.stop();
    _pending = {};
    _updates = {};
    _nonEmptySelections.clear();
    _runs.clear();
    _bookmarkCount = 0;
    _annotationCount = 0;
    clear();
}

void HistoryModel::toggleBookmark(const QModelIndex& index)
{
    if (!index.isValid() || index.model() != this || index.parent().isValid())
        return;

    auto record = index.data(Entry).value<Record>();
    // The caller must explicitly remove the annotation before unbookmarking.
    if (!record.annotation.isEmpty())
        return;
    record.bookmarked = !record.bookmarked;
    _bookmarkCount += record.bookmarked ? 1 : -1;
    setData(index, QVariant::fromValue(record), Entry);
    setData(index, record.bookmarked ? tr("Bookmarked") : QString{}, Qt::AccessibleDescriptionRole);
}

void HistoryModel::setAnnotation(const QModelIndex& index, const QString& text)
{
    if (!index.isValid() || index.model() != this || index.parent().isValid())
        return;

    auto record = index.data(Entry).value<Record>();
    const auto annotation = text.trimmed();
    if (!record.bookmarked || record.annotation == annotation)
        return;

    const bool adding = record.annotation.isEmpty();
    record.annotation = annotation;
    auto* entry = itemFromIndex(index);
    entry->setData(QVariant::fromValue(record), Entry);
    entry->setData(annotation.isEmpty() ? tr("Bookmarked") : tr("Bookmarked. Annotation: %1").arg(annotation),
                   Qt::AccessibleDescriptionRole);

    // Give even an entry without activity details an expandable, plain-text note.
    if (adding) {
        ++_annotationCount;
        auto* note = new QStandardItem(annotation);
        note->setEditable(false);
        note->setData(true, AnnotationRow);
        entry->insertRow(0, note);
    } else if (annotation.isEmpty()) {
        --_annotationCount;
        entry->removeRow(0);
    } else {
        entry->child(0)->setText(annotation);
    }
}

void HistoryModel::openView(const QString& pluginId, const QString& name)
{
    if (_paused)
        return;

    // A caller can load data immediately after pluginAdded. Only unprompted
    // settings from this instance belong to the initial view entry.
    flush();
    nameView(pluginId, name);
    prepare("settings/" + pluginId, {}).openedView = { pluginId, name, true, Activity::Views };
}

void HistoryModel::addEvent(const QString& icon, const QString& title, const QString& subtitle,
                            const QStringList& details, const Context& context)
{
    if (_paused)
        return;

    flush();
    Record record;
    record.activity = context.activity;
    record.include(context);
    associate(record);
    appendEntry(icon, title, subtitle, details, record);
}

HistoryModel::Pending& HistoryModel::prepare(const QString& key, const Interaction& input)
{
    // An unrelated update in another view must not end a wheel burst or
    // separate a picker's effects from its own (possibly later) signal.
    if (!input.sequence) {
        if (_updates.key != key) {
            commit(std::exchange(_updates, Pending{}));
            _updates.key = key;
        }
        _updateTimer.start(Interaction::settleMs);
        return _updates;
    }

    if (_pending.input.sequence != input.sequence)
        flush();
    _pending.input = input;
    _timer.start(Interaction::settleMs);
    return _pending;
}

void HistoryModel::addChange(const QString& key, const QString& title, const QString& source,
                             const QString& before, const QString& after, const Interaction& input,
                             const Context& context, Setting setting, const QString& beforeId, const QString& afterId)
{
    if (_paused || key.isEmpty() || (before == after && beforeId == afterId))
        return;

    // Loading data often initializes many controls in one view. Keep the
    // individual deltas, but show one summary per instance for that burst.
    QString group = context.pluginId.isEmpty() ? key : "settings/" + context.pluginId;
    if (!context.publicActionId.isEmpty() && _updates.openedView.pluginId != context.pluginId)
        group = "linked/" + context.publicActionId;
    auto& changes = prepare(group, input).changes;
    const auto found = std::find_if(changes.begin(), changes.end(), [&key](const Change& change) {
        return change.key == key;
    });
    if (found == changes.end())
        changes.append(Change{key, title, source, before, after, setting, context, beforeId, afterId});
    else {
        found->after = after;
        found->afterId = afterId;
        found->context.datasets.insert(context.datasets);
    }
}

void HistoryModel::addSelection(const QString& datasetId, const QString& name, const QString& type,
                                int count, const Interaction& input, std::optional<ClusterSelection> clusters)
{
    // An explicit deselection can be the first event after clearing history.
    // Ignore repeated automatic notifications for an empty selection.
    // Equal nonzero counts, on the other hand, can represent different items.
    if (count > 0)
        _nonEmptySelections.insert(datasetId);
    else if (!_nonEmptySelections.remove(datasetId) && input.selectionDatasetId.isEmpty())
        return;
    if (_paused)
        return;

    if (!input.sequence || input.selectionDatasetId != datasetId)
        clusters.reset();
    else if (clusters && clusters->names.size() != count)
        clusters->names.clear();

    prepare("selection", input).selections.insert(datasetId, Selection{name, type, count, std::move(clusters)});
}

void HistoryModel::addCommand(const QString& key, const QString& title, const QString& source,
                              const Interaction& input, const Context& context)
{
    if (_paused)
        return;

    auto& commands = prepare(context.publicActionId.isEmpty() ? key : "linked/" + context.publicActionId, input).commands;
    if (std::none_of(commands.cbegin(), commands.cend(), [&key](const Command& item) { return item.key == key; })) {
        const Command command{ key, title, source, context };
        if (input.controlId == key)
            commands.prepend(command);
        else
            commands.append(command);
    }
}

void HistoryModel::flush()
{
    _timer.stop();
    _updateTimer.stop();
    commit(std::exchange(_pending, Pending{}));
    commit(std::exchange(_updates, Pending{}));
}

void HistoryModel::associate(Record& record)
{
    const auto& input = record.input;
    if (!input.pluginId.isEmpty()) {
        record.plugins.insert(input.pluginId, input.plugin);
        if (input.isView)
            record.views.insert(input.pluginId, input.plugin);
    }

    record.datasets.insert(input.dropped);
    if (input.isView && !input.dropTarget.isEmpty() && !input.dropped.isEmpty()) {
        // A named drop slot is replaced by the next successful drop there.
        // If a real picker changed, its live value is the stronger evidence.
        auto& view = _viewData[input.pluginId];
        view.name = input.plugin;
        const bool picked = std::any_of(record.changes.cbegin(), record.changes.cend(), [&](const Change& change) {
            return change.setting == Setting::Dataset && change.context.pluginId == input.pluginId &&
                   input.dropped.contains(change.afterId);
        });
        if (picked)
            view.drops.remove(input.dropTarget);
        else
            view.drops.insert(input.dropTarget, input.dropped);
    }

    // Selection events carry the IDs of all datasets notified by Core. Only
    // associate views known to use those IDs. Sharing a dataset alone does
    // not make an unrelated control edit a shared interaction.
    const bool useViewData = record.selections.isEmpty() && record.activity != Activity::Datasets;
    for (auto it = _viewData.cbegin(); it != _viewData.cend(); ++it) {
        if (record.selections.isEmpty() && !record.views.contains(it.key()))
            continue;
        const auto inspect = [&](const auto& bindings) {
            for (const auto& ids : bindings) {
                if (useViewData)
                    record.datasets.insert(ids);
                for (auto id = ids.cbegin(); id != ids.cend(); ++id)
                    if (record.selections.contains(id.key()))
                        record.views.insert(it.key(), it->name);
            }
        };
        inspect(it->pickers);
        inspect(it->drops);
    }
}

void HistoryModel::commit(Pending batch)
{
    auto& changes = batch.changes;
    changes.removeIf([](const Change& change) { return change.before == change.after && change.beforeId == change.afterId; });
    const auto& input = batch.input;
    const auto& selections = batch.selections;
    const bool opened = !batch.openedView.pluginId.isEmpty();
    if (!opened && changes.isEmpty() && selections.isEmpty() && batch.commands.isEmpty())
        return;

    Record record;
    record.input = input;
    record.changes = changes;
    record.commands = batch.commands;
    record.selections = selections;
    record.include(batch.openedView);
    for (const auto& change : std::as_const(changes))
        record.include(change.context);
    for (const auto& command : std::as_const(batch.commands))
        record.include(command.context);
    for (auto it = selections.cbegin(); it != selections.cend(); ++it)
        record.datasets.insert(it.key(), it->name);

    // Resolve the headline after all effects arrive. A dataset drop can reset
    // a viewport and several pickers before the data source itself changes.
    const auto findChange = [&changes](auto matches) -> const Change* {
        const auto it = std::find_if(changes.cbegin(), changes.cend(), matches);
        return it == changes.cend() ? nullptr : &*it;
    };
    const auto direct = findChange([&](const Change& change) { return change.key == input.controlId; });
    // An edit made in a shared parameter panel has no initiating view. Its
    // public action ID is the same on each observed private copy.
    const auto shared = findChange([&](const Change& change) {
        return input.sequence && !input.controlId.isEmpty() && change.context.publicActionId == input.controlId;
    });
    const auto zoom = findChange([](const Change& change) { return change.setting == Setting::Zoom; });
    const auto tool = findChange([](const Change& change) { return change.setting == Setting::Tool; });
    const auto viewport = findChange([](const Change& change) { return change.setting == Setting::Viewport; });
    const bool wheel = input.kind == Interaction::Kind::Wheel;
    const bool drag = input.kind == Interaction::Kind::Drag;
    const bool directCommand = !batch.commands.isEmpty() && batch.commands.first().key == input.controlId;
    const auto primary = input.selectionDatasetId.isEmpty() ? selections.cend() : selections.constFind(input.selectionDatasetId);
    const bool cleared = !selections.isEmpty() && std::all_of(selections.cbegin(), selections.cend(),
        [](const Selection& selection) { return selection.count == 0; });
    bool background = !input.sequence && !opened;
    QString icon, title, subtitle;
    QStringList details;
    bool clusterSummary = false;
    const Change* main = nullptr;
    if (opened) {
        record.activity = Activity::Views;
        icon = "eye";
        title = tr("Opened view");
        subtitle = batch.openedView.name;
    } else if (input.kind == Interaction::Kind::Drop) {
        record.activity = Activity::Datasets;
        icon = "database";
        title = input.dropTarget.isEmpty() ? tr("Dropped dataset") : tr("Drop · %1").arg(input.dropTarget);
        subtitle = tr("%1 · %2").arg(input.datasets, input.plugin);
    } else if (direct || shared) {
        main = direct ? direct : shared;
    } else if (!batch.commands.isEmpty() && !cleared && (directCommand || selections.isEmpty())) {
        const auto command = batch.commands.takeFirst();
        record.actionId = command.key;
        record.activity = command.context.activity;
        // A custom command can restore a shared selection. Merely saving
        // a selection inside a view produces no dataset selection event.
        if (record.activity == Activity::Other && !selections.isEmpty())
            record.activity = Activity::Selection;
        icon = "bolt";
        title = command.title;
        subtitle = command.source;
    } else if (wheel && tool) {
        main = tool;
    } else if ((wheel || drag) && zoom) {
        main = zoom;
    } else if (drag && viewport && selections.isEmpty()) {
        record.activity = Activity::Navigation;
        icon = "arrows-up-down-left-right";
        title = tr("Panned view");
        subtitle = input.plugin;
    } else if (!selections.isEmpty()) {
        record.activity = Activity::Selection;
        if (directCommand || primary != selections.cend())
            record.actionId = input.controlId;
        icon = "arrow-pointer";
        if (primary != selections.cend()) {
            // Lead with the dataset the user edited, even if linked datasets
            // reported their results first or contain many more selected items.
            clusterSummary = primary->clusters.has_value();
            if (clusterSummary)
                title = clusterTitle(*primary, details);
            else
                title = primary->count == 0 ? tr("Selection cleared") : tr("%1 selected").arg(QLocale().toString(primary->count));
            subtitle = tr("%1 · %2").arg(primary->name, input.plugin);
        } else if (selections.size() == 1) {
            const auto& selection = selections.first();
            title = cleared ? tr("Selection cleared") : tr("%1 selected").arg(QLocale().toString(selection.count));
            subtitle = tr("%1 (%2)").arg(selection.name, selection.type);
            if (!input.plugin.isEmpty())
                subtitle += tr(" · %1").arg(input.plugin);
        } else {
            title = cleared ? tr("Selection cleared in %1 datasets").arg(selections.size())
                            : tr("Selection changed in %1 datasets").arg(selections.size());
            subtitle = input.plugin.isEmpty() ? tr("%1 and %2 more").arg(selections.first().name).arg(selections.size() - 1)
                                              : input.plugin;
        }
    } else if (changes.size() == 1) {
        main = &changes.constFirst();
    } else {
        // A custom widget may not expose its control. Prefer one unambiguous
        // picker result, but never guess between several candidate settings.
        if (input.sequence) {
            for (const auto& change : std::as_const(changes)) {
                if (change.setting != Setting::Dataset && change.setting != Setting::Choice)
                    continue;
                if (main && !change.context.publicActionId.isEmpty() &&
                    main->context.publicActionId == change.context.publicActionId) {
                    if (change.context.pluginId == input.pluginId)
                        main = &change;
                    continue;
                }
                if (main) {
                    main = nullptr;
                    break;
                }
                main = &change;
            }
        }
        if (!main) {
            record.activity = changes.constFirst().context.activity;
            for (const auto& change : std::as_const(changes))
                if (change.context.activity != record.activity)
                    record.activity = Activity::Other;
            icon = "sliders";
            background = !wheel && !drag;
            title = wheel ? tr("Wheel adjustment") : drag ? tr("Drag adjustment") :
                    tr("%1 settings updated").arg(changes.size());
            subtitle = changes.constFirst().source.section(" / ", 0, 0);
        }
    }

    if (main) {
        const bool sharedEdit = !direct && main == shared;
        record.actionId = sharedEdit ? input.controlId : main->key;
        record.activity = main->context.activity;
        switch (main->setting) {
            case Setting::Zoom:
            case Setting::Viewport: record.activity = Activity::Navigation; break;
            case Setting::Dataset: record.activity = Activity::Datasets; break;
            case Setting::Tool: record.activity = Activity::Selection; break;
            default: break;
        }
        if (main == zoom && (wheel || drag || direct)) {
            icon = "magnifying-glass";
            title = tr("Zoomed");
            subtitle = tr("%1% → %2%").arg(main->before, main->after);
        } else {
            icon = "sliders";
            title = direct || sharedEdit || (wheel && main == tool) ? tr("Changed %1").arg(main->title)
                                                                   : tr("%1 updated").arg(main->title);
            subtitle = tr("%1 → %2").arg(main->before, main->after);
        }
        if (sharedEdit && record.views.size() > 1)
            subtitle += tr(" · %1 linked views").arg(record.views.size());
        else
            subtitle += tr(" · %1").arg(main->source.section(" / ", 0, 0));
        details << main->source << tr("Previous value · %1").arg(main->before) << tr("New value · %1").arg(main->after);
    }
    // The cluster headline and subtitle already identify the count and input.
    const bool hasClusterDetail = clusterSummary && !details.isEmpty();
    if (background && !input.sequence)
        details << tr("No matching input observed");
    else if (!input.selectionDatasetId.isEmpty()) {
        if (!clusterSummary)
            details << tr("Input in · %1").arg(input.plugin);
    } else if (!direct && !directCommand && !input.plugin.isEmpty() && input.kind == Interaction::Kind::Other &&
               record.views.size() <= 1)
        details << tr("Recent input · %1").arg(input.plugin);

    for (const auto& command : std::as_const(batch.commands))
        details << tr("Command · %1 · %2").arg(command.title, command.source);
    for (const auto& change : std::as_const(changes)) {
        if (&change != main)
            details << tr("%1 · %2 → %3 · %4").arg(change.title, change.before, change.after, change.source);
    }
    const auto selectionDetail = [](const Selection& selection) {
        const auto count = selection.count == 0 ? tr("Cleared") : tr("%1 selected").arg(QLocale().toString(selection.count));
        return tr("%1 (%2) · %3").arg(selection.name, selection.type, count);
    };
    if (primary != selections.cend() && !clusterSummary)
        details << selectionDetail(*primary);
    for (auto it = selections.cbegin(); it != selections.cend(); ++it)
        if (it != primary)
            details << selectionDetail(*it);
    record.background = background;
    associate(record);
    if (record.views.size() > 1) {
        auto related = record.views;
        if (input.isView) {
            details << tr("Input in · %1").arg(input.plugin);
            related.remove(input.pluginId);
        }
        details << tr("Related views · %1").arg(related.values().join(", "));
    }
    auto* entry = appendEntry(icon, title, subtitle, details, record);
    if (hasClusterDetail)
        entry->child(0)->setData(true, WrappedDetail);
}

void HistoryModel::beginRun(const QString& id, const QString& name, const QString& output,
                            const QStringList& details, bool alreadyRunning, const Context& context)
{
    if (_paused || _runs.contains(id))
        return;

    flush();
    Run run;
    run.name = name;
    run.output = output;
    run.details = details;
    if (alreadyRunning)
        run.details << tr("Start time unavailable");
    else
        run.elapsed.start();
    Record record;
    record.activity = Activity::Analysis;
    record.actionId = id;
    record.include(context);
    auto* entry = appendEntry("play", tr("Running %1").arg(name), output, run.details, record);
    run.index = indexFromItem(entry);
    _runs.insert(id, run);
}

void HistoryModel::requestStop(const QString& id)
{
    auto found = _runs.find(id);
    if (found == _runs.end() || !found->index.isValid() || found->stopRequested)
        return;
    found->stopRequested = true;
    found->details << tr("Stop requested · %1").arg(QTime::currentTime().toString("HH:mm:ss"));
    setEntry(itemFromIndex(found->index), "stop", tr("%1 · stop requested").arg(found->name),
             found->output, found->details);
}

void HistoryModel::finishRun(const QString& id, Outcome outcome, const QString& output)
{
    const auto run = _runs.take(id);
    if (!run.index.isValid())
        return;

    QString title, icon;
    switch (outcome) {
        case Outcome::Finished:
            title = run.stopRequested ? tr("%1 ended after a stop request").arg(run.name) : tr("%1 finished").arg(run.name);
            icon = run.stopRequested ? "stop" : "check";
            break;
        case Outcome::Aborted:     title = tr("%1 stopped").arg(run.name); icon = "stop"; break;
        case Outcome::Interrupted: title = tr("%1 · outcome unknown").arg(run.name); icon = "circle-question"; break;
        case Outcome::Paused:      title = tr("%1 · tracking paused").arg(run.name); icon = "pause"; break;
    }

    const auto result = output.isEmpty() ? run.output : output;
    QString subtitle = result;
    QStringList details = run.details;
    if (outcome == Outcome::Finished || outcome == Outcome::Aborted) {
        if (run.elapsed.isValid()) {
            const auto duration = elapsedText(run.elapsed.elapsed());
            subtitle += tr(" · %1").arg(duration);
            details << tr("Duration · %1").arg(duration);
        }
        details << tr("Ended · %1").arg(QTime::currentTime().toString("HH:mm:ss"));
    }
    if (outcome == Outcome::Finished && !run.stopRequested)
        details << tr("Output · %1").arg(result);
    setEntry(itemFromIndex(run.index), icon, title, subtitle, details);
}

QStandardItem* HistoryModel::appendEntry(const QString& icon, const QString& title,
                                        const QString& subtitle, const QStringList& details, Record record)
{
    record.id = _nextId++;
    record.timestamp = QDateTime::currentDateTime();
    auto* entry = new QStandardItem();
    entry->setEditable(false);
    entry->setData(QVariant::fromValue(record), Entry);
    entry->setData(record.background, Background);
    entry->setData(record.timestamp.toString("HH:mm:ss"), Time);
    setEntry(entry, icon, title, subtitle, details);
    // Keep bookmarks in chronological order outside the ordinary entry limit.
    // Trim on insertion so removing a bookmark never deletes the row on click.
    int oldest = 0;
    while (rowCount() - _bookmarkCount >= maximumEntries) {
        while (index(oldest, 0).data(Entry).value<Record>().bookmarked)
            ++oldest;
        removeRow(oldest);
    }
    appendRow(entry);
    return entry;
}

void HistoryModel::setEntry(QStandardItem* entry, const QString& icon, const QString& title,
                            const QString& subtitle, const QStringList& details)
{
    const auto time = entry->data(Time).toString();
    const auto text = QStringList{ title, subtitle, time, details.join('\n') }.join('\n').trimmed();
    entry->setText(title);
    entry->setData(subtitle, Subtitle);
    entry->setData(icon, IconName);
    const auto record = entry->data(Entry).value<Record>();
    entry->setData(QStringList{ text, record.views.values().join('\n'), record.datasets.values().join('\n') }.join('\n'), SearchText);
    entry->setData(text, Qt::AccessibleTextRole);
    entry->setToolTip("<qt>" + text.toHtmlEscaped().replace('\n', "<br>") + "</qt>");

    // Keep an expanded analysis row open while its status and details change.
    const int firstDetail = record.annotation.isEmpty() ? 0 : 1;
    for (int i = 0; i < details.size(); ++i) {
        auto* child = entry->child(firstDetail + i);
        const auto& detail = details.at(i);
        if (child && child->text() == detail)
            continue;
        if (!child) {
            child = new QStandardItem();
            child->setEditable(false);
            entry->appendRow(child);
        }
        child->setText(detail);
        child->setToolTip("<qt>" + detail.toHtmlEscaped() + "</qt>");
    }
}

} // namespace history
