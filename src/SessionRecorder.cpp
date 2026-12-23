#include "SessionRecorder.h"
#include "HistoryPlugin.h"

#include <AbstractActionsManager.h>
#include <AbstractDataManager.h>
#include <AbstractPluginManager.h>
#include <AbstractProjectManager.h>
#include <AnalysisPlugin.h>
#include <CoreInterface.h>
#include <DatasetTask.h>
#include <Set.h>
#include <ViewPlugin.h>
#include <actions/DatasetPickerAction.h>
#include <actions/DecimalAction.h>
#include <actions/IntegralAction.h>
#include <actions/OptionAction.h>
#include <actions/OptionsAction.h>
#include <actions/ToggleAction.h>
#include <actions/TriggerAction.h>
#include <actions/WidgetActionViewWidget.h>
#include <event/Event.h>

#include <QApplication>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QThread>
#include <QToolButton>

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
        if (group && !group->text().isEmpty() && !group->text().endsWith("Action"))
            path.prepend(group->text().simplified());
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

bool isProgress(WidgetAction* action)
{
    const auto name = action->text().simplified().toLower();
    return name == "running" || name == "computed iterations" || name == "progress";
}

QString numberLabel(float value)
{
    return QString::number(value, 'g', 7);
}

// Sample public controls once, when an output task starts. In particular, an
// analysis can make its parameters read-only before reporting that it is running.
QStringList runDetails(mv::plugin::AnalysisPlugin* analysis)
{
    QStringList details;
    for (const auto& input : analysis->getInputDatasets())
        if (input.isValid())
            details << QObject::tr("Input · %1").arg(input->getGuiName());

    const auto controls = analysis->findChildren<WidgetAction*>();
    for (auto* control : controls) {
        if (internalAction(control, analysis) || isProgress(control) || control->text().isEmpty())
            continue;

        QString value;
        if (auto* picker = qobject_cast<DatasetPickerAction*>(control))
            value = datasetLabel(picker->getCurrentDataset());
        else if (auto* decimal = qobject_cast<DecimalAction*>(control))
            value = numberLabel(decimal->getValue());
        else if (auto* integer = qobject_cast<IntegralAction*>(control))
            value = QString::number(integer->getValue());
        else if (auto* option = qobject_cast<OptionAction*>(control))
            value = option->getCurrentText();
        else if (auto* toggle = qobject_cast<ToggleAction*>(control))
            value = toggleLabel(toggle->isChecked());
        else if (auto* options = qobject_cast<OptionsAction*>(control))
            value = optionsLabel(options->getSelectedOptions());

        if (!value.isEmpty())
            details << QObject::tr("%1 · %2").arg(control->text().simplified(), value);
    }
    return details;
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

Interaction SessionRecorder::recentInput(Plugin* owner, WidgetAction* control) const
{
    if (!_sinceInput.isValid() || _sinceInput.elapsed() > 250 || !_inputOwner || !_attached.contains(_inputOwner))
        return {};
    // Two views may have private actions linked to the same public parameter.
    if (owner && owner != _inputOwner.data() &&
        (!control || !_sharedControl || control->getPublicAction() != _sharedControl.data()))
        return {};
    return _input;
}

bool SessionRecorder::eventFilter(QObject* receiver, QEvent* event)
{
    // Observe the receiving widget only. No key contents, pointer coordinates
    // or text are collected. Always let the original event pass through.
    if (!event->spontaneous() || _shuttingDown)
        return false;

    const auto type = event->type();
    switch (type) {
        case QEvent::MouseMove:
            if (!_dragging || static_cast<QMouseEvent*>(event)->buttons() == Qt::NoButton)
                return false;
            break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseButtonRelease:
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
        case QEvent::Shortcut:
        case QEvent::Wheel:
        case QEvent::Drop:
        case QEvent::TouchBegin:
        case QEvent::TouchEnd:
            break;
        default:
            return false;
    }

    if (!recording()) {
        _sinceInput.invalidate();
        return false;
    }

    Plugin* owner = nullptr;
    WidgetAction* control = nullptr;
    for (auto* object = receiver; object; object = object->parent()) {
        auto* candidate = qobject_cast<WidgetAction*>(object);
        if (auto* wrapper = dynamic_cast<WidgetActionViewWidget*>(object))
            candidate = wrapper->getAction();
        else if (auto* button = qobject_cast<QToolButton*>(object))
            candidate = qobject_cast<WidgetAction*>(button->defaultAction());
        else if (auto* menu = qobject_cast<QMenu*>(object))
            candidate = qobject_cast<WidgetAction*>(menu->activeAction());

        if (candidate && _controls.contains(candidate)) {
            control = candidate;
            owner = ownerOf(control);
            break;
        }
        if ((owner = _views.value(object)))
            break;
    }

    const bool press = type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick;
    const bool sameDrag = _dragging && (type == QEvent::MouseMove || type == QEvent::MouseButtonRelease);
    _dragging = press || (sameDrag && type == QEvent::MouseMove);
    if (!_attached.contains(owner)) {
        _sinceInput.invalidate();
        return false;
    }

    const QString id = control ? control->getId() : QString{};
    const bool sameControl = !press && type != QEvent::TouchBegin && !id.isEmpty() && id == _input.controlId && _sinceInput.isValid()
                          && _sinceInput.elapsed() <= 400 && !qobject_cast<TriggerAction*>(control);
    if (owner != _inputOwner.data() || !_sinceInput.isValid() ||
        (!sameDrag && !sameControl && type != QEvent::KeyRelease))
        ++_input.sequence;
    _inputOwner = owner;
    _sharedControl = control ? control->getPublicAction() : nullptr;
    _input.plugin = owner->getGuiName();
    _input.controlId = id;
    _sinceInput.start();
    return false;
}

void SessionRecorder::start()
{
    using namespace mv;

    qApp->installEventFilter(this);
    const auto resetInput = [this] {
        _sinceInput.invalidate();
        _inputOwner.clear();
        _sharedControl.clear();
        _dragging = false;
    };
    connect(&_history, &HistoryModel::pausedChanged, this, resetInput);
    connect(&_history, &HistoryModel::modelReset, this, resetInput);
    connect(core(), &CoreInterface::aboutToBeDestroyed, this, [this] {
        _shuttingDown = true;
        qApp->removeEventFilter(this);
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
        if (auto* view = dynamic_cast<mv::plugin::ViewPlugin*>(plugin))
            _views.remove(&view->getWidget());
        pluginChanged(plugin, false);
    });

    // DataManager emits once per addition. Some loaders also broadcast DatasetAdded
    // through EventManager, so subscribing to both would duplicate the same dataset.
    connect(&mv::data(), &AbstractDataManager::datasetAdded, this,
            [this](const Dataset<>& dataset, const Dataset<>& parent) {
        if (!dataset.isValid() || _shuttingDown)
            return;
        observeTask(dataset.get());
        if (!recording())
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
                              dataset->getSelectionSize(), recentInput());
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
    if (auto* view = dynamic_cast<mv::plugin::ViewPlugin*>(plugin))
        _views.insert(&view->getWidget(), plugin);
    if (auto* analysis = dynamic_cast<mv::plugin::AnalysisPlugin*>(plugin)) {
        for (const auto& output : analysis->getOutputDatasets())
            if (output.isValid())
                observeTask(output.get());
    }
    const auto controls = plugin->findChildren<WidgetAction*>();
    for (auto* action : controls)
        observe(action);
}

void SessionRecorder::observeTask(mv::DatasetImpl* dataset)
{
    using Status = mv::Task::Status;
    using Outcome = HistoryModel::Outcome;
    auto& task = dataset->getTask();
    const auto id = task.getId();

    // Output datasets can be added before setOutputDataset associates them
    // with an analysis. Resolve the owner at run time, never from a task name.
    const auto begin = [this, id, output = QPointer<mv::DatasetImpl>(dataset)](bool alreadyRunning) {
        if (!output || !recording() || _history.hasRun(id))
            return;
        auto* analysis = output->getAnalysis();
        if (!analysis || !_attached.contains(analysis))
            return;
        auto details = runDetails(analysis);
        details.prepend(tr("Analysis · %1").arg(analysis->getGuiName()));
        _history.beginRun(id, analysis->getKind(), output->getGuiName(), details, alreadyRunning);
    };

    if (task.isRunning() || task.isRunningIndeterminate())
        begin(true);
    if (_outputs.contains(dataset))
        return;
    _outputs.insert(dataset);

    connect(&task, &mv::Task::requestAbort, this, [this, id] { _history.requestStop(id); });
    connect(&task, &mv::Task::statusChanged, this,
            [this, begin, id, output = QPointer<mv::DatasetImpl>(dataset)](Status previous, Status status) {
        if (!output || _shuttingDown)
            return;
        if (status == Status::Running || status == Status::RunningIndeterminate) {
            begin(previous == Status::Running || previous == Status::RunningIndeterminate);
            return;
        }
        if (!_history.hasRun(id))
            return;

        if (status == Status::AboutToBeAborted || status == Status::Aborting) {
            _history.requestStop(id);
        } else if (status == Status::Finished || status == Status::Aborted) {
            // Some analyses finish the parent even if a computation subtask aborted.
            bool stopped = status == Status::Aborted || previous == Status::Aborting || previous == Status::AboutToBeAborted;
            const auto children = output->getTask().getChildTasks(true);
            for (const auto* child : children)
                if (child && (child->isAborted() || child->isAborting()))
                    stopped = true;
            _history.finishRun(id, stopped ? Outcome::Aborted : Outcome::Finished, output->getGuiName());
        } else if (status == Status::Idle || status == Status::Undefined) {
            _history.finishRun(id, Outcome::Interrupted);
        }
    });
    connect(dataset, &QObject::destroyed, this, [this, dataset, id] {
        _outputs.remove(dataset);
        _history.finishRun(id, Outcome::Interrupted);
    });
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
                    details << tr("Output dataset · %1").arg(output->getGuiName());
        }
        // A plugin being instantiated does not imply a successful computation.
        _history.addEvent("puzzle-piece", tr("Opened %1").arg(plugin->getGuiName()),
                          mv::plugin::getPluginTypeName(plugin->getType()), details);
    }
}

