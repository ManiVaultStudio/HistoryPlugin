#include "HistoryPlugin.h"
#include "HistoryWidget.h"
#include "SessionRecorder.h"

#include <CoreInterface.h>
#include <util/StyledIcon.h>
#include <QVBoxLayout>

HistoryPlugin::HistoryPlugin(const mv::plugin::PluginFactory* factory, history::HistoryModel& history) :
    ViewPlugin(factory),
    _history(history)
{
    getGuiNameAction().setString(getKind());
    setText(getKind());
}

void HistoryPlugin::init()
{
    auto* layout = new QVBoxLayout(&getWidget());
    layout->setContentsMargins(0, 0, 0, 0);
    const auto icon = [](const QString& name) -> QIcon { return mv::util::StyledIcon(name); };
    layout->addWidget(new history::HistoryWidget(_history, icon, &getWidget()));
}

HistoryPluginFactory::HistoryPluginFactory() :
    ViewPluginFactory(false)
{
    setMaximumNumberOfInstances(1);
    setIconByName("clock-rotate-left");
    setPreferredDockArea(mv::gui::DockAreaFlag::Right);
    getPluginMetadata().setDescription("Review the current exploration session");
    getPluginMetadata().setSummary("Shows recent views, analyses, datasets, selections and settings. History stays in memory.");
}

void HistoryPluginFactory::initialize()
{
    ViewPluginFactory::initialize();

    // The factory outlives individual dock widgets. Other managers may still be
    // initializing when ManiVault first discovers this plugin.
    _recorder = new history::SessionRecorder(this);
    if (mv::core()->isInitialized())
        _recorder->start();
    else
        connect(mv::core(), &mv::CoreInterface::initialized, _recorder, &history::SessionRecorder::start);
}

mv::plugin::ViewPlugin* HistoryPluginFactory::produce()
{
    return new HistoryPlugin(this, _recorder->history());
}
