#include "HistoryModel.h"

#include <QLocale>
#include <QTime>

namespace history {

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
    _paused = paused;
    emit pausedChanged(paused);
}

void HistoryModel::clearHistory()
{
    _timer.stop();
    _changeKey.clear();
    _selections.clear();
    _title.clear();
    _source.clear();
    _before.clear();
    _after.clear();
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

void HistoryModel::addChange(const QString& key, const QString& title, const QString& source,
                             const QString& before, const QString& after)
{
    if (_paused || key.isEmpty() || before == after)
        return;

    // Consecutive changes to the same control represent one slider drag or edit.
    if (_changeKey != key) {
        flush();
        _changeKey = key;
        _title = title;
        _source = source;
        _before = before;
    }
    _after = after;
    _timer.start(400);
}

void HistoryModel::addSelection(const QString& datasetId, const QString& name, const QString& type, int count)
{
    if (_paused)
        return;

    if (!_changeKey.isEmpty())
        flush();

    // Core can emit a selection event for each linked or derived dataset.
    // Keep each dataset's last count, without inferring which was the origin.
    const auto description = count == 0 ? tr("Cleared") : tr("%1 selected").arg(QLocale().toString(count));
    _selections[datasetId] = tr("%1 (%2) · %3").arg(name, type, description);
    _timer.start(180);
}

void HistoryModel::flush()
{
    _timer.stop();
    if (!_changeKey.isEmpty()) {
        _changeKey.clear();
        if (_before != _after) {
            appendEntry("sliders", _title, tr("%1 → %2").arg(_before, _after),
                        { _source, tr("Previous value · %1").arg(_before), tr("New value · %1").arg(_after) });
        }
    }

    if (!_selections.isEmpty()) {
        const auto details = _selections.values();
        _selections.clear();
        if (details.size() == 1)
            appendEntry("arrow-pointer", tr("Selection changed"), details.first(), {});
        else
            appendEntry("arrow-pointer", tr("Selection changed"), tr("%1 datasets").arg(details.size()), details);
    }
}

void HistoryModel::appendEntry(const QString& icon, const QString& title, const QString& subtitle,
                               const QStringList& details)
{
    const auto time = QTime::currentTime().toString("HH:mm:ss");
    const auto text = QStringList{ title, subtitle, time, details.join('\n') }.join('\n').trimmed();
    auto* entry = new QStandardItem(title);
    entry->setEditable(false);
    entry->setData(subtitle, Subtitle);
    entry->setData(time, Time);
    entry->setData(icon, IconName);
    entry->setData(text, SearchText);
    entry->setData(text, Qt::AccessibleTextRole);
    entry->setToolTip("<qt>" + text.toHtmlEscaped().replace('\n', "<br>") + "</qt>");

    for (const auto& detail : details) {
        auto* child = new QStandardItem(detail);
        child->setEditable(false);
        child->setToolTip("<qt>" + detail.toHtmlEscaped() + "</qt>");
        entry->appendRow(child);
    }

    if (rowCount() >= maximumEntries)
        removeRow(0);
    appendRow(entry);
}

} // namespace history