void SessionRecorder::observe(WidgetAction* action)
{
    auto* plugin = ownerOf(action);
    if (!_attached.contains(plugin) || _controls.contains(action) || internalAction(action, plugin))
        return;
    if (plugin->getType() == Type::ANALYSIS && isProgress(action))
        return;
    _controls.insert(action);
    connect(action, &QObject::destroyed, this, [this, action] { _controls.remove(action); });

    // Baselines advance even while paused or loading a project. No free-form text
    // fields, file paths from string actions, or serialized plugin state are read.
    const auto watch = [this, action, plugin](auto* control, auto signal, auto format, const auto& initial) {
        connect(control, signal, this,
                [this, control = QPointer<WidgetAction>(action), owner = QPointer<Plugin>(plugin),
                 format, previous = format(initial)](const auto& value) mutable {
            if (!control || !_attached.contains(owner))
                return;
            const QString current = format(value);
            if (recording() && current != previous) {
                const auto input = recentInput(owner, control);
                if (control->isEnabled() || input.controlId == control->getId() || qobject_cast<DatasetPickerAction*>(control.data()))
                    _history.addChange(control->getId(), control->text().simplified(), actionSource(control, owner),
                                       previous, current, input, owner->getId());
            }
            previous = current;
        });
    };

    if (auto* picker = qobject_cast<DatasetPickerAction*>(action)) {
        watch(picker, &DatasetPickerAction::currentDatasetChanged, datasetLabel, picker->getCurrentDataset());
    } else if (auto* decimal = qobject_cast<DecimalAction*>(action)) {
        watch(decimal, &DecimalAction::valueChanged, numberLabel, decimal->getValue());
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
        connect(trigger, &QAction::triggered, this, [this, control = QPointer<WidgetAction>(action), owner = QPointer<Plugin>(plugin)] {
            if (!recording() || !control || !_attached.contains(owner))
                return;
            const auto title = control->text().simplified();
            if (auto* analysis = dynamic_cast<mv::plugin::AnalysisPlugin*>(owner.data())) {
                const auto command = title.toLower();
                if (command == "start" || command == "continue" || command == "stop") {
                    bool inRun = false;
                    for (const auto& output : analysis->getOutputDatasets()) {
                        if (!output.isValid())
                            continue;
                        const auto id = output.get()->getTask().getId();
                        if (_history.hasRun(id)) {
                            inRun = true;
                            if (command == "stop")
                                _history.requestStop(id);
                        }
                    }
                    if (inRun)
                        return;
                }
            }
            _history.addCommand(control->getId(), title, actionSource(control, owner), recentInput(owner, control));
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
        _history.addCommand(action->getId(), tr("%1 changed").arg(action->text()), actionSource(action, plugin), recentInput(plugin));
}

} // namespace history
