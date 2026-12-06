#include "session.h"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>

#include "image.h"
#include "json.h"

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxThreads = 12;
constexpr int64_t kIndexIntervalMs = 1500;
constexpr int64_t kScanIntervalMs = 5000;
constexpr int64_t kReceiptsIntervalMs = 2000;

const std::regex kUuid(
    "[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}",
    std::regex::icase);

std::string lowerAscii(std::string text) {
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return text;
}

int64_t parseIso(const std::string& text) {
  int year = 0;
  int month = 0;
  int day = 0;
  int hour = 0;
  int minute = 0;
  int second = 0;
  if (sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) != 6) {
    return 0;
  }
  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_sec = second;
  return static_cast<int64_t>(_mkgmtime64(&tm)) * 1000;
}

std::string readSlice(const std::string& path, uint64_t offset) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return std::string();
  file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
  std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  return text;
}

}  // namespace

int64_t nowUnixMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

std::string codexHomePath() {
  const char* env = std::getenv("CODEX_HOME");
  if (env && *env) return std::string(env);
  const char* profile = std::getenv("USERPROFILE");
  if (!profile || !*profile) return ".";
  return std::string(profile) + "\\.codex";
}

void SessionMonitor::applyLine(Runtime& runtime, const std::string& line) {
  mini::Json root;
  if (!mini::parseJson(line, root)) return;
  const mini::Json* type = root.find("type");
  if (!type) return;
  int64_t timestamp = 0;
  if (const mini::Json* ts = root.find("timestamp")) timestamp = parseIso(ts->asText());
  if (timestamp > runtime.updatedAt) runtime.updatedAt = timestamp;

  const mini::Json* payload = root.find("payload");
  if (!payload) return;

  auto clearPending = [&] {
    runtime.pendingCallId.clear();
    runtime.pendingTurnId.clear();
    runtime.pendingAt = 0;
    runtime.pendingQuestions.clear();
    if (runtime.status == SessionStatus::Waiting) runtime.status = SessionStatus::Running;
  };

  auto parseRequest = [&](const mini::Json& item) -> bool {
    const mini::Json* name = item.find("name");
    if (!name || name->asText() != "request_user_input") return false;
    const mini::Json* arguments = item.find("arguments");
    if (!arguments) return false;
    mini::Json parsed;
    const mini::Json* rootArgs = arguments;
    if (arguments->type == mini::Json::Type::String) {
      if (!mini::parseJson(arguments->text, parsed)) return false;
      rootArgs = &parsed;
    }
    const mini::Json* questions = rootArgs->find("questions");
    if (!questions || questions->type != mini::Json::Type::Array || questions->items.empty()) {
      return false;
    }

    std::vector<PendingQuestion> result;
    for (size_t i = 0; i < questions->items.size(); ++i) {
      const mini::Json& source = questions->items[i];
      if (source.type != mini::Json::Type::Object) continue;
      const mini::Json* question = source.find("question");
      if (!question || question->asText().empty()) continue;
      PendingQuestion entry;
      if (const mini::Json* id = source.find("id")) entry.id = id->asText(std::to_string(i));
      if (entry.id.empty()) entry.id = std::to_string(i);
      if (const mini::Json* header = source.find("header")) entry.header = header->asText();
      entry.question = question->asText();
      if (const mini::Json* other = source.find("isOther")) {
        entry.isOther = other->asBool(true);
      } else if (const mini::Json* other = source.find("is_other")) {
        entry.isOther = other->asBool(true);
      }
      if (const mini::Json* options = source.find("options")) {
        if (options->type == mini::Json::Type::Array) {
          for (const mini::Json& option : options->items) {
            if (option.type != mini::Json::Type::Object) continue;
            const mini::Json* label = option.find("label");
            if (!label || label->asText().empty()) continue;
            PendingQuestionOption parsedOption;
            parsedOption.label = label->asText();
            if (const mini::Json* description = option.find("description")) {
              parsedOption.description = description->asText();
            }
            entry.options.push_back(std::move(parsedOption));
          }
        }
      }
      result.push_back(std::move(entry));
    }
    if (result.empty()) return false;

    std::string callId;
    if (const mini::Json* id = item.find("call_id")) callId = id->asText();
    if (callId.empty()) {
      if (const mini::Json* id = item.find("id")) callId = id->asText();
    }
    if (callId.empty()) callId = "pending";
    runtime.pendingCallId = std::move(callId);
    runtime.pendingTurnId.clear();
    if (const mini::Json* turn = item.find("turn_id")) runtime.pendingTurnId = turn->asText();
    runtime.pendingAt = timestamp ? timestamp : nowUnixMs();
    runtime.pendingQuestions = std::move(result);
    runtime.status = SessionStatus::Waiting;
    return true;
  };

  if (type->asText() == "response_item") {
    const mini::Json* itemType = payload->find("type");
    if (!itemType) return;
    const std::string itemTypeName = lowerAscii(itemType->asText());
    if (itemTypeName == "function_call" || itemTypeName == "custom_tool_call") {
      parseRequest(*payload);
    } else if (itemTypeName == "function_call_output" ||
               itemTypeName == "custom_tool_call_output") {
      const mini::Json* id = payload->find("call_id");
      if (id && !runtime.pendingCallId.empty() && id->asText() == runtime.pendingCallId) {
        clearPending();
      }
    }
    return;
  }

  if (type->asText() != "event_msg") return;
  const mini::Json* eventType = payload->find("type");
  if (!eventType) return;
  const std::string& name = eventType->text;
  if (name == "task_started") {
    clearPending();
    runtime.planId.clear();
    runtime.planText.clear();
    runtime.status = SessionStatus::Running;
    runtime.startedAt = timestamp;
  } else if (name == "task_complete") {
    clearPending();
    runtime.status = SessionStatus::Done;
    runtime.completedAt = timestamp;
    if (!runtime.startedAt) runtime.startedAt = timestamp;
  } else if (name == "turn_aborted") {
    clearPending();
    runtime.planId.clear();
    runtime.planText.clear();
    runtime.status = SessionStatus::Aborted;
    runtime.completedAt = timestamp;
  } else if (name == "error") {
    clearPending();
    runtime.planId.clear();
    runtime.planText.clear();
    runtime.status = SessionStatus::Failed;
    runtime.completedAt = timestamp;
  } else if (name == "item_completed") {
    const mini::Json* item = payload->find("item");
    if (!item || item->type != mini::Json::Type::Object) return;
    const mini::Json* itemType = item->find("type");
    if (!itemType) return;
    const std::string itemTypeName = lowerAscii(itemType->asText());
    if (itemTypeName == "plan") {
      const mini::Json* id = item->find("id");
      const mini::Json* text = item->find("text");
      if (id && text && !id->asText().empty() && !text->asText().empty()) {
        runtime.planId = id->asText();
        runtime.planText = text->asText();
      }
    }
    if (itemTypeName == "functioncall" || itemTypeName == "customtoolcall" ||
        itemTypeName == "function_call" || itemTypeName == "custom_tool_call") {
      parseRequest(*item);
    }
  }
}

