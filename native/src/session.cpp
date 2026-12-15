#include "session.h"

#include <windows.h>
#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <memory>
#include <regex>
#include <tuple>

#include "image.h"
#include "json.h"

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxThreads = 12;
constexpr int64_t kIndexIntervalMs = 1500;
constexpr int64_t kScanIntervalMs = 60000;
constexpr int64_t kReceiptsIntervalMs = 2000;
constexpr size_t kRolloutChunkSize = 1u << 20;
constexpr size_t kMaxRolloutLineSize = 8u << 20;

const std::regex kUuid("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}",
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
  if (sscanf(text.c_str(), "%d-%d-%dT%d:%d:%d", &year, &month, &day, &hour, &minute, &second) !=
      6) {
    return 0;
  }
  std::tm tm{};
  tm.tm_year = year - 1900;
  tm.tm_mon = month - 1;
  tm.tm_mday = day;
  tm.tm_hour = hour;
  tm.tm_min = minute;
  tm.tm_sec = second;
  const auto seconds = _mkgmtime64(&tm);
  if (seconds < 0) return 0;
  int milliseconds = 0;
  if (text.size() > 19 && text[19] == '.') {
    for (size_t i = 20, place = 100; i < text.size() && place > 0; ++i, place /= 10) {
      if (text[i] < '0' || text[i] > '9') break;
      milliseconds += (text[i] - '0') * static_cast<int>(place);
    }
  }
  return static_cast<int64_t>(seconds) * 1000 + milliseconds;
}

fs::path codexHomePath() {
  const wchar_t* home = _wgetenv(L"CODEX_HOME");
  if (home && *home) return home;
  const wchar_t* profile = _wgetenv(L"USERPROFILE");
  return profile && *profile ? fs::path(profile) / L".codex" : fs::path(L".");
}

int64_t nowUnixMs() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

bool sameOption(const PendingQuestionOption& a, const PendingQuestionOption& b) {
  return a.label == b.label && a.description == b.description;
}

bool sameQuestion(const PendingQuestion& a, const PendingQuestion& b) {
  return std::tie(a.id, a.header, a.question, a.isOther) ==
             std::tie(b.id, b.header, b.question, b.isOther) &&
         std::equal(a.options.begin(), a.options.end(), b.options.begin(), b.options.end(),
                    sameOption);
}

bool sameRequest(const PendingRequest& a, const PendingRequest& b) {
  return std::tie(a.threadId, a.title, a.callId, a.turnId, a.requestedAt) ==
             std::tie(b.threadId, b.title, b.callId, b.turnId, b.requestedAt) &&
         std::equal(a.questions.begin(), a.questions.end(), b.questions.begin(), b.questions.end(),
                    sameQuestion);
}

bool sameMessage(const SessionMessage& a, const SessionMessage& b) {
  return std::tie(a.threadId, a.title, a.status, a.startedAt, a.completedAt, a.unread) ==
         std::tie(b.threadId, b.title, b.status, b.startedAt, b.completedAt, b.unread);
}

bool samePlan(const PendingPlan& a, const PendingPlan& b) {
  return std::tie(a.threadId, a.title, a.planId, a.text, a.completedAt) ==
         std::tie(b.threadId, b.title, b.planId, b.text, b.completedAt);
}

}  // namespace

SessionMonitor::SessionMonitor(fs::path home) : home_(std::move(home)), startedAt_(nowUnixMs()) {}

SessionMonitor::~SessionMonitor() { closeReceipts(); }

