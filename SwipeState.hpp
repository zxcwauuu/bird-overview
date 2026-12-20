#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

namespace ScrollOverview::Swipe {

struct SSwipeState {
    bool isSwiping                 = false;
    bool createdByGesture          = false;
    bool wasClosing                = false;
    bool swipeClosing              = false;
    bool cancelPendingCloseRemoval = false;
};

enum class ESwipeEndAction {
    CommitClose,
    AnimateOpen,
};

enum class ESwipeCancelAction {
    None,
    DismissTransient,
    RestoreOpen,
    RestoreClosing,
};

inline SSwipeState beginSwipeTransition(bool createdByGesture, bool wasClosing) noexcept {
    return SSwipeState{
        .isSwiping                 = true,
        .createdByGesture          = createdByGesture,
        .wasClosing                = wasClosing,
        .swipeClosing              = !createdByGesture && !wasClosing,
        .cancelPendingCloseRemoval = !createdByGesture && wasClosing,
    };
}

inline std::optional<float> computeSwipeScale(double delta, int gestureDistance, float targetScale, bool swipeClosing,
                                              bool closeApplied = false) noexcept {
    if (closeApplied || gestureDistance <= 0 || !std::isfinite(delta))
        return std::nullopt;

    double perc = std::clamp(delta / static_cast<double>(gestureDistance), 0.0, 1.0);
    if (swipeClosing)
        perc = 1.0 - perc;

    return (targetScale - 1.F) * static_cast<float>(perc) + 1.F;
}

inline ESwipeEndAction finishSwipeTransition(const std::optional<SSwipeState>& state, bool closingFallback) noexcept {
    const bool swipeClosing = state ? state->swipeClosing : closingFallback;
    return swipeClosing ? ESwipeEndAction::CommitClose : ESwipeEndAction::AnimateOpen;
}

inline ESwipeCancelAction cancelSwipeTransition(const std::optional<SSwipeState>& state) noexcept {
    if (!state)
        return ESwipeCancelAction::None;
    if (state->createdByGesture)
        return ESwipeCancelAction::DismissTransient;
    if (state->wasClosing)
        return ESwipeCancelAction::RestoreClosing;
    return ESwipeCancelAction::RestoreOpen;
}

inline bool shouldScheduleImmediateCloseRemoval(bool scaleIsBeingAnimated, bool dragCancelledAwaitingRelease) noexcept {
    return !scaleIsBeingAnimated && !dragCancelledAwaitingRelease;
}

} // namespace ScrollOverview::Swipe
