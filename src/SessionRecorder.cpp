#include "SessionRecorder.h"
#include "HistoryPlugin.h"

#include <AbstractActionsManager.h>
#include <AbstractDataManager.h>
#include <AbstractPluginManager.h>
#include <AbstractProjectManager.h>
#include <AnalysisPlugin.h>
#include <CoreInterface.h>
#include <DatasetTask.h>
#include <DatasetsMimeData.h>
#include <Set.h>
#include <ViewPlugin.h>
#include <actions/DatasetPickerAction.h>
#include <actions/DecimalAction.h>
#include <actions/IntegralAction.h>
#include <actions/NavigationAction.h>
#include <actions/OptionAction.h>
#include <actions/OptionsAction.h>
#include <actions/PixelSelectionAction.h>
#include <actions/ToggleAction.h>
#include <actions/TriggerAction.h>
#include <actions/WidgetActionViewWidget.h>
#include <event/Event.h>
#include <widgets/DropWidget.h>

#include <QAbstractItemView>
#include <QApplication>
#include <QCompleter>
#include <QDropEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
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

Setting settingOf(WidgetAction* action)
{
    if (qobject_cast<DatasetPickerAction*>(action))
        return Setting::Dataset;
    if (qobject_cast<OptionAction*>(action) || qobject_cast<OptionsAction*>(action))
        return Setting::Choice;
    if (qobject_cast<PixelSelectionAction*>(action->parent()) && qobject_cast<DecimalAction*>(action))
        return Setting::Tool;

    // A single navigation gesture updates several coordinates and a scale.
    // Identify these by the shared action objects, even if a view renames them.
    for (auto* child = action; child; child = child->getParent()) {
        if (auto* nav = child->getParent<NavigationAction>()) {
            if (child == &nav->getZoomPercentageAction())
                return Setting::Zoom;
            if (child == &nav->getZoomCenterAction() || child == &nav->getZoomRectangleAction() ||
                child == &nav->getZoomFactorAction())
                return Setting::Viewport;
            break;
        }
    }
    return Setting::Parameter;
}

QString settingTitle(WidgetAction* action)
{
    // The dimension picker wraps an OptionAction. Use the wrapper's own
    // label (e.g. X or Y) without linking to a data plugin.
    if (auto* parent = action->getParent(); parent && qobject_cast<OptionAction*>(action) &&
        parent->metaObject()->indexOfSignal("currentDimensionNameChanged(QString)") >= 0) {
        const auto label = parent->text().simplified();
        if (!label.isEmpty()) {
            if (!label.contains("dimension", Qt::CaseInsensitive))
                return QObject::tr("%1 dimension").arg(label);
            if (const auto* group = parent->getParent(); group && !group->text().isEmpty())
                return QObject::tr("%1 · %2").arg(group->text().simplified(), label);
            return label;
        }
    }
    return action->text().simplified();
}

QString dropTarget(QObject* receiver, const QPoint& position)
{
    // Core's DropWidget filters drops on its parent, then destroys the regions.
    // Hit-test only during dispatch. A custom region need not provide a title.
    for (auto* object : receiver->children()) {
        auto* overlay = dynamic_cast<DropWidget*>(object);
        if (!overlay)
            continue;
        for (auto* child : overlay->children()) {
            auto* region = dynamic_cast<DropWidget::DropRegionContainerWidget*>(child);
            if (!region || !region->geometry().contains(position))
                continue;
            const auto* widget = region->getDropRegion()->getWidget();
            if (!widget || widget->objectName() != "StandardWidget")
                continue;
            // The standard presentation has an icon, title and description.
            const auto labels = widget->findChildren<QLabel*>(QString(), Qt::FindDirectChildrenOnly);
            if (labels.size() == 3)
                return labels.at(1)->text().simplified();
        }
    }
    return {};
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
    auto* origin = dynamic_cast<Plugin*>(_gestures.owner());
    if (!_gestures.recent() || !_attached.contains(origin))
        return {};
    // Two views may have private actions linked to the same public parameter.
    if (owner && owner != origin &&
        (!control || !_sharedControl || control->getPublicAction() != _sharedControl.data()))
        return {};
    return _gestures.input();
}

