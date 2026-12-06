#pragma once

#include <string>
#include <vector>

#include "session.h"

struct CodexUiResult {
  bool ok = false;
  std::wstring message;
};

bool codexUiSubmit(const PendingRequest& request, const std::vector<QuestionAnswer>& answers,
                   CodexUiResult& result);
bool codexUiPlanAction(const PendingPlan& plan, const std::string& revision,
                       bool implement, CodexUiResult& result);

std::string codexUiDump();
