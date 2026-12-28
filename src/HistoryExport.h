#pragma once

class QAbstractItemModel;
class QToolButton;

namespace history {

class HistoryModel;

void installMarkdownExport(QToolButton* button, HistoryModel& history, const QAbstractItemModel& results);

} // namespace history
