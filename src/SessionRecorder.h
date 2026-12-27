#pragma once

#include "DatasetSelectionTracker.h"
#include "HistoryModel.h"

#include <event/EventListener.h>
#include <QPointer>
#include <QSet>
#include <memory>

namespace mv { class DatasetImpl; }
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
    bool eventFilter(QObject* receiver, QEvent* event) override;
    bool watchDatasetSelection(QWidget* receiver, QEvent* event);
    Interaction recentInput(mv::plugin::Plugin* owner = nullptr, mv::gui::WidgetAction* control = nullptr) const;
    void attach(mv::plugin::Plugin* plugin);
    void pluginChanged(mv::plugin::Plugin* plugin, bool added);
    void observe(mv::gui::WidgetAction* action);
    void observeDataset(mv::DatasetImpl* dataset);

    HistoryModel _history;
    std::unique_ptr<mv::EventListener> _selectionListener;
    QSet<mv::plugin::Plugin*> _attached;
    QSet<mv::gui::WidgetAction*> _controls;
    QHash<mv::DatasetImpl*, QPointer<mv::DatasetImpl>> _datasets;
    QHash<QObject*, mv::plugin::Plugin*> _views;
    GestureTracker _gestures;
    DatasetSelectionTracker _datasetSelections;
    QPointer<mv::gui::WidgetAction> _sharedControl;
    bool _creatingProject = false;
    bool _shuttingDown = false;
};

} // namespace history
