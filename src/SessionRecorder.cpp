#include "SessionRecorder.h"
#include "HistoryPlugin.h"

#include <AbstractActionsManager.h>
#include <AbstractDataManager.h>
#include <AbstractPluginManager.h>
#include <AbstractProjectManager.h>
#include <AnalysisPlugin.h>
#include <ClusterData/ClusterData.h>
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
#include <actions/StringAction.h>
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

#include <utility>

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

NamedIds datasetRef(const mv::Dataset<>& dataset)
{
    if (!dataset.isValid())
        return {};
    return {{ dataset->getId(), dataset->getGuiName() }};
}

// Derived datasets can share the same selection even with different IDs.
QString selectionId(mv::DatasetImpl* dataset)
{
    const auto selection = dataset->getSelection();
    return selection.isValid() ? selection->getId() : dataset->getId();
}

std::optional<ClusterSelection> selectedClusters(mv::DatasetImpl* dataset)
{
    auto* clusters = dynamic_cast<Clusters*>(dataset);
    if (!clusters || clusters->isAboutToBeRemoved() || !clusters->getSelection().isValid())
        return std::nullopt;

    return ClusterSelection::snapshot(std::as_const(*clusters).getClusters(), clusters->getSelectionIndices());
}

WidgetAction* publicControl(WidgetAction* action)
{
    // Composite actions may link the wrapper, its individual controls, or both.
    for (auto* step = action; step; step = step->getParent())
        if (auto* shared = step->getPublicAction())
            return shared;
    return nullptr;
}

Context contextOf(Plugin* plugin, WidgetAction* action = nullptr)
{
    Context context{ plugin->getId(), plugin->getGuiName(), plugin->getType() == Type::VIEW };
    // Only the view lifecycle belongs to Views. Ordinary settings and
    // commands keep the Other default unless a standard control identifies them.
    if (context.isView && !action)
        context.activity = Activity::Views;
    else if (auto* analysis = dynamic_cast<mv::plugin::AnalysisPlugin*>(plugin)) {
        context.activity = Activity::Analysis;
        for (const auto& input : analysis->getInputDatasets())
            context.datasets.insert(datasetRef(input));
        for (const auto& output : analysis->getOutputDatasets())
            context.datasets.insert(datasetRef(output));
    } else if (!action && (plugin->getType() == Type::LOADER || plugin->getType() == Type::WRITER ||
                           plugin->getType() == Type::TRANSFORMATION))
        context.activity = Activity::Datasets;

    if (auto* shared = publicControl(action))
        context.publicActionId = shared->getId();
    for (auto* step = action; step; step = step->getParent()) {
        if (qobject_cast<NavigationAction*>(step)) {
            context.activity = Activity::Navigation;
            break;
        }
        if (qobject_cast<PixelSelectionAction*>(step)) {
            context.activity = Activity::Selection;
            break;
        }
    }
    return context;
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
    if (!_gestures.recent() || !_gestures.owner())
        return {};
    if (_attached.contains(origin) && (!owner || owner == origin))
        return _gestures.input();

    // A linked control can notify us before the initiating control. Match
    // the actual public action, never a label, value or nearby timestamp.
    auto* shared = publicControl(control);
    if (!shared)
        return {};
    if (_sharedControl) {
        for (auto* step = shared; step; step = step->getParent())
            if (step == _sharedControl)
                return _gestures.input();
    } else if (_attached.contains(origin) && _gestures.input().controlId.isEmpty()) {
        // A wheel or drag on the canvas may manipulate a linked control.
        for (auto* peer : shared->getConnectedActions())
            if (_controls.contains(peer) && ownerOf(peer) == origin)
                return _gestures.input();
    }
    return {};
}

