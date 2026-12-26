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

} // namespace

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

void HistoryModel::clearHistory()
{
    _timer.stop();
    _updateTimer.stop();
    _pending = {};
    _updates = {};
    _nonEmptySelections.clear();
    _runs.clear();
    clear();
}

void HistoryModel::openView(const QString& pluginId, const QString& name)
{
    if (_paused)
        return;

    // A caller can load data immediately after pluginAdded. Only unprompted
    // settings from this instance belong to the initial view entry.
    flush();
    prepare("settings/" + pluginId, {}).openedView = name;
}

void HistoryModel::addEvent(const QString& icon, const QString& title, const QString& subtitle,
                            const QStringList& details)
{
    if (_paused)
        return;

    flush();
    appendEntry(icon, title, subtitle, details);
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
                             const QString& pluginId, Setting setting)
{
    if (_paused || key.isEmpty() || before == after)
        return;

    // Loading data often initializes many controls in one view. Keep the
    // individual deltas, but show one summary per instance for that burst.
    auto& changes = prepare(input.sequence || pluginId.isEmpty() ? key : "settings/" + pluginId, input).changes;
    const auto found = std::find_if(changes.begin(), changes.end(), [&key](const Change& change) {
        return change.key == key;
    });
    if (found == changes.end())
        changes.append(Change{key, title, source, before, after, setting});
    else
        found->after = after;
}

void HistoryModel::addSelection(const QString& datasetId, const QString& name, const QString& type,
                                int count, const Interaction& input)
{
    // Repeated tool notifications for an empty selection are not clears.
    // Equal nonzero counts, on the other hand, can represent different items.
    if (count > 0)
        _nonEmptySelections.insert(datasetId);
    else if (!_nonEmptySelections.remove(datasetId))
        return;
    if (_paused)
        return;

    prepare("selection", input).selections.insert(datasetId, Selection{name, type, count});
}

