#pragma once

// Three-state controls (#5262 M3a). Controls are never shown or hidden per
// radio; each is unavailable (radio lacks it: dimmed, with a reason), inactive
// (supported, not engaged: greyed) or active. Hiding happens only per applet.
// See docs/style/theme-style-guide.md §"Three-state controls".
// Registration applies state immediately, so widgets built after
// capabilitiesChanged are correct from birth, and each control declares its
// predicate once. UI state is never the safety mechanism: TX refusal and
// rollback stay in the model.

#include "core/backends/RadioCapabilities.h"

#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>
#include <QWidget>

#include <functional>

class QAction;

namespace AetherSDR {

class RadioModel;

// What a control is currently saying about itself.
enum class ControlAvailability {
    Unavailable,   // the radio cannot do this — dimmed, reason required
    Inactive,      // the radio can, but it is not engaged — greyed
    Active,        // engaged — normal
};

class ControlAvailabilityRegistry : public QObject {
    Q_OBJECT
public:
    // Answers "can THIS radio do it?" from the capability payload. Takes the
    // payload rather than re-polling: this runs as an event consumer, and the
    // one consumption rule is that event consumers use what the signal carried
    // (#5262 M1). Action-time guards re-poll; this is not one.
    using AvailabilityPredicate =
        std::function<bool(bool connected, const RadioCapabilities& caps)>;
    using RestrictionReason = std::function<QString(const RadioCapabilities&)>;
    // Optional: "is it engaged right now?". Absent means the control has no
    // engaged state and renders Inactive whenever it is available.
    using EngagedPredicate = std::function<bool()>;

    explicit ControlAvailabilityRegistry(RadioModel& model, QObject* parent = nullptr);
    ~ControlAvailabilityRegistry() override;

    // Gate an existing control without taking over its available presentation.
    // Optional capability records use this so legacy controls retain their own
    // checked styling, tooltips and accessibility descriptions.
    void registerRestriction(QWidget* widget, QString reason,
                             AvailabilityPredicate available, RestrictionReason reasonFor = {});

    // Register a widget. `reason` is REQUIRED: while unavailable it replaces the
    // tooltip and accessibleDescription, because a dimmed control with no reason
    // is the defect this milestone closes (#4896). The widget's own texts are
    // restored once it is available again. Applied immediately, so a widget
    // built after connect is correct without a second push.
    // Pass availableWhenDisconnected=false for controls requiring a live
    // receiver; existing controls retain their permissive disconnected state.
    void registerWidget(QWidget* widget,
                        QString reason,
                        AvailabilityPredicate available,
                        EngagedPredicate engaged = {},
                        bool availableWhenDisconnected = true);

    // Same contract for a menu entry or toolbar action.
    void registerAction(QAction* action,
                        QString reason,
                        AvailabilityPredicate available,
                        EngagedPredicate engaged = {});

    // Re-evaluate the engaged half for everything. Availability follows
    // capabilitiesChanged on its own; engagement is driven by whatever the
    // control reflects, so its owner says when that moved.
    void refreshEngaged();
    void refreshWithCapabilities(const RadioCapabilities& caps);

    [[nodiscard]] int registrationCount() const { return m_entries.size(); }
    // The state a registered widget currently renders. For tests and the
    // automation bridge; returns Unavailable for anything unregistered.
    [[nodiscard]] ControlAvailability stateOf(const QWidget* widget) const;
    [[nodiscard]] ControlAvailability stateOf(const QAction* action) const;

private:
    struct Entry {
        QPointer<QWidget> widget;
        QPointer<QAction> action;
        QString reason;
        AvailabilityPredicate available;
        EngagedPredicate engaged;
        ControlAvailability state{ControlAvailability::Unavailable};
        bool availableWhenDisconnected = true;
        RestrictionReason reasonFor;
        bool restrictionOnly = false;
        bool restricted = false;
        bool previouslyEnabled = true;
        QString previousToolTip;
        QString previousDescription;
    };

    void applyAll(bool connected, const RadioCapabilities& caps);
    void applyOne(Entry& entry, bool connected, const RadioCapabilities& caps);
    void pruneDead();
    void restoreRestriction(Entry& entry);

    RadioModel& m_model;
    QVector<Entry> m_entries;
};

}  // namespace AetherSDR