void SessionMonitor::tailRuntime(const std::string& id, Runtime& runtime) {
  std::error_code error;
  auto size = fs::file_size(runtime.path, error);
  if (error) return;
  if (static_cast<uint64_t>(size) < runtime.offset) {
    runtime.offset = 0;
    runtime.remainder.clear();
  }
  if (static_cast<uint64_t>(size) == runtime.offset) return;
  std::string chunk = readSlice(runtime.path, runtime.offset);
  runtime.offset = static_cast<uint64_t>(size);
  std::string text = runtime.remainder + chunk;
  size_t start = 0;
  while (true) {
    size_t newline = text.find('\n', start);
    if (newline == std::string::npos) break;
    std::string line = text.substr(start, newline - start);
    start = newline + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (!line.empty()) applyLine(runtime, line);
  }
  runtime.remainder = text.substr(start);
  if (runtime.remainder.size() > (1u << 20)) runtime.remainder.clear();
  (void)id;
}

void SessionMonitor::scanRollouts(int64_t nowMs) {
  if (nowMs - scanAt_ < kScanIntervalMs) return;
  scanAt_ = nowMs;
  std::map<std::string, std::string> map;
  std::set<std::string> subs;
  std::string root = codexHomePath() + "\\sessions";
  std::error_code error;
  if (!fs::exists(root, error)) return;
  for (int daysAgo = 0; daysAgo < 3; ++daysAgo) {
    std::time_t day = std::time(nullptr) - static_cast<std::time_t>(daysAgo) * 86400;
    std::tm local{};
    localtime_s(&local, &day);
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "%04d\\%02d\\%02d", local.tm_year + 1900, local.tm_mon + 1,
             local.tm_mday);
    fs::path dir = fs::path(root) / buffer;
    if (!fs::exists(dir, error)) continue;
    for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, error), end;
         it != end; it.increment(error)) {
      if (error) break;
      if (!it->is_regular_file()) continue;
      const std::string name = it->path().filename().string();
      if (name.size() < 6 || name.compare(name.size() - 6, 6, ".jsonl") != 0) continue;
      std::vector<std::string> ids;
      for (std::sregex_iterator found(name.begin(), name.end(), kUuid), last; found != last;
           ++found) {
        ids.push_back(found->str());
      }
      if (ids.empty()) continue;
      bool isSub = name.find('_') != std::string::npos;
      for (const std::string& id : ids) map[id] = it->path().string();
      if (isSub) {
        for (size_t i = 1; i < ids.size(); ++i) subs.insert(ids[i]);
      }
    }
  }
  rolloutById_ = std::move(map);
  subagentIds_ = std::move(subs);
}

