#include "SessionRecorder.h"
#include "HistoryPlugin.h"

#include <AbstractActionsManager.h>
#include <AbstractDataManager.h>
#include <AbstractPluginManager.h>
#include <AbstractProjectManager.h>
#include <AnalysisPlugin.h>
#include <CoreInterface.h>
#include <Set.h>
#include <ViewPlugin.h>
#include <actions/DatasetPickerAction.h>
#include <actions/DecimalAction.h>
#include <actions/IntegralAction.h>
#include <actions/OptionAction.h>
#include <actions/OptionsAction.h>
#include <actions/ToggleAction.h>
#include <actions/TriggerAction.h>
#include <event/Event.h>

#include <QPointer>
#include <QThread>

namespace history {
namespace {

using namespace mv::gui;
using mv::plugin::Plugin;
using mv::plugin::Type;

// Look up the owning plugin, not the widget currently presenting the action.
// A toolbar, dialog and context menu can all present the same action.
Plugin* ownerOf(WidgetAction* action)
{
    for (auto* parent = action->parent(); parent; parent = parent->parent()) {
        if (auto* plugin = dynamic_cast<Plugin*>(parent))
            return plugin;
    }
    return nullptr;
}

bool tracked(Plugin* plugin)
{
    // History is a regular view, but opening or closing it is not an exploration step.
    if (!plugin || plugin->getType() == Type::DATA || dynamic_cast<HistoryPlugin*>(plugin))
        return false;

    const auto* view = dynamic_cast<mv::plugin::ViewPlugin*>(plugin);
    return !view || !view->isSystemViewPlugin();
}

bool internalAction(WidgetAction* action, Plugin* plugin)
{
    // Keep dock, help and interface settings out of the exploration history.
    WidgetActions excluded{ &plugin->getDestroyAction(), &plugin->getLearningCenterAction() };
    if (auto* view = dynamic_cast<mv::plugin::ViewPlugin*>(plugin)) {
        excluded << &view->getEditorAction() << &view->getMayFloatAction() << &view->getMayMoveAction()
                 << &view->getMayCloseAction() << &view->getDockingOptionsAction() << &view->getLockingAction()
                 << &view->getVisibleAction() << &view->getHeadsUpDisplayAction();
    }

    for (auto* step = static_cast<QObject*>(action); step && step != plugin; step = step->parent())
        if (excluded.contains(qobject_cast<WidgetAction*>(step)))
            return true;
    return false;
}

QString actionSource(WidgetAction* action, Plugin* plugin)
{
    QStringList path;
    for (auto* parent = action->parent(); parent && parent != plugin; parent = parent->parent()) {
        const auto* group = qobject_cast<WidgetAction*>(parent);
        if (group && !group->text().isEmpty())
            path.prepend(group->text());
    }
    path.prepend(plugin->getGuiName());
    return path.join(" / ");
}

QString datasetLabel(const mv::Dataset<>& dataset)
{
    return dataset.isValid() ? dataset->getGuiName() : QObject::tr("None");
}

QString toggleLabel(bool checked)
{
    return checked ? QObject::tr("On") : QObject::tr("Off");
}

QString optionsLabel(const QStringList& values)
{
    if (values.isEmpty())
        return QObject::tr("None");
    const auto sample = values.mid(0, 5).join(", ");
    return values.size() <= 5 ? sample : QObject::tr("%1 … (%2 total)").arg(sample).arg(values.size());
}

} // namespace

SessionRecorder::SessionRecorder(QObject* parent) :
    QObject(parent)
{
}

bool SessionRecorder::recording() const
{
    return !_shuttingDown && !_creatingProject && !_history.isPaused() && mv::projects().hasProject()
        && mv::projects().getState() == mv::AbstractProjectManager::State::Idle;
}

void SessionRecorder::start()
{
    using namespace mv;

    connect(core(), &CoreInterface::aboutToBeDestroyed, this, [this] {
        _shuttingDown = true;
        // EventListener unregisters through Core, so release it before the managers disappear.
        _selectionListener.reset();
        _attached.clear();
        _history.clearHistory();
    });
    connect(&projects(), &AbstractProjectManager::projectAboutToBeCreated, this, [this] {
        _creatingProject = true;
    });
    connect(&projects(), &AbstractProjectManager::projectCreated, this, [this] {
        _creatingProject = false;
        _history.clearHistory();
    });
    connect(&projects(), &AbstractProjectManager::projectOpened, this, [this] {
        _history.clearHistory();
    });
    connect(&projects(), &AbstractProjectManager::projectImported, this, [this] {
        if (recording())
            _history.addEvent("file-import", tr("Project data imported"), tr("Current project"));
    });

    connect(&plugins(), &AbstractPluginManager::pluginAdded, this, [this](Plugin* plugin) {
        attach(plugin);
        pluginChanged(plugin, true);
    });
    connect(&plugins(), &AbstractPluginManager::pluginAboutToBeDestroyed, this, [this](Plugin* plugin) {
        _attached.remove(plugin);
        pluginChanged(plugin, false);
    });

    // DataManager emits once per addition. Some loaders also broadcast DatasetAdded
    // through EventManager, so subscribing to both would duplicate the same dataset.
    connect(&mv::data(), &AbstractDataManager::datasetAdded, this,
            [this](const Dataset<>& dataset, const Dataset<>& parent) {
        if (!recording() || !dataset.isValid())
            return;

        QStringList details{ tr("Type · %1").arg(dataset->getDataType().getTypeString()) };
        if (parent.isValid())
            details << tr("Parent · %1").arg(parent->getGuiName());
        _history.addEvent("database", tr("Dataset added"), dataset->getGuiName(), details);
    });
    connect(&mv::data(), &AbstractDataManager::datasetAboutToBeRemoved, this, [this](const Dataset<>& dataset) {
        if (recording() && dataset.isValid())
            _history.addEvent("trash", tr("Dataset removed"), dataset->getGuiName(),
                              { tr("Type · %1").arg(dataset->getDataType().getTypeString()) });
    });

    _selectionListener = std::make_unique<EventListener>();
    _selectionListener->addSupportedEventType(static_cast<std::uint32_t>(EventType::DatasetDataSelectionChanged));
    _selectionListener->registerDataEvent([this](DatasetEvent* event) {
        if (QThread::currentThread() != thread() || !recording())
            return;

        const auto dataset = event->getDataset();
        if (!dataset.isValid() || dataset->isAboutToBeRemoved())
            return;

        _history.addSelection(dataset->getId(), dataset->getGuiName(), dataset->getDataType().getTypeString(),
                              dataset->getSelectionSize());
    });

    for (auto* plugin : plugins().getPluginsByTypes())
        attach(plugin);

    connect(&actions(), &AbstractActionsManager::actionAdded, this, [this](WidgetAction* action) {
        if (QThread::currentThread() != thread() || !_attached.contains(ownerOf(action)))
            return;

        // For actions created later, actionAdded fires inside the base constructor.
        // Wait until the concrete type is usable and tolerate temporary menu actions.
        QTimer::singleShot(0, this, [this, guard = QPointer<WidgetAction>(action)] {
            if (guard && !_shuttingDown)
                observe(guard);
        });
    }, Qt::DirectConnection);
}

void SessionRecorder::attach(Plugin* plugin)
{
    if (_shuttingDown || !tracked(plugin) || _attached.contains(plugin))
        return;

    // pluginAdded runs after init() but before a caller can immediately loadData().
    // Attach existing controls now so the first dataset assignment is observable.
    _attached.insert(plugin);
    const auto controls = plugin->findChildren<WidgetAction*>();
    for (auto* action : controls)
        observe(action);
}

void SessionRecorder::pluginChanged(Plugin* plugin, bool added)
{
    if (!recording() || !tracked(plugin))
        return;

    const bool view = plugin->getType() == Type::VIEW;
    if (view) {
        _history.addEvent(added ? "eye" : "eye-slash", added ? tr("Opened view") : tr("Closed view"),
                          plugin->getGuiName());
    } else if (added) {
        QStringList details;
        if (auto* analysis = dynamic_cast<mv::plugin::AnalysisPlugin*>(plugin)) {
            for (const auto& input : analysis->getInputDatasets())
                if (input.isValid())
                    details << tr("Input · %1").arg(input->getGuiName());
            for (const auto& output : analysis->getOutputDatasets())
                if (output.isValid())
                    details << tr("Output · %1").arg(output->getGuiName());
        }
        // A plugin being instantiated does not imply a successful computation.
        _history.addEvent("puzzle-piece", tr("Opened %1 plugin").arg(mv::plugin::getPluginTypeName(plugin->getType()).toLower()),
                          plugin->getGuiName(), details);
    }
}

void SessionRecorder::observe(WidgetAction* action)
{
    auto* plugin = ownerOf(action);
    if (!_attached.contains(plugin) || internalAction(action, plugin))
        return;

    // Baselines advance even while paused or loading a project. No free-form text
    // fields, file paths from string actions, or serialized plugin state are read.
    const auto watch = [this, action, plugin](auto* control, auto signal, auto format, const auto& initial) {
        connect(control, signal, this,
                [this, action, owner = QPointer<Plugin>(plugin), format, previous = format(initial)](const auto& value) mutable {
            const QString current = format(value);
            if (recording() && _attached.contains(owner) && current != previous)
                _history.addChange(action->getId(), action->text(), actionSource(action, owner), previous, current);
            previous = current;
        });
    };

    if (auto* picker = qobject_cast<DatasetPickerAction*>(action)) {
        watch(picker, &DatasetPickerAction::currentDatasetChanged, datasetLabel, picker->getCurrentDataset());
    } else if (auto* decimal = qobject_cast<DecimalAction*>(action)) {
        watch(decimal, &DecimalAction::valueChanged, [](float value) { return QString::number(value, 'g', 8); },
              decimal->getValue());
    } else if (auto* integer = qobject_cast<IntegralAction*>(action)) {
        watch(integer, &IntegralAction::valueChanged, [](std::int32_t value) { return QString::number(value); },
              integer->getValue());
    } else if (auto* toggle = qobject_cast<ToggleAction*>(action)) {
        watch(toggle, &QAction::toggled, toggleLabel, toggle->isChecked());
    } else if (auto* option = qobject_cast<OptionAction*>(action)) {
        watch(option, &OptionAction::currentTextChanged,
              [](const QString& value) { return value.isEmpty() ? tr("None") : value; }, option->getCurrentText());
    } else if (auto* options = qobject_cast<OptionsAction*>(action)) {
        watch(options, &OptionsAction::selectedOptionsChanged, optionsLabel, options->getSelectedOptions());
    } else if (auto* trigger = qobject_cast<TriggerAction*>(action)) {
        connect(trigger, &QAction::triggered, this, [this, action, owner = QPointer<Plugin>(plugin)] {
            if (recording() && _attached.contains(owner))
                _history.addEvent("bolt", tr("Triggered %1").arg(action->text()), actionSource(action, owner));
        });
    } else if (action->metaObject()->indexOfSignal("selectionChanged()") >= 0) {
        // Custom actions (e.g. ordered gene lists) may expose only this signal.
        connect(action, SIGNAL(selectionChanged()), this, SLOT(customSelectionChanged()));
    }
}

void SessionRecorder::customSelectionChanged()
{
    auto* action = qobject_cast<WidgetAction*>(sender());
    if (!recording() || !action)
        return;
    if (auto* plugin = ownerOf(action); _attached.contains(plugin))
        _history.addEvent("list-check", tr("%1 changed").arg(action->text()), actionSource(action, plugin));
}

} // namespace history