bool SessionRecorder::watchDatasetSelection(QWidget* receiver, QEvent* event)
{
    // The widget is hosted by a panel, but its action belongs to a dataset.
    // Follow the action hierarchy without subscribing to the panel's settings.
    for (auto* widget = receiver; widget; widget = widget->parentWidget()) {
        auto* editor = dynamic_cast<WidgetActionViewWidget*>(widget);
        if (!editor || !editor->getAction())
            continue;
        auto* action = editor->getAction();
        auto* dataset = dynamic_cast<mv::DatasetImpl*>(action);
        for (auto* parent = action->parent(); parent && !dataset; parent = parent->parent())
            dataset = dynamic_cast<mv::DatasetImpl*>(parent);
        if (!dataset || dataset->isAboutToBeRemoved())
            continue;

        const auto targets = DatasetSelectionTracker::targets(receiver, event, editor);
        if (targets.isEmpty())
            return false;

        QString panel = tr("Dataset properties");
        for (auto* plugin : mv::plugins().getPluginsByType(Type::VIEW)) {
            auto* view = dynamic_cast<mv::plugin::ViewPlugin*>(plugin);
            if (view && view->getWidget().isAncestorOf(receiver)) {
                panel = view->getKind();
                break;
            }
        }

        auto input = _gestures.advance(receiver, event, dataset, panel, action->getId(), true);
        input.selectionDatasetId = dataset->getId();
        _sharedControl.clear();

        // Core marks selections dirty synchronously, then broadcasts them on
        // a later poll. Exclude work already pending before this interaction.
        _datasetSelections.watch(targets, input, [this] {
            DatasetSelectionTracker::Pending dirty;
            if (!recording())
                return dirty;
            for (const auto& other : std::as_const(_datasets)) {
                if (other && other->needsSelectionUpdate() && !other->isAboutToBeRemoved())
                    dirty.insert(other->getId(), selectionId(other));
            }
            return dirty;
        }, [guard = QPointer<mv::DatasetImpl>(dataset)] { return selectedClusters(guard); });
        return true;
    }
    return false;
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
    _datasetSelections.stopWatching();
    Plugin* owner = nullptr;
    WidgetAction* control = nullptr;
    WidgetAction* shared = nullptr;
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
        // A public action can also be edited directly outside any view.
        if (candidate) {
            for (auto* peer : candidate->getConnectedActions())
                if (_controls.contains(peer)) {
                    shared = candidate;
                    break;
                }
            if (shared)
                break;
        }
        if ((owner = _views.value(object)))
            break;
    }

    if (_attached.contains(owner) && owner->getType() == Type::VIEW)
        _history.setActiveView(owner->getId(), owner->getGuiName());
    const bool active = recording();
    if (active && !shared && !_attached.contains(owner) && receiver->isWidgetType() &&
        watchDatasetSelection(static_cast<QWidget*>(receiver), event))
        return false;
    if (!active || (!shared && !_attached.contains(owner))) {
        // A paused drop can replace an assignment without observable effects.
        // Forget that view's inferred slots, keeping live picker bindings.
        if (type == QEvent::Drop && _history.isPaused() && _attached.contains(owner))
            _history.forgetDrops(owner->getId());
        _gestures.reset();
        return false;
    }

    auto& input = _gestures.advance(receiver, event, shared ? static_cast<QObject*>(shared) : owner,
                                   owner ? owner->getGuiName() : QString{},
                                   control ? control->getId() : shared ? shared->getId() : QString{},
                                   qobject_cast<TriggerAction*>(control));
    input.pluginId = owner ? owner->getId() : QString{};
    input.isView = owner && owner->getType() == Type::VIEW;
    _sharedControl = shared ? shared : publicControl(control);
    if (type != QEvent::Drop)
        return false;

    const auto* drop = static_cast<QDropEvent*>(event);
    const auto* data = dynamic_cast<const mv::DatasetsMimeData*>(drop->mimeData());
    if (!data)
        return false;
    QStringList names;
    for (const auto& dataset : data->getDatasetsRef()) {
        if (dataset.isValid()) {
            names << dataset->getGuiName();
            input.dropped.insert(datasetRef(dataset));
        }
    }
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
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* current) {
        if (_shuttingDown)
            return;
        // Keep the last ordinary view when focus moves to History or a menu.
        for (auto* widget = current; widget; widget = widget->parentWidget()) {
            if (auto* view = _views.value(widget)) {
                _history.setActiveView(view->getId(), view->getGuiName());
                break;
            }
        }
    });
    const auto resetInput = [this] {
        _gestures.reset();
        _sharedControl.clear();
        _datasetSelections.reset();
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
        _history.resetProject();
    });
    connect(&projects(), &AbstractProjectManager::projectOpened, this, [this] {
        _history.resetProject();
    });
    connect(&projects(), &AbstractProjectManager::projectImported, this, [this] {
        if (recording())
            _history.addEvent("file-import", tr("Project data imported"), tr("Current project"), {},
                              { {}, {}, false, Activity::Datasets });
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
        if (plugin->getType() == Type::VIEW)
            _history.forgetView(plugin->getId());
    });

    // DataManager emits once per addition. Some loaders also broadcast DatasetAdded
    // through EventManager, so subscribing to both would duplicate the same dataset.
    connect(&mv::data(), &AbstractDataManager::datasetAdded, this,
            [this](const Dataset<>& dataset, const Dataset<>& parent) {
        if (!dataset.isValid() || _shuttingDown)
            return;
        observeDataset(dataset.get());
        if (!recording())
            return;

        QStringList details{ tr("Type · %1").arg(dataset->getDataType().getTypeString()) };
        if (parent.isValid())
            details << tr("Parent · %1").arg(parent->getGuiName());
        Context context{ {}, {}, false, Activity::Datasets, datasetRef(dataset) };
        context.datasets.insert(datasetRef(parent));
        _history.addEvent("database", tr("Dataset added"), dataset->getGuiName(), details, context);
    });
    connect(&mv::data(), &AbstractDataManager::datasetAboutToBeRemoved, this, [this](const Dataset<>& dataset) {
        if (!dataset.isValid())
            return;
        if (recording())
            _history.addEvent("trash", tr("Dataset removed"), dataset->getGuiName(),
                              { tr("Type · %1").arg(dataset->getDataType().getTypeString()) },
                              { {}, {}, false, Activity::Datasets, datasetRef(dataset) });
        _history.forgetDataset(dataset->getId());
    });

    _selectionListener = std::make_unique<EventListener>();
    _selectionListener->addSupportedEventType(static_cast<std::uint32_t>(EventType::DatasetDataSelectionChanged));
    _selectionListener->registerDataEvent([this](DatasetEvent* event) {
        if (QThread::currentThread() != thread() || _shuttingDown || (!recording() && !_history.isPaused()))
            return;

        const auto dataset = event->getDataset();
        if (!dataset.isValid() || dataset->isAboutToBeRemoved())
            return;

        _datasetSelections.stopWatching();
        DatasetSelectionTracker::Match match;
        if (_datasetSelections.pending())
            match = _datasetSelections.matchFor(selectionId(dataset.get()), dataset->getId(),
                                                 [&] { return selectedClusters(dataset.get()); });
        if (!match.input.sequence)
            match.input = recentInput();
        _history.addSelection(dataset->getId(), dataset->getGuiName(), dataset->getDataType().getTypeString(),
                              dataset->getSelectionSize(), match.input, match.clusters);
    });

    for (auto* plugin : plugins().getPluginsByTypes())
        attach(plugin);

    // Include datasets already present when the factory starts. Reuse this
    // registry for selection snapshots without creating handles on every drag.
    for (const auto& dataset : mv::data().getAllDatasets())
        if (dataset.isValid() && !_datasets.contains(dataset.get()))
            observeDataset(dataset.get());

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
    if (auto* view = dynamic_cast<mv::plugin::ViewPlugin*>(plugin)) {
        _views.insert(&view->getWidget(), plugin);
        _history.nameView(view->getId(), view->getGuiName());
        connect(&view->getGuiNameAction(), &StringAction::stringChanged, this,
                [this, owner = QPointer<Plugin>(view)](const QString& name) {
            if (_attached.contains(owner))
                _history.nameView(owner->getId(), name);
        });
    }
    if (auto* analysis = dynamic_cast<mv::plugin::AnalysisPlugin*>(plugin)) {
        for (const auto& output : analysis->getOutputDatasets())
            if (output.isValid())
                observeDataset(output.get());
    }
    const auto controls = plugin->findChildren<WidgetAction*>();
    for (auto* action : controls)
        observe(action);
}