void SessionMonitor::refreshIndex(int64_t nowMs) {
  if (nowMs - indexAt_ < kIndexIntervalMs) return;
  indexAt_ = nowMs;
  std::string text;
  if (!readFileText(widen(codexHomePath() + "\\session_index.jsonl"), text)) return;
  std::map<std::string, std::pair<std::string, int64_t>> byId;
  size_t start = 0;
  while (start < text.size()) {
    size_t newline = text.find('\n', start);
    if (newline == std::string::npos) newline = text.size();
    std::string line = text.substr(start, newline - start);
    start = newline + 1;
    if (line.empty()) continue;
    mini::Json entry;
    if (!mini::parseJson(line, entry)) continue;
    const mini::Json* id = entry.find("id");
    if (!id || id->type != mini::Json::Type::String) continue;
    const mini::Json* name = entry.find("thread_name");
    const mini::Json* updated = entry.find("updated_at");
    int64_t when = updated ? parseIso(updated->asText()) : 0;
    std::string idText = id->text;
    auto existing = byId.find(idText);
    if (existing == byId.end() || existing->second.second < when) {
      byId[idText] = {name ? name->asText(idText) : idText, when};
    }
  }
  std::vector<std::pair<std::string, std::string>> recent;
  for (const auto& item : byId) {
    if (subagentIds_.count(item.first)) continue;
    recent.emplace_back(item.first, item.second.first);
  }
  std::sort(recent.begin(), recent.end(), [&](const auto& a, const auto& b) {
    return byId[a.first].second > byId[b.first].second;
  });
  if (recent.size() > 64) recent.resize(64);
  recent_ = std::move(recent);
}

void SessionMonitor::tick(int64_t nowMs) {
  scanRollouts(nowMs);
  refreshIndex(nowMs);
  size_t limit = std::min(recent_.size(), kMaxThreads);
  for (size_t i = 0; i < limit; ++i) {
    const std::string& id = recent_[i].first;
    auto existing = runtimes_.find(id);
    if (existing != runtimes_.end()) continue;
    auto path = rolloutById_.find(id);
    if (path == rolloutById_.end()) continue;
    Runtime runtime;
    runtime.path = path->second;
    runtimes_.emplace(id, std::move(runtime));
  }
  for (size_t i = 0; i < limit; ++i) {
    const std::string& id = recent_[i].first;
    auto runtime = runtimes_.find(id);
    if (runtime == runtimes_.end()) continue;
    tailRuntime(id, runtime->second);
  }
  rebuild();
}

void SessionMonitor::refreshReceipts(int64_t nowMs) {
  if (receiptsLoaded_ && nowMs - receiptsAt_ < kReceiptsIntervalMs) return;
  receiptsAt_ = nowMs;
  if (!db_) {
    std::string path = codexHomePath() + "\\state_5.sqlite";
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
      if (db) sqlite3_close(db);
      return;
    }
    sqlite3_busy_timeout(db, 200);
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, "select thread_id, first_unread_turn from thread_read_receipts",
                           -1, &statement, nullptr) != SQLITE_OK) {
      sqlite3_close(db);
      return;
    }
    db_ = db;
    statement_ = statement;
  }
  auto* db = static_cast<sqlite3*>(db_);
  auto* statement = static_cast<sqlite3_stmt*>(statement_);
  sqlite3_reset(statement);
  sqlite3_clear_bindings(statement);
  std::map<std::string, bool> unread;
  int rc = SQLITE_ROW;
  while ((rc = sqlite3_step(statement)) == SQLITE_ROW) {
    const unsigned char* id = sqlite3_column_text(statement, 0);
    if (!id) continue;
    bool hasUnread = sqlite3_column_type(statement, 1) != SQLITE_NULL;
    unread[reinterpret_cast<const char*>(id)] = hasUnread;
  }
  if (rc != SQLITE_DONE) {
    sqlite3_finalize(statement);
    sqlite3_close(db);
    db_ = nullptr;
    statement_ = nullptr;
    return;
  }
  unread_ = std::move(unread);
  receiptsLoaded_ = true;
}

