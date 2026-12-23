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
    connect(&_timer, &QTimer::timeout, this, &HistoryModel::flush);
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
    _pending = {};
    _runs.clear();
    clear();
}

void HistoryModel::addEvent(const QString& icon, const QString& title, const QString& subtitle,
                            const QStringList& details)
{
    if (_paused)
        return;

    flush();
    appendEntry(icon, title, subtitle, details);
}

void HistoryModel::prepare(const QString& key, const Interaction& input)
{
    // Related effects can arrive before the initiating control emits its own signal.
    // Without input evidence use the explicit batch key, never proximity alone.
    if (_timer.isActive() && (_pending.input.sequence != input.sequence ||
                              (!input.sequence && _pending.key != key)))
        flush();

    if (!_timer.isActive()) {
        _pending.key = key;
        _pending.input = input;
    }
}

void HistoryModel::addChange(const QString& key, const QString& title, const QString& source,
                             const QString& before, const QString& after, const Interaction& input,
                             const QString& pluginId)
{
    if (_paused || key.isEmpty() || before == after)
        return;

    // Loading data often initializes many controls in one view. Keep the
    // individual deltas, but show one summary per instance for that burst.
    prepare(input.sequence || pluginId.isEmpty() ? key : "settings/" + pluginId, input);
    auto& changes = _pending.changes;
    const auto found = std::find_if(changes.begin(), changes.end(), [&key](const Change& change) {
        return change.key == key;
    });
    if (found == changes.end())
        changes.append(Change{key, title, source, before, after});
    else
        found->after = after;
    _timer.start(!input.sequence && changes.size() > 1 ? 150 : 400);
}

void HistoryModel::addSelection(const QString& datasetId, const QString& name, const QString& type,
                                int count, const Interaction& input)
{
    if (_paused)
        return;

    prepare("selection", input);
    _pending.selections.insert(datasetId, Selection{name, type, count});
    _timer.start(180);
}

void HistoryModel::addCommand(const QString& key, const QString& title, const QString& source,
                              const Interaction& input)
{
    if (_paused)
        return;

    prepare(key, input);
    auto& commands = _pending.commands;
    if (std::none_of(commands.cbegin(), commands.cend(), [&key](const Command& item) { return item.key == key; })) {
        const Command command{ key, title, source };
        if (input.controlId == key)
            commands.prepend(command);
        else
            commands.append(command);
    }
    _timer.start(180);
}

void HistoryModel::flush()
{
    _timer.stop();
    auto batch = std::exchange(_pending, Pending{});
    auto& changes = batch.changes;
    changes.removeIf([](const Change& change) { return change.before == change.after; });
    const auto& input = batch.input;
    const auto& selections = batch.selections;
    if (changes.isEmpty() && selections.isEmpty() && batch.commands.isEmpty())
        return;

    const auto primary = std::find_if(changes.cbegin(), changes.cend(), [&input](const Change& change) {
        return change.key == input.controlId;
    });
    QString icon, title, subtitle;
    QStringList details;
    const Change* main = nullptr;
    if (primary == changes.cend() && changes.size() > 1 && selections.isEmpty() && batch.commands.isEmpty()) {
        icon = "sliders";
        title = tr("%1 settings updated").arg(changes.size());
        subtitle = changes.constFirst().source.section(" / ", 0, 0);
    } else if (primary != changes.cend() || (!changes.isEmpty() && selections.isEmpty() && batch.commands.isEmpty())) {
        main = primary != changes.cend() ? &*primary : &changes.constFirst();
        icon = "sliders";
        title = primary != changes.cend() ? tr("Changed %1").arg(main->title) : tr("%1 updated").arg(main->title);
        subtitle = tr("%1 → %2").arg(main->before, main->after);
        details << main->source << tr("Previous value · %1").arg(main->before) << tr("New value · %1").arg(main->after);
    } else if (!selections.isEmpty()) {
        icon = "arrow-pointer";
        const bool cleared = std::all_of(selections.cbegin(), selections.cend(), [](const Selection& selection) {
            return selection.count == 0;
        });
        if (selections.size() == 1) {
            const auto& selection = selections.first();
            title = cleared ? tr("Selection cleared") : tr("%1 selected").arg(QLocale().toString(selection.count));
            subtitle = tr("%1 (%2)").arg(selection.name, selection.type);
        } else {
            title = cleared ? tr("Selection cleared in %1 datasets").arg(selections.size())
                            : tr("Selection changed in %1 datasets").arg(selections.size());
            subtitle = input.plugin.isEmpty() ? tr("%1 and %2 more").arg(selections.first().name).arg(selections.size() - 1)
                                              : tr("Recent input · %1").arg(input.plugin);
        }
    } else {
        const auto command = batch.commands.takeFirst();
        icon = "bolt";
        title = command.title;
        subtitle = command.source;
    }

    if (!input.plugin.isEmpty()) {
        if (primary == changes.cend() && selections.size() <= 1)
            details << tr("Recent input · %1").arg(input.plugin);
        if (main)
            subtitle += tr(" · %1").arg(input.plugin);
    } else {
        if (main)
            subtitle += tr(" · %1").arg(main->source.section(" / ", 0, 0));
        details << tr("No matching input observed");
    }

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
    appendEntry(icon, title, subtitle, details);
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
                                        const QString& subtitle, const QStringList& details)
{
    auto* entry = new QStandardItem();
    entry->setEditable(false);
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