bool SessionRecorder::eventFilter(QObject* receiver, QEvent* event)
{
    // Qt can forward a native drop or shortcut as a non-spontaneous event.
    // Never consume an event or retain typed text, key values or positions.
    const auto type = event->type();
    if (_shuttingDown || (!event->spontaneous() && type != QEvent::Drop && type != QEvent::Shortcut))
        return false;

    if (!_gestures.accepts(receiver, event))
        return false;
    if (!recording()) {
        _gestures.reset();
        return false;
    }

    Plugin* owner = nullptr;
    WidgetAction* control = nullptr;
    auto* origin = receiver;
    // A search completion popup lives outside its picker in the QObject tree.
    if (auto* popup = QApplication::activePopupWidget(); popup && receiver->isWidgetType() &&
        static_cast<QWidget*>(receiver)->window() == popup) {
        auto* edit = qobject_cast<QLineEdit*>(QApplication::focusWidget());
        if (edit && edit->completer() && edit->completer()->popup() == popup)
            origin = edit;
    }
    for (auto* object = origin; object; object = object->parent()) {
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

    if (!_attached.contains(owner)) {
        _gestures.reset();
        return false;
    }

    auto& input = _gestures.advance(receiver, event, owner, owner->getGuiName(),
                                   control ? control->getId() : QString{}, qobject_cast<TriggerAction*>(control));
    _sharedControl = control ? control->getPublicAction() : nullptr;
    if (type != QEvent::Drop)
        return false;

    const auto* drop = static_cast<QDropEvent*>(event);
    const auto* data = dynamic_cast<const mv::DatasetsMimeData*>(drop->mimeData());
    if (!data)
        return false;
    QStringList names;
    for (const auto& dataset : data->getDatasetsRef())
        if (dataset.isValid())
            names << dataset->getGuiName();
    if (names.isEmpty())
        return false;

    input.kind = Interaction::Kind::Drop;
    input.datasets = optionsLabel(names);
    input.dropTarget = dropTarget(receiver, drop->position().toPoint());
    if (input.dropTarget.isEmpty() && control)
        input.dropTarget = settingTitle(control);
    // Large synchronous loads can take seconds. Expire the hint through the
    // event loop. A drop alone creates no entry without observable effects.
    QTimer::singleShot(250, this, [this, sequence = input.sequence] {
        if (_gestures.input().sequence == sequence)
            _gestures.reset();
    });
    return false;
}

void SessionRecorder::start()
{
    using namespace mv;

    qApp->installEventFilter(this);
    const auto resetInput = [this] {
        _gestures.reset();
        _sharedControl.clear();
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
        if (!dataset.isValid())
            return;
        _history.forgetSelection(dataset->getId());
        if (recording())
            _history.addEvent("trash", tr("Dataset removed"), dataset->getGuiName(),
                              { tr("Type · %1").arg(dataset->getDataType().getTypeString()) });
    });

    _selectionListener = std::make_unique<EventListener>();
    _selectionListener->addSupportedEventType(static_cast<std::uint32_t>(EventType::DatasetDataSelectionChanged));
    _selectionListener->registerDataEvent([this](DatasetEvent* event) {
        if (QThread::currentThread() != thread() || _shuttingDown || (!recording() && !_history.isPaused()))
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
        if (added)
            _history.openView(plugin->getId(), plugin->getGuiName());
        else
            _history.addEvent("eye-slash", tr("Closed view"), plugin->getGuiName());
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
                 setting = settingOf(action), format, previous = format(initial)](const auto& value) mutable {
            if (!control || !_attached.contains(owner))
                return;
            const QString current = format(value);
            if (recording() && current != previous) {
                const auto input = recentInput(owner, control);
                if (control->isEnabled() || input.controlId == control->getId() || setting == Setting::Dataset ||
                    setting == Setting::Zoom || setting == Setting::Viewport)
                    _history.addChange(control->getId(), settingTitle(control), actionSource(control, owner),
                                       previous, current, input, owner->getId(), setting);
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
