#pragma once

#include <windows.h>
#include <algorithm>
#include <array>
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
      if (m.completedAt < since ||
          (m.status != SessionStatus::Failed && m.status != SessionStatus::Done))
        continue;
      important |= seen_
                       .insert({m.threadId, std::to_string(int(m.status)) + ":" +
                                                std::to_string(m.completedAt)})
                       .second;
    }
    for (const auto& p : view.plans)
      if (p.completedAt >= since) important |= seen_.insert({p.threadId, "p:" + p.planId}).second;
    return important;
  }

 private:
  std::set<std::pair<std::string, std::string>> seen_;
};

inline POINT placeCard(RECT area, RECT pet, POINT head, LONG width, LONG height, LONG gap,
                       int& side) {
  const LONG mid = (head.y + pet.bottom) / 2 - height / 2;
  const std::array<POINT, 4> options{{{head.x - width / 2, head.y - height - gap},
                                      {pet.right + gap, mid},
                                      {pet.left - width - gap, mid},
                                      {head.x - width / 2, pet.bottom + gap}}};
  auto fits = [&](int i, LONG extra) {
    const auto p = options[i];
    return i == 0   ? p.y >= area.top + extra
           : i == 1 ? p.x + width <= area.right - extra
           : i == 2 ? p.x >= area.left + extra
                    : p.y + height <= area.bottom - extra;
  };
  int best = 0;
  if (!fits(0, 0)) {
    best = (area.right - pet.right >= pet.left - area.left) ? 1 : 2;
    if (!fits(best, 0)) best = fits(3, 0) ? 3 : 0;
  }
  if (side >= 0 && fits(side, 0) && !fits(best, gap / 2)) best = side;
  side = best;
  auto p = options[best];
  p.x = std::clamp(p.x, area.left, std::max(area.left, area.right - width));
  p.y = std::clamp(p.y, area.top, std::max(area.top, area.bottom - height));
  return p;
}
