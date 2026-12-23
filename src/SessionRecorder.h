#pragma once

#include "HistoryModel.h"

#include <event/EventListener.h>
#include <QSet>
#include <memory>

namespace mv::gui { class WidgetAction; }
namespace mv::plugin { class Plugin; }

namespace history {

/** Observes the public ManiVault interfaces for the lifetime of the factory. */
class SessionRecorder final : public QObject
{
    Q_OBJECT

public:
    explicit SessionRecorder(QObject* parent);
    void start();
    HistoryModel& history() { return _history; }

private slots:
    void customSelectionChanged();

private:
    bool recording() const;
    void attach(mv::plugin::Plugin* plugin);
    void pluginChanged(mv::plugin::Plugin* plugin, bool added);
    void observe(mv::gui::WidgetAction* action);

    HistoryModel _history;
    std::unique_ptr<mv::EventListener> _selectionListener;
    QSet<mv::plugin::Plugin*> _attached;
    bool _creatingProject = false;
    bool _shuttingDown = false;
};

} // namespace history