void HistoryModel::addCommand(const QString& key, const QString& title, const QString& source,
                              const Interaction& input)
{
    if (_paused)
        return;

    auto& commands = prepare(key, input).commands;
    if (std::none_of(commands.cbegin(), commands.cend(), [&key](const Command& item) { return item.key == key; })) {
        const Command command{ key, title, source };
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

void HistoryModel::commit(Pending batch)
{
    auto& changes = batch.changes;
    changes.removeIf([](const Change& change) { return change.before == change.after; });
    const auto& input = batch.input;
    const auto& selections = batch.selections;
    if (batch.openedView.isEmpty() && changes.isEmpty() && selections.isEmpty() && batch.commands.isEmpty())
        return;

    // Resolve the headline after all effects arrive. A dataset drop can reset
    // a viewport and several pickers before the data source itself changes.
    const auto findChange = [&changes](auto matches) -> const Change* {
        const auto it = std::find_if(changes.cbegin(), changes.cend(), matches);
        return it == changes.cend() ? nullptr : &*it;
    };
    const auto direct = findChange([&](const Change& change) { return change.key == input.controlId; });
    const auto zoom = findChange([](const Change& change) { return change.setting == Setting::Zoom; });
    const auto tool = findChange([](const Change& change) { return change.setting == Setting::Tool; });
    const auto viewport = findChange([](const Change& change) { return change.setting == Setting::Viewport; });
    const bool wheel = input.kind == Interaction::Kind::Wheel;
    const bool drag = input.kind == Interaction::Kind::Drag;
    const bool directCommand = !batch.commands.isEmpty() && batch.commands.first().key == input.controlId;
    const bool cleared = !selections.isEmpty() && std::all_of(selections.cbegin(), selections.cend(),
        [](const Selection& selection) { return selection.count == 0; });
    bool background = !input.sequence && batch.openedView.isEmpty();
    QString icon, title, subtitle;
    QStringList details;
    const Change* main = nullptr;
    if (!batch.openedView.isEmpty()) {
        icon = "eye";
        title = tr("Opened view");
        subtitle = batch.openedView;
    } else if (input.kind == Interaction::Kind::Drop) {
        icon = "database";
        title = input.dropTarget.isEmpty() ? tr("Dropped dataset") : tr("Drop · %1").arg(input.dropTarget);
        subtitle = tr("%1 · %2").arg(input.datasets, input.plugin);
    } else if (direct) {
        main = direct;
    } else if (!batch.commands.isEmpty() && !cleared && (directCommand || selections.isEmpty())) {
        const auto command = batch.commands.takeFirst();
        icon = "bolt";
        title = command.title;
        subtitle = command.source;
    } else if (wheel && tool) {
        main = tool;
    } else if ((wheel || drag) && zoom) {
        main = zoom;
    } else if (drag && viewport && selections.isEmpty()) {
        icon = "arrows-up-down-left-right";
        title = tr("Panned view");
        subtitle = input.plugin;
    } else if (!selections.isEmpty()) {
        icon = "arrow-pointer";
        if (selections.size() == 1) {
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
                if (main) {
                    main = nullptr;
                    break;
                }
                main = &change;
            }
        }
        if (!main) {
            icon = "sliders";
            background = !wheel && !drag;
            title = wheel ? tr("Wheel adjustment") : drag ? tr("Drag adjustment") :
                    tr("%1 settings updated").arg(changes.size());
            subtitle = changes.constFirst().source.section(" / ", 0, 0);
        }
    }

    if (main) {
        if (main == zoom && (wheel || drag || direct)) {
            icon = "magnifying-glass";
            title = tr("Zoomed");
            subtitle = tr("%1% → %2%").arg(main->before, main->after);
        } else {
            icon = "sliders";
            title = direct || (wheel && main == tool) ? tr("Changed %1").arg(main->title)
                                                     : tr("%1 updated").arg(main->title);
            subtitle = tr("%1 → %2").arg(main->before, main->after);
        }
        subtitle += tr(" · %1").arg(main->source.section(" / ", 0, 0));
        details << main->source << tr("Previous value · %1").arg(main->before) << tr("New value · %1").arg(main->after);
    }
    if (background && !input.sequence)
        details << tr("No matching input observed");
    else if (!direct && !directCommand && !input.plugin.isEmpty() && input.kind == Interaction::Kind::Other)
        details << tr("Recent input · %1").arg(input.plugin);

    for (const auto& command : std::as_const(batch.commands))
        details << tr("Command · %1 · %2").arg(command.title, command.source);
    for (const auto& change : std::as_const(changes)) {
        if (&change != main)
            details << tr("%1 · %2 → %3 · %4").arg(change.title, change.before, change.after, change.source);
    }
    for (const auto& selection : selections) {
        const auto count = selection.count == 0 ? tr("Cleared") : tr("%1 selected").arg(QLocale().toString(selection.count));
        details << tr("%1 (%2) · %3").arg(selection.name, selection.type, count);
    }
    appendEntry(icon, title, subtitle, details, background);
}

void HistoryModel::beginRun(const QString& id, const QString& name, const QString& output,
                            const QStringList& details, bool alreadyRunning)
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
    auto* entry = appendEntry("play", tr("Running %1").arg(name), output, run.details);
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
                                        const QString& subtitle, const QStringList& details, bool background)
{
    auto* entry = new QStandardItem();
    entry->setEditable(false);
    entry->setData(background, Background);
    entry->setData(QTime::currentTime().toString("HH:mm:ss"), Time);
    setEntry(entry, icon, title, subtitle, details);
    if (rowCount() >= maximumEntries)
        removeRow(0);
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
    entry->setData(text, SearchText);
    entry->setData(text, Qt::AccessibleTextRole);
    entry->setToolTip("<qt>" + text.toHtmlEscaped().replace('\n', "<br>") + "</qt>");

    // Keep an expanded analysis row open while its status and details change.
    for (int i = 0; i < details.size(); ++i) {
        auto* child = entry->child(i);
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