void SessionRecorder::observeDataset(mv::DatasetImpl* dataset)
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
        auto context = contextOf(analysis);
        context.datasets.insert(output->getId(), output->getGuiName());
        _history.beginRun(id, analysis->getKind(), output->getGuiName(), details, alreadyRunning, context);
    };

    if (task.isRunning() || task.isRunningIndeterminate())
        begin(true);
    if (_datasets.contains(dataset))
        return;
    _datasets.insert(dataset, dataset);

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
        _datasets.remove(dataset);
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
            _history.addEvent("eye-slash", tr("Closed view"), plugin->getGuiName(), {}, contextOf(plugin));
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
                          mv::plugin::getPluginTypeName(plugin->getType()), details, contextOf(plugin));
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
                if (control->isEnabled() || input.controlId == control->getId() || control->isConnected() ||
                    setting == Setting::Zoom || setting == Setting::Viewport)
                    _history.addChange(control->getId(), settingTitle(control), actionSource(control, owner),
                                       previous, current, input, contextOf(owner, control), setting);
            }
            previous = current;
        });
    };

    if (auto* picker = qobject_cast<DatasetPickerAction*>(action)) {
        const auto initial = datasetRef(picker->getCurrentDataset());
        if (plugin->getType() == Type::VIEW) {
            _history.bindPicker(plugin->getId(), picker->getId(), initial);
            connect(picker, &QObject::destroyed, this, [this, owner = QPointer<Plugin>(plugin), id = picker->getId()] {
                if (_attached.contains(owner))
                    _history.bindPicker(owner->getId(), id, {});
            });
        }
        connect(picker, &DatasetPickerAction::currentDatasetChanged, this,
                [this, owner = QPointer<Plugin>(plugin), control = QPointer<WidgetAction>(picker),
                 previous = initial](const mv::Dataset<>& dataset) mutable {
            if (!control || !_attached.contains(owner))
                return;
            const auto next = datasetRef(dataset);
            if (recording() && previous.keys() != next.keys()) {
                auto context = contextOf(owner, control);
                context.datasets.insert(previous);
                context.datasets.insert(next);
                _history.addChange(control->getId(), settingTitle(control), actionSource(control, owner),
                                   previous.isEmpty() ? tr("None") : previous.first(), datasetLabel(dataset),
                                   recentInput(owner, control), context, Setting::Dataset,
                                   previous.isEmpty() ? QString{} : previous.firstKey(), dataset.getDatasetId());
            }
            if (owner->getType() == Type::VIEW)
                _history.bindPicker(owner->getId(), control->getId(), next);
            previous = next;
        });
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
            _history.addCommand(control->getId(), title, actionSource(control, owner), recentInput(owner, control),
                                contextOf(owner, control));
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
        _history.addCommand(action->getId(), tr("%1 changed").arg(action->text()), actionSource(action, plugin),
                            recentInput(plugin, action), contextOf(plugin, action));
}

} // namespace history