void SessionMonitor::rebuild() {
  std::vector<SessionMessage> list;
  std::vector<PendingRequest> pending;
  std::vector<PendingPlan> plans;
  for (const auto& entry : recent_) {
    auto runtime = runtimes_.find(entry.first);
    if (runtime == runtimes_.end()) continue;
    const Runtime& rt = runtime->second;
    if (rt.status == SessionStatus::Idle || rt.status == SessionStatus::Aborted) continue;
    bool unread = false;
    auto receipt = unread_.find(entry.first);
    if (receipt != unread_.end()) unread = receipt->second;
    SessionMessage message;
    message.threadId = entry.first;
    message.title = entry.second.empty() ? entry.first.substr(0, 8) : entry.second;
    message.status = rt.status;
    message.startedAt = rt.startedAt;
    message.completedAt = rt.completedAt;
    message.updatedAt = rt.updatedAt;
    message.unread = unread;
    bool isRunning = rt.status == SessionStatus::Running;
    bool isWaiting = rt.status == SessionStatus::Waiting;
    bool isUnreadDone = rt.status == SessionStatus::Done && unread;
    if (rt.status == SessionStatus::Done && !rt.planId.empty()) {
      plans.push_back(PendingPlan{entry.first, message.title, rt.planId,
                                  rt.planText, rt.completedAt});
    }
    if (!isRunning && !isWaiting && !isUnreadDone) continue;
    if (isWaiting && !rt.pendingCallId.empty() && !rt.pendingQuestions.empty()) {
      PendingRequest request;
      request.threadId = entry.first;
      request.title = message.title;
      request.callId = rt.pendingCallId;
      request.turnId = rt.pendingTurnId;
      request.requestedAt = rt.pendingAt;
      request.questions = rt.pendingQuestions;
      pending.push_back(std::move(request));
    }
    list.push_back(std::move(message));
  }
  std::sort(list.begin(), list.end(), [](const SessionMessage& a, const SessionMessage& b) {
    const bool aWaiting = a.status == SessionStatus::Waiting;
    const bool bWaiting = b.status == SessionStatus::Waiting;
    if (aWaiting != bWaiting) return aWaiting;
    if (aWaiting) return a.startedAt < b.startedAt;
    return a.sortTime() > b.sortTime();
  });
  if (list.size() > kMaxThreads) list.resize(kMaxThreads);
  std::sort(pending.begin(), pending.end(), [](const PendingRequest& a, const PendingRequest& b) {
    if (a.requestedAt != b.requestedAt) return a.requestedAt < b.requestedAt;
    return a.threadId < b.threadId;
  });
  std::sort(plans.begin(), plans.end(), [](const PendingPlan& a, const PendingPlan& b) {
    return a.completedAt > b.completedAt;
  });

  bool changed = list.size() != visible_.size();
  if (!changed) {
    for (size_t i = 0; i < list.size(); ++i) {
      if (list[i].threadId != visible_[i].threadId || list[i].status != visible_[i].status) {
        changed = true;
        break;
      }
    }
  }
  if (pending.size() != pending_.size()) {
    changed = true;
  } else {
    for (size_t i = 0; i < pending.size(); ++i) {
      if (pending[i].threadId != pending_[i].threadId ||
          pending[i].callId != pending_[i].callId ||
          pending[i].questions.size() != pending_[i].questions.size()) {
        changed = true;
        break;
      }
    }
  }
  if (plans.size() != plans_.size()) changed = true;
  else for (size_t i = 0; i < plans.size(); ++i) {
    if (plans[i].threadId != plans_[i].threadId || plans[i].planId != plans_[i].planId) {
      changed = true;
      break;
    }
  }
  visible_ = std::move(list);
  pending_ = std::move(pending);
  plans_ = std::move(plans);
  hasRunning_ = false;
  hasUnread_ = false;
  hasWaiting_ = !pending_.empty() || !plans_.empty();
  for (const SessionMessage& message : visible_) {
    if (message.status == SessionStatus::Running) hasRunning_ = true;
    if (message.status == SessionStatus::Done) hasUnread_ = true;
  }
  if (changed) ++revision_;
}

