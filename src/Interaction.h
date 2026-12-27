#pragma once

#include <QElapsedTimer>
#include <QMap>
#include <QPointer>
#include <QWheelEvent>

namespace history {

using NamedIds = QMap<QString, QString>; // stable ID -> label at the time of the event

// Only retain the context of a gesture, never key contents or pointer positions.
struct Interaction
{
    enum class Kind { Other, Wheel, Drag, Drop };
    quint64 sequence = 0;
    QString plugin;
    QString controlId;
    Kind kind = Kind::Other;
    QString dropTarget, datasets;
    QString pluginId;
    bool isView = false;
    NamedIds dropped;
    QString selectionDatasetId;

    static constexpr int settleMs = 400;
};

// Track the receiving widget as well as the control. Canvas gestures often
// have no action ID at all. The owner is the actual instance, not its name.
class GestureTracker
{
public:
    bool accepts(QObject* receiver, const QEvent* event) const
    {
        // Qt dispatches the same native input to a window before its widget.
        // The intermediate window must not interrupt a wheel burst or drag.
        if (!receiver->isWidgetType() && event->type() != QEvent::Shortcut)
            return false;
        switch (event->type()) {
            case QEvent::MouseMove:
                return _pressed && static_cast<const QMouseEvent*>(event)->buttons() != Qt::NoButton;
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
                return true;
            default:
                return false;
        }
    }

    Interaction& advance(QObject* receiver, const QEvent* event, QObject* owner,
                         const QString& plugin, const QString& id, bool trigger)
    {
        const auto type = event->type();
        const bool sameOwner = _owner == owner && _sinceInput.isValid();
        const bool recent = sameOwner && _sinceInput.elapsed() < Interaction::settleMs && id == _input.controlId;
        const bool sameDrag = sameOwner && _pressed && (type == QEvent::MouseMove || type == QEvent::MouseButtonRelease);
        const auto* wheel = type == QEvent::Wheel ? static_cast<const QWheelEvent*>(event) : nullptr;
        const bool sameWheel = wheel && recent && _input.kind == Interaction::Kind::Wheel &&
                               wheel->phase() != Qt::ScrollBegin && _wheelTarget == receiver &&
                               _wheelModifiers == wheel->modifiers();
        const bool sameKey = (type == QEvent::KeyPress || type == QEvent::KeyRelease) && recent &&
                             _input.kind == Interaction::Kind::Other && !id.isEmpty() && !trigger;
        if (!sameWheel && !sameKey && !sameDrag)
            _input = Interaction{ _input.sequence + 1, plugin, id };

        _pressed = type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick ||
                   (sameDrag && type == QEvent::MouseMove);
        if (wheel) {
            _input.kind = Interaction::Kind::Wheel;
            _wheelTarget = wheel->phase() == Qt::ScrollEnd ? nullptr : receiver;
            _wheelModifiers = wheel->modifiers();
        } else if (sameDrag && type == QEvent::MouseMove) {
            _input.kind = Interaction::Kind::Drag;
        }
        _owner = owner;
        _sinceInput.start();
        return _input;
    }

    void reset()
    {
        _sinceInput.invalidate();
        _pressed = false;
        _owner.clear();
    }

    const Interaction& input() const { return _input; }
    QObject* owner() const { return _owner.data(); }
    bool recent() const
    {
        return _sinceInput.isValid() && (_input.kind == Interaction::Kind::Drop || _sinceInput.elapsed() <= 250);
    }

private:
    Interaction _input;
    QElapsedTimer _sinceInput;
    QPointer<QObject> _owner, _wheelTarget;
    Qt::KeyboardModifiers _wheelModifiers = Qt::NoModifier;
    bool _pressed = false;
};

} // namespace history
