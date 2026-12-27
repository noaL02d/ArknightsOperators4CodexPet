#pragma once

#include <windows.h>
#include <cmath>
#include <set>
#include "session.h"

// Events are independent of changes to SQLite read receipts or session titles.
class NotificationController {
 public:
  bool update(const SessionView& view, int64_t since) {
    bool important = false;
    for (const auto& p : view.pending)
      important |= seen_.insert({p.threadId, "q:" + p.callId}).second;
    for (const auto& m : view.visible) {
      if (!m.noticeId.empty())
        important |= seen_.insert({m.threadId, "notice:" + m.noticeId}).second;
      if (m.completedAt < since ||
          (m.status != SessionStatus::Failed && m.status != SessionStatus::Done))
        continue;
      important |= seen_
                       .insert({m.threadId, std::to_string(int(m.status)) + ":" +
                                                (m.turnId.empty() ? std::to_string(m.completedAt)
                                                                  : m.turnId)})
                       .second;
    }
    for (const auto& p : view.plans)
      if (p.completedAt >= since) important |= seen_.insert({p.threadId, "p:" + p.planId}).second;
    return important;
  }

 private:
  std::set<std::pair<std::string, std::string>> seen_;
};

// Keep the bottom center anchored even when the popup crosses a monitor edge.
inline POINT placeCard(POINT anchor, LONG width, LONG height, float dpiScale) {
  const LONG gap = std::lround(12 * dpiScale);
  return {anchor.x - width / 2, anchor.y - height - gap};
}