bool SessionMonitor::runQuestionSelfTest(std::string* error) {
  auto fail = [&](const char* message) {
    if (error) *error = message;
    return false;
  };
  Runtime runtime;
  const std::string arguments =
      R"({"questions":[{"id":"q1","header":"范围","question":"先做哪一部分？","options":[{"label":"完整实现","description":"包含界面和自动化"},{"label":"只做解析","description":"先验证数据链路"}]},{"id":"q2","header":"样式","question":"卡片是否保持固定尺寸？","options":[{"label":"固定尺寸","description":"超长内容滚动"},{"label":"按内容伸缩","description":"窗口会变高"}]}]})";
  const std::string callLine =
      R"({"timestamp":"2026-11-22T00:00:00.000Z","type":"event_msg","payload":{"type":"item_completed","item":{"type":"FunctionCall","name":"request_user_input","call_id":"call_question_1","arguments":)" +
      arguments + R"(}}})";
  applyLine(runtime, callLine);
  if (runtime.status != SessionStatus::Waiting) return fail("waiting status not set");
  if (runtime.pendingCallId != "call_question_1") return fail("call id not captured");
  if (runtime.pendingQuestions.size() != 2) return fail("question count mismatch");
  if (runtime.pendingQuestions[0].options.size() != 2) return fail("option count mismatch");
  if (runtime.pendingQuestions[0].question != "先做哪一部分？") {
    return fail("question text mismatch");
  }

  const std::string outputLine =
      R"({"timestamp":"2026-11-22T00:00:01.000Z","type":"response_item","payload":{"type":"function_call_output","call_id":"call_question_1","output":"{\"answers\":{}}"}})";
  applyLine(runtime, outputLine);
  if (!runtime.pendingCallId.empty()) return fail("pending request not cleared");
  if (!runtime.pendingQuestions.empty()) return fail("pending questions not cleared");
  if (runtime.status != SessionStatus::Running) return fail("status did not return to running");

  std::string escaped;
  escaped.reserve(arguments.size() + 16);
  for (char c : arguments) {
    if (c == '"' || c == '\\') escaped.push_back('\\');
    escaped.push_back(c);
  }
  Runtime responseRuntime;
  const std::string responseLine =
      "{\"timestamp\":\"2026-11-22T00:00:02.000Z\",\"type\":\"response_item\","
      "\"payload\":{\"type\":\"function_call\",\"name\":\"request_user_input\","
      "\"call_id\":\"call_question_2\",\"arguments\":\"" +
      escaped + "\"}}";
  applyLine(responseRuntime, responseLine);
  if (responseRuntime.status != SessionStatus::Waiting ||
      responseRuntime.pendingQuestions.size() != 2) {
    return fail("response_item question parsing failed");
  }
  Runtime noOtherRuntime;
  const std::string noOtherLine =
      R"({"type":"response_item","payload":{"type":"function_call","name":"request_user_input","call_id":"call_no_other","arguments":{"questions":[{"id":"choice","question":"选择范围？","is_other":false,"options":[{"label":"仅当前","description":"只改这一项"}]}]}}})";
  applyLine(noOtherRuntime, noOtherLine);
  if (noOtherRuntime.pendingQuestions.size() != 1 ||
      noOtherRuntime.pendingQuestions[0].isOther ||
      noOtherRuntime.pendingQuestions[0].options.size() != 1) {
    return fail("is_other option parsing failed");
  }
  Runtime planRuntime;
  applyLine(planRuntime,
            R"({"type":"event_msg","payload":{"type":"item_completed","item":{"type":"Plan","id":"plan_1","text":"# 实施方案"}}})");
  applyLine(planRuntime,
            R"({"type":"event_msg","payload":{"type":"task_complete"}})");
  if (planRuntime.planId != "plan_1" || planRuntime.planText != "# 实施方案" ||
      planRuntime.status != SessionStatus::Done) {
    return fail("completed plan not captured");
  }
  applyLine(planRuntime,
            R"({"type":"event_msg","payload":{"type":"task_started"}})");
  if (!planRuntime.planId.empty() || !planRuntime.planText.empty()) {
    return fail("plan not cleared on next turn");
  }
  return true;
}