void SessionMonitor::applyLine(Runtime& runtime, const std::string& line) {
  // Most rollout records are text, token counts or tool payloads. Avoid materializing them.
  if (line.find("task_started") == std::string::npos &&
      line.find("task_complete") == std::string::npos &&
      line.find("turn_aborted") == std::string::npos &&
      line.find("\"error\"") == std::string::npos &&
      line.find("request_user_input") == std::string::npos &&
      line.find("\"Plan\"") == std::string::npos && line.find("\"plan\"") == std::string::npos &&
      (runtime.pendingCallId.empty() || line.find(runtime.pendingCallId) == std::string::npos))
    return;
  mini::Json root;
  if (!mini::parseJson(line, root)) return;
  const mini::Json* type = root.find("type");
  if (!type) return;
  const mini::Json* payload = root.find("payload");
  if (!payload) return;
  auto timestamp = [&] {
    const mini::Json* ts = root.find("timestamp");
    return ts ? parseIso(ts->text) : 0;
  };

  auto clearPending = [&] {
    runtime.async = false;
    runtime.answered.clear();
    runtime.pendingCallId.clear();
    runtime.pendingTurnId.clear();
    runtime.pendingAt = 0;
    runtime.pendingQuestions.clear();
    if (runtime.status == SessionStatus::Waiting) runtime.status = SessionStatus::Running;
  };

  auto parseRequest = [&](const mini::Json& item) -> bool {
    const mini::Json* name = item.find("name");
    if (!name) return false;
    const bool async = name->text == "request_user_input_async";
    if (!async && name->text != "request_user_input") return false;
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
      const mini::Json* question = source.find(async ? "title" : "question");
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
            if (option.type == mini::Json::Type::String) {
              entry.options.push_back({option.text, {}});
              continue;
            }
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
    if (runtime.pendingCallId != callId) runtime.answered.clear();
    runtime.async = async;
    runtime.pendingCallId = std::move(callId);
    runtime.pendingTurnId.clear();
    if (const mini::Json* turn = item.find("turn_id")) runtime.pendingTurnId = turn->asText();
    const int64_t at = timestamp();
    runtime.pendingAt = at ? at : nowUnixMs();
    runtime.pendingQuestions = std::move(result);
    runtime.status = SessionStatus::Waiting;
    return true;
  };

  if (type->asText() == "response_item") {
    const mini::Json* itemType = payload->find("type");
    if (!itemType) return;
    const std::string itemTypeName = lowerAscii(itemType->asText());
    if (itemTypeName == "message" && runtime.async && payload->find("role") &&
        payload->find("role")->text == "user" && payload->find("content")) {
      const std::string start = "<send_user_message_question_reply>";
      const std::string end = "</send_user_message_question_reply>";
      for (const auto& part : payload->find("content")->items) {
        auto value = part.find("text");
        if (!value || value->text.rfind(start, 0) != 0) continue;
        auto stop = value->text.find(end, start.size());
        mini::Json replies;
        if (stop == std::string::npos ||
            !mini::parseJson(value->text.substr(start.size(), stop - start.size()), replies))
          continue;
        for (const auto& reply : replies.items) {
          auto key = reply.find("questionItemId");
          mini::Json tuple;
          if (!key || !mini::parseJson(key->text, tuple) || !tuple.at(2) ||
              tuple.at(1)->text != runtime.pendingCallId)
            continue;
          double index = tuple.at(2)->asNumber(-1);
          if (index >= 0 && index < runtime.pendingQuestions.size())
            runtime.answered.insert(size_t(index));
        }
      }
      if (runtime.answered.size() == runtime.pendingQuestions.size()) clearPending();
    } else if (itemTypeName == "function_call" || itemTypeName == "custom_tool_call") {
      parseRequest(*payload);
    } else if (itemTypeName == "function_call_output" ||
               itemTypeName == "custom_tool_call_output") {
      const mini::Json* id = payload->find("call_id");
      if (runtime.async && payload->find("output")) {
        auto output = payload->find("output");
        mini::Json parsed;
        if (output->type == mini::Json::Type::String && mini::parseJson(output->text, parsed))
          output = &parsed;
        if (output->find("accepted") && output->find("accepted")->asBool()) return;
      }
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
    runtime.sawUnread = false;
    runtime.startedAt = timestamp();
    runtime.completedAt = 0;
  } else if (name == "task_complete") {
    clearPending();
    runtime.status = SessionStatus::Done;
    runtime.completedAt = timestamp();
    if (!runtime.startedAt) runtime.startedAt = runtime.completedAt;
  } else if (name == "turn_aborted") {
    clearPending();
    runtime.planId.clear();
    runtime.planText.clear();
    runtime.status = SessionStatus::Aborted;
    runtime.completedAt = timestamp();
  } else if (name == "error") {
    clearPending();
    runtime.planId.clear();
    runtime.planText.clear();
    runtime.status = SessionStatus::Failed;
    runtime.completedAt = timestamp();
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

bool SessionMonitor::tailRuntime(Runtime& runtime) {
  HANDLE handle = CreateFileW(runtime.path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (handle == INVALID_HANDLE_VALUE) return false;
  std::unique_ptr<void, decltype(&CloseHandle)> file(handle, CloseHandle);
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(file.get(), &info)) return false;
  const uint64_t size = (static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
  const uint64_t fileIndex =
      (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
  if (size < runtime.offset || info.dwVolumeSerialNumber != runtime.volume ||
      fileIndex != runtime.fileIndex) {
    auto path = std::move(runtime.path);
    runtime = Runtime{};
    runtime.path = std::move(path);
    runtime.volume = info.dwVolumeSerialNumber;
    runtime.fileIndex = fileIndex;
  }
  runtime.caughtUp = runtime.offset == size;
  if (runtime.caughtUp) return false;

  LARGE_INTEGER position{};
  position.QuadPart = static_cast<LONGLONG>(runtime.offset);
  if (!SetFilePointerEx(file.get(), position, nullptr, FILE_BEGIN)) return false;
  std::string chunk(
      static_cast<size_t>(std::min<uint64_t>(size - runtime.offset, kRolloutChunkSize)), '\0');
  DWORD bytesRead = 0;
  if (!ReadFile(file.get(), chunk.data(), static_cast<DWORD>(chunk.size()), &bytesRead, nullptr)) {
    return false;
  }
  chunk.resize(bytesRead);
  runtime.offset += bytesRead;
  runtime.caughtUp = runtime.offset == size;

  size_t start = 0;
  while (start < chunk.size()) {
    const size_t newline = chunk.find('\n', start);
    const size_t end = newline == std::string::npos ? chunk.size() : newline;
    if (!runtime.skippingLine) {
      if (runtime.remainder.size() + end - start <= kMaxRolloutLineSize) {
        runtime.remainder.append(chunk, start, end - start);
      } else {
        runtime.remainder.clear();
        runtime.skippingLine = true;
      }
    }
    if (newline == std::string::npos) break;
    if (!runtime.skippingLine && !runtime.remainder.empty()) applyLine(runtime, runtime.remainder);
    runtime.remainder.clear();
    runtime.skippingLine = false;
    start = newline + 1;
  }
  return bytesRead != 0 && !runtime.caughtUp;
}

static std::string rolloutId(const fs::path& path) {
  if (path.extension() != L".jsonl") return {};
  auto name = path.filename().u8string();
  std::sregex_iterator it(name.begin(), name.end(), kUuid), end;
  if (it == end) return {};
  auto id = lowerAscii(it->str());
  return ++it == end ? id : std::string{};
}

void SessionMonitor::changed(const fs::path& relative) {
  auto id = rolloutId(relative);
  if (id.empty()) return;
  auto path = home_ / L"sessions" / relative;
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    rescan();
    return;
  }
  dirtyIds_.insert(id);
  if (activeIds_.insert(id).second || !rolloutById_.count(id) || rolloutById_.at(id) != path) {
    rolloutById_[id] = path;
    indexDirty_ = true;
    nextIndexAt_ = 0;
  }
}

bool SessionMonitor::scanRollouts(int64_t nowMs) {
  if (nowMs < nextScanAt_) return false;
  nextScanAt_ = nowMs + kScanIntervalMs;
  std::map<std::string, fs::path> found;
  const fs::path root = home_ / L"sessions";
  std::error_code error;
  bool changed = false;
  for (fs::recursive_directory_iterator
           it(root, fs::directory_options::skip_permission_denied, error),
       end;
       !error && it != end; it.increment(error)) {
    auto id = rolloutId(it->path());
    if (id.empty()) continue;
    std::error_code ec;
    auto stamp = it->last_write_time(ec);
    if (ec) continue;
    const auto previous = updated_.find(id);
    if ((previous != updated_.end() && previous->second != stamp) ||
        stamp > fs::file_time_type::clock::now() - std::chrono::hours(24)) {
      changed |= activeIds_.insert(id).second;
    }
    updated_[id] = stamp;
    found.emplace(id, it->path());
  }
  if (error || (!changed && found == rolloutById_)) return false;
  rolloutById_ = std::move(found);
  return true;
}

void SessionMonitor::refreshIndex(int64_t nowMs, bool rolloutsChanged) {
  if (rolloutsChanged) indexDirty_ = true;
  if (!rolloutsChanged && !indexDirty_ && nowMs < nextIndexAt_) return;
  nextIndexAt_ = nowMs + kIndexIntervalMs;
  const fs::path path = home_ / L"session_index.jsonl";
  std::error_code error;
  const auto size = fs::file_size(path, error);
  if (error) {
    if (!fs::exists(path, error) && !error) {
      recent_.clear();
      for (const auto& id : activeIds_)
        if (rolloutById_.count(id)) recent_.emplace_back(id, id.substr(0, 8));
      indexDirty_ = false;
    }
    return;
  }
  const auto writeTime = fs::last_write_time(path, error);
  if (error || (!indexDirty_ && size == indexSize_ && writeTime == indexWriteTime_)) return;
  std::string text;
  if (!readFileText(path.native(), text)) return;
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
    std::string idText = lowerAscii(id->text);
    if (!rolloutById_.count(idText)) continue;
    auto existing = byId.find(idText);
    if (existing == byId.end() || existing->second.second <= when) {
      byId[idText] = {name ? name->asText(idText) : idText, when};
    }
  }
  std::vector<std::pair<std::string, std::string>> recent;
  for (const auto& item : byId) {
    recent.emplace_back(item.first, item.second.first);
  }
  const size_t limit = std::min(recent.size(), kMaxThreads);
  std::partial_sort(recent.begin(), recent.begin() + limit, recent.end(),
                    [&](const auto& a, const auto& b) {
                      const auto aTime = byId.at(a.first).second;
                      const auto bTime = byId.at(b.first).second;
                      return aTime != bTime ? aTime > bTime : a.first < b.first;
                    });
  recent.resize(limit);
  for (const auto& id : activeIds_) {
    if (!rolloutById_.count(id) ||
        std::any_of(recent.begin(), recent.end(), [&](auto& item) { return item.first == id; }))
      continue;
    recent.emplace_back(id, byId.count(id) ? byId.at(id).first : id.substr(0, 8));
  }
  if (recent != recent_) nextReceiptsAt_ = 0;
  recent_ = std::move(recent);
  indexSize_ = size;
  indexWriteTime_ = writeTime;
  indexDirty_ = false;
}

bool SessionMonitor::tick(int64_t nowMs) {
  const bool rolloutsChanged = scanRollouts(nowMs);
  refreshIndex(nowMs, rolloutsChanged);
  std::map<std::string, Runtime> active;
  bool catchingUp = false;
  const bool checkAll = rolloutsChanged || nowMs >= nextTailCheck_;
  if (checkAll) nextTailCheck_ = nowMs + 2000;
  for (const auto& entry : recent_) {
    const auto& id = entry.first;
    const auto path = rolloutById_.find(id);
    if (path == rolloutById_.end()) continue;
    auto existing = runtimes_.extract(id);
    Runtime& runtime =
        existing.empty() ? active[id] : active.insert(std::move(existing)).position->second;
    if (runtime.path != path->second) {
      runtime = Runtime{};
      runtime.path = path->second;
    }
    if (checkAll || !runtime.caughtUp || dirtyIds_.count(id)) {
      if (tailRuntime(runtime)) catchingUp = true;
    }
  }
  dirtyIds_.clear();
  runtimes_.swap(active);
  refreshReceipts(nowMs);
  rebuild();
  return catchingUp;
}

void SessionMonitor::refreshReceipts(int64_t nowMs) {
  if (recent_.empty() || nowMs < nextReceiptsAt_) return;
  nextReceiptsAt_ = nowMs + kReceiptsIntervalMs;
  if (!db_) {
    const std::string path = narrow((home_ / L"state_5.sqlite").native());
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK ||
        sqlite3_prepare_v2(db_,
                           "select first_unread_turn from thread_read_receipts where thread_id = ?",
                           -1, &statement_, nullptr) != SQLITE_OK) {
      closeReceipts();
      return;
    }
  }
  std::map<std::string, bool> unread;
  for (const auto& entry : recent_) {
    const auto& id = entry.first;
    const int bound = sqlite3_bind_text(statement_, 1, id.c_str(), -1, SQLITE_TRANSIENT);
    const int rc = bound == SQLITE_OK ? sqlite3_step(statement_) : bound;
    if (rc == SQLITE_ROW) unread[id] = sqlite3_column_type(statement_, 0) != SQLITE_NULL;
    sqlite3_reset(statement_);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
      closeReceipts();
      return;
    }
  }
  unread_ = std::move(unread);
}

void SessionMonitor::closeReceipts() {
  sqlite3_finalize(statement_);
  sqlite3_close(db_);
  statement_ = nullptr;
  db_ = nullptr;
}

void SessionMonitor::rebuild() {
  SessionView next;
  auto& list = next.visible;
  auto& pending = next.pending;
  auto& plans = next.plans;
  for (const auto& entry : recent_) {
    auto runtime = runtimes_.find(entry.first);
    if (runtime == runtimes_.end()) continue;
    auto& rt = runtime->second;
    if (!rt.caughtUp || rt.status == SessionStatus::Idle || rt.status == SessionStatus::Aborted)
      continue;
    bool unread = false;
    auto receipt = unread_.find(entry.first);
    if (receipt != unread_.end()) unread = receipt->second;
    SessionMessage message;
    message.threadId = entry.first;
    message.title = entry.second.empty() ? entry.first.substr(0, 8) : entry.second;
    message.status = rt.status;
    message.startedAt = rt.startedAt;
    message.completedAt = rt.completedAt;
    message.unread = unread;
    bool isRunning = rt.status == SessionStatus::Running;
    bool isWaiting = rt.status == SessionStatus::Waiting;
    const bool live = rt.completedAt >= startedAt_ && startedAt_ > 0;
    if (rt.status == SessionStatus::Done && unread) rt.sawUnread = true;
    const bool isUnreadDone =
        rt.status == SessionStatus::Done && (unread || (live && !rt.sawUnread));
    const bool failed = rt.status == SessionStatus::Failed && live;
    if (isUnreadDone && !rt.planId.empty()) {
      plans.push_back(
          PendingPlan{entry.first, message.title, rt.planId, rt.planText, rt.completedAt});
    }
    if (!isRunning && !isWaiting && !isUnreadDone && !failed) continue;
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
    auto rank = [](SessionStatus status) {
      return status == SessionStatus::Waiting   ? 0
             : status == SessionStatus::Failed  ? 1
             : status == SessionStatus::Running ? 2
                                                : 3;
    };
    if (a.status != b.status) return rank(a.status) < rank(b.status);
    return a.sortTime() > b.sortTime();
  });
  std::sort(pending.begin(), pending.end(), [](const PendingRequest& a, const PendingRequest& b) {
    if (a.requestedAt != b.requestedAt) return a.requestedAt < b.requestedAt;
    return a.threadId < b.threadId;
  });
  std::sort(plans.begin(), plans.end(), [](const PendingPlan& a, const PendingPlan& b) {
    return a.completedAt > b.completedAt;
  });

  if (std::equal(list.begin(), list.end(), view_.visible.begin(), view_.visible.end(),
                 sameMessage) &&
      std::equal(pending.begin(), pending.end(), view_.pending.begin(), view_.pending.end(),
                 sameRequest) &&
      std::equal(plans.begin(), plans.end(), view_.plans.begin(), view_.plans.end(), samePlan)) {
    return;
  }
  next.hasWaiting = !pending.empty() || !plans.empty();
  for (const SessionMessage& message : list) {
    if (message.status != SessionStatus::Running && next.attentionCount < 99) ++next.attentionCount;
    if (message.status == SessionStatus::Failed) next.hasFailed = true;
    if (message.status == SessionStatus::Running) next.hasRunning = true;
    if (message.status == SessionStatus::Done) next.hasUnread = true;
  }
  view_ = std::move(next);
  ++revision_;
}

