#pragma once

#include <ViewPlugin.h>

namespace history {
class HistoryModel;
class SessionRecorder;
}

class HistoryPlugin final : public mv::plugin::ViewPlugin
{
    Q_OBJECT

public:
    HistoryPlugin(const mv::plugin::PluginFactory* factory, history::HistoryModel& history);
    void init() override;

private:
    history::HistoryModel& _history;
};

class HistoryPluginFactory final : public mv::plugin::ViewPluginFactory
{
    Q_OBJECT
    Q_INTERFACES(mv::plugin::ViewPluginFactory mv::plugin::PluginFactory)
    Q_PLUGIN_METADATA(IID "studio.manivault.HistoryPlugin" FILE "PluginInfo.json")

public:
    HistoryPluginFactory();
    void initialize() override;
    mv::plugin::ViewPlugin* produce() override;

private:
    history::SessionRecorder* _recorder = nullptr;
};
