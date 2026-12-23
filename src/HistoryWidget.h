#pragma once

#include <QIcon>
#include <QWidget>

namespace history {

class HistoryModel;

/** Dock contents only. Closing the view leaves recording and its model intact. */
class HistoryWidget final : public QWidget
{
public:
    using IconProvider = QIcon (*)(const QString&);
    HistoryWidget(HistoryModel& history, IconProvider icon, QWidget* parent = nullptr);
};

} // namespace history