SessionWatcher::~SessionWatcher() { stop(); }

void SessionWatcher::start(std::function<void()> notify) {
  stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!stopEvent_) return;
  worker_ = std::thread([this, notify = std::move(notify)] {
    const auto home = codexHomePath();
    SessionMonitor monitor(home);
    uint64_t revision = 0;
    HANDLE dir =
        CreateFileW((home / L"sessions").c_str(), FILE_LIST_DIRECTORY,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    OVERLAPPED op{};
    op.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE waiters[] = {stopEvent_, op.hEvent};
    alignas(DWORD) unsigned char buffer[32768];
    auto startRead = [&] {
      if (dir == INVALID_HANDLE_VALUE || !op.hEvent) return false;
      ResetEvent(op.hEvent);
      return !!ReadDirectoryChangesW(
          dir, buffer, sizeof(buffer), TRUE,
          FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE,
          nullptr, &op, nullptr);
    };
    bool reading = startRead();
    while (true) {
      bool catchingUp = monitor.tick(GetTickCount64());
      if (monitor.revision() != revision) {
        revision = monitor.revision();
        {
          std::lock_guard<std::mutex> lock(mutex_);
          latest_ = monitor.view();
        }
        notify();
      }
      DWORD result = WaitForMultipleObjects(reading ? 2 : 1, waiters, FALSE,
                                            catchingUp ? 50
                                            : reading  ? 2000
                                                       : 1000);
      if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) break;
      if (result == WAIT_OBJECT_0 + 1) {
        DWORD bytes = 0;
        if (!GetOverlappedResult(dir, &op, &bytes, FALSE) || !bytes)
          monitor.rescan();
        else
          for (DWORD offset = 0; offset < bytes;) {
            auto* item = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(buffer + offset);
            monitor.changed(std::wstring(item->FileName, item->FileNameLength / sizeof(wchar_t)));
            if (!item->NextEntryOffset) break;
            offset += item->NextEntryOffset;
          }
        reading = startRead();
        if (WaitForSingleObject(stopEvent_, 65) == WAIT_OBJECT_0) break;
      } else if (!reading)
        monitor.rescan();
    }
    if (dir != INVALID_HANDLE_VALUE) {
      if (reading) {
        CancelIoEx(dir, &op);
        DWORD n;
        GetOverlappedResult(dir, &op, &n, TRUE);
      }
      CloseHandle(dir);
    }
    if (op.hEvent) CloseHandle(op.hEvent);
  });
}

void SessionWatcher::stop() {
  if (stopEvent_) SetEvent(stopEvent_);
  if (worker_.joinable()) worker_.join();
  if (stopEvent_) CloseHandle(stopEvent_);
  stopEvent_ = nullptr;
}

bool SessionWatcher::takeLatest(SessionView& view) {
  std::optional<SessionView> update;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    latest_.swap(update);
  }
  if (!update) return false;
  view = std::move(*update);
  return true;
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
  if (noOtherRuntime.pendingQuestions.size() != 1 || noOtherRuntime.pendingQuestions[0].isOther ||
      noOtherRuntime.pendingQuestions[0].options.size() != 1) {
    return fail("is_other option parsing failed");
  }
  Runtime async;
  applyLine(
      async,
      R"({"type":"response_item","payload":{"type":"function_call","name":"request_user_input_async","call_id":"async1","arguments":{"questions":[{"title":"异步","options":["A","B"]}]}}})");
  applyLine(
      async,
      R"({"type":"response_item","payload":{"type":"function_call_output","call_id":"async1","output":"{\"accepted\":true}"}})");
  if (!async.async || async.pendingQuestions.size() != 1 ||
      async.pendingQuestions[0].options.size() != 2)
    return fail("async ack");
  applyLine(
      async,
      R"({"type":"response_item","payload":{"type":"message","role":"user","content":[{"text":"<send_user_message_question_reply>[{\"questionItemId\":\"[\\\"request_user_input_async\\\",\\\"async1\\\",0]\"}]</send_user_message_question_reply>"}]}})");
  if (async.status != SessionStatus::Running) return fail("async reply");
  SessionMonitor synthetic(fs::path{});
  synthetic.startedAt_ = 10;
  synthetic.recent_ = {{"a", "a"}, {"b", "b"}, {"c", "c"}};
  synthetic.runtimes_["a"] = responseRuntime;
  synthetic.runtimes_["b"] = noOtherRuntime;
  auto& completed = synthetic.runtimes_["c"];
  for (auto& item : synthetic.runtimes_) item.second.caughtUp = true;
  completed.status = SessionStatus::Done;
  completed.completedAt = 15;
  synthetic.rebuild();
  if (synthetic.view().visible.size() != 3 || synthetic.view().pending.size() != 2 ||
      !synthetic.view().hasUnread)
    return fail("concurrent live events");
  synthetic.unread_["c"] = true;
  synthetic.rebuild();
  synthetic.unread_["c"] = false;
  synthetic.rebuild();
  if (synthetic.view().hasUnread) return fail("receipt did not clear completion");
  completed.status = SessionStatus::Failed;
  synthetic.rebuild();
  if (!synthetic.view().hasFailed) return fail("live failure");
  Runtime planRuntime;
  applyLine(
      planRuntime,
      R"({"type":"event_msg","payload":{"type":"item_completed","item":{"type":"Plan","id":"plan_1","text":"# 实施方案"}}})");
  applyLine(planRuntime, R"({"type":"event_msg","payload":{"type":"task_complete"}})");
  if (planRuntime.planId != "plan_1" || planRuntime.planText != "# 实施方案" ||
      planRuntime.status != SessionStatus::Done) {
    return fail("completed plan not captured");
  }
  applyLine(planRuntime, R"({"type":"event_msg","payload":{"type":"task_started"}})");
  if (!planRuntime.planId.empty() || !planRuntime.planText.empty()) {
    return fail("plan not cleared on next turn");
  }
  return true;
}
