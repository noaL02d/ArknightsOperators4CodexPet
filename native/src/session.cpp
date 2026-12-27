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

#include "hook_pipe.h"
#include "image.h"
#include "json.h"

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxThreads = 12;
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
  return std::tie(a.threadId, a.title, a.status, a.startedAt, a.completedAt, a.unread, a.detail,
                  a.approval, a.turnId, a.noticeId) ==
         std::tie(b.threadId, b.title, b.status, b.startedAt, b.completedAt, b.unread, b.detail,
                  b.approval, b.turnId, b.noticeId);
}

bool samePlan(const PendingPlan& a, const PendingPlan& b) {
  return std::tie(a.threadId, a.title, a.planId, a.text, a.completedAt) ==
         std::tie(b.threadId, b.title, b.planId, b.text, b.completedAt);
}

}  // namespace

SessionMonitor::SessionMonitor(fs::path home, bool plugin)
    : home_(std::move(home)), plugin_(plugin), startedAt_(nowUnixMs()), scan_(!plugin) {}

SessionMonitor::~SessionMonitor() { closeReceipts(); }

void SessionMonitor::Turn::clearPending() {
  async = false;
  answered.clear();
  if (!pendingCallId.empty()) answeredCallId = std::move(pendingCallId);
  pendingCallId.clear();
  pendingTurnId.clear();
  pendingAt = 0;
  pendingQuestions.clear();
  if (status == SessionStatus::Waiting) status = SessionStatus::Running;
}

bool SessionMonitor::Turn::ask(const mini::Json& item, int64_t at) {
  const mini::Json* name = item.find("name");
  if (!name) return false;
  const bool isAsync = name->text == "request_user_input_async";
  if (!isAsync && name->text != "request_user_input") return false;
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
    const mini::Json* question = source.find(isAsync ? "title" : "question");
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
  if (callId == answeredCallId) return false;
  if (pendingCallId != callId) answered.clear();
  async = isAsync;
  pendingCallId = std::move(callId);
  pendingTurnId.clear();
  if (const mini::Json* turn = item.find("turn_id")) pendingTurnId = turn->asText();
  pendingAt = at ? at : nowUnixMs();
  pendingQuestions = std::move(result);
  status = SessionStatus::Waiting;
  return true;
}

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
      if (runtime.answered.size() == runtime.pendingQuestions.size()) runtime.clearPending();
    } else if (itemTypeName == "function_call" || itemTypeName == "custom_tool_call") {
      runtime.ask(*payload, timestamp());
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
        runtime.clearPending();
      }
    }
    return;
  }

  if (type->asText() != "event_msg") return;
  const mini::Json* eventType = payload->find("type");
  if (!eventType) return;
  const std::string& name = eventType->text;
  if (name == "task_started") {
    static_cast<Turn&>(runtime) = Turn{};
    if (auto turn = payload->find("turn_id")) runtime.turnId = turn->asText();
    runtime.status = SessionStatus::Running;
    runtime.startedAt = timestamp();
    runtime.completedAt = 0;
  } else if (name == "task_complete") {
    runtime.clearPending();
    if (auto turn = payload->find("turn_id")) runtime.turnId = turn->asText(runtime.turnId);
    runtime.status = SessionStatus::Done;
    runtime.completedAt = timestamp();
    if (!runtime.startedAt) runtime.startedAt = runtime.completedAt;
  } else if (name == "turn_aborted") {
    runtime.clearPending();
    runtime.planId.clear();
    runtime.planText.clear();
    runtime.status = SessionStatus::Aborted;
    runtime.completedAt = timestamp();
  } else if (name == "error") {
    runtime.clearPending();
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
      runtime.ask(*item, timestamp());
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

uint32_t SessionMonitor::receiptWaitMs() const {
  if (!receiptDue_) return INFINITE;
  const auto now = GetTickCount64();
  return now < receiptDue_ ? static_cast<uint32_t>(receiptDue_ - now) : 0;
}

void SessionMonitor::changed(const fs::path& relative) {
  // The root watch also catches creation of sessions/ after Codex starts up.
  if (relative == L"session_index.jsonl") {
    indexDirty_ = true;
    return;
  }
  if (relative == L"state_5.sqlite" || relative == L"state_5.sqlite-wal" ||
      relative == L"state_5.sqlite-journal") {
    // Windows can signal a WAL write before SQLite publishes the commit. Coalesce
    // the burst into one delayed read, independent of hooks and rollout updates.
    if (!receiptDue_) receiptDue_ = GetTickCount64() + 60;
    return;
  }
  if (relative == L"sessions") {
    rescan();
    return;
  }
  auto id = rolloutId(relative);
  if (id.empty() || (plugin_ && !pushed_.count(id))) return;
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
  }
}

void SessionMonitor::scanRollouts() {
  std::map<std::string, fs::path> found;
  const fs::path root = home_ / L"sessions";
  std::error_code error;
  for (fs::recursive_directory_iterator
           it(root, fs::directory_options::skip_permission_denied, error),
       end;
       !error && it != end; it.increment(error)) {
    auto id = rolloutId(it->path());
    if (id.empty() || (plugin_ && !pushed_.count(id))) continue;
    std::error_code ec;
    auto stamp = it->last_write_time(ec);
    if (ec) continue;
    const auto previous = updated_.find(id);
    if ((previous != updated_.end() && previous->second != stamp) ||
        stamp > fs::file_time_type::clock::now() - std::chrono::hours(24)) {
      activeIds_.insert(id);
    }
    updated_[id] = stamp;
    found.emplace(id, it->path());
  }
  if (!error) rolloutById_ = std::move(found);
}

void SessionMonitor::refreshIndex() {
  const fs::path path = home_ / L"session_index.jsonl";
  std::error_code error;
  std::string text;
  if (fs::exists(path, error) && !readFileText(path.native(), text)) return;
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
    if (!rolloutById_.count(idText) && !pushed_.count(idText)) continue;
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
    if ((!rolloutById_.count(id) && !pushed_.count(id)) ||
        std::any_of(recent.begin(), recent.end(), [&](auto& item) { return item.first == id; }))
      continue;
    recent.emplace_back(id, byId.count(id) ? byId.at(id).first : id.substr(0, 8));
  }
  if (recent != recent_) receiptsDirty_ = true;
  recent_ = std::move(recent);
  indexDirty_ = false;
}

bool SessionMonitor::readChanges() {
  const bool checkAll = scan_;
  if (scan_) scanRollouts();
  scan_ = false;
  if (indexDirty_) refreshIndex();
  std::map<std::string, Runtime> active;
  bool catchingUp = false;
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
  if (receiptWaitMs() == 0) {
    receiptDue_ = 0;
    receiptsDirty_ = true;
  }
  if (receiptsDirty_) refreshReceipts();
  rebuild();
  return catchingUp;
}

void SessionMonitor::refreshReceipts() {
  receiptsDirty_ = false;
  if (recent_.empty()) return;
  if (!db_) {
    const std::string path = narrow((home_ / L"state_5.sqlite").native());
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
      closeReceipts();
      return;
    }
    // Older Codex databases lack last_published_turn.
    const char* query =
        "SELECT first_unread_turn, last_published_turn FROM thread_read_receipts WHERE thread_id=?";
    const char* legacy = "SELECT first_unread_turn, NULL FROM thread_read_receipts WHERE thread_id=?";
    if (sqlite3_prepare_v2(db_, query, -1, &statement_, nullptr) != SQLITE_OK &&
        sqlite3_prepare_v2(db_, legacy, -1, &statement_, nullptr) != SQLITE_OK) {
      closeReceipts();
      return;
    }
  }
  std::map<std::string, Receipt> receipts;
  for (const auto& entry : recent_) {
    const auto& id = entry.first;
    const int bound = sqlite3_bind_text(statement_, 1, id.c_str(), -1, SQLITE_TRANSIENT);
    const int rc = bound == SQLITE_OK ? sqlite3_step(statement_) : bound;
    if (rc == SQLITE_ROW) {
      auto& receipt = receipts[id];
      receipt.unread = sqlite3_column_type(statement_, 0) != SQLITE_NULL;
      if (const auto* turn = sqlite3_column_text(statement_, 1))
        receipt.publishedTurn = reinterpret_cast<const char*>(turn);
    }
    sqlite3_reset(statement_);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
      closeReceipts();
      return;
    }
  }
  receipts_ = std::move(receipts);
}

void SessionMonitor::closeReceipts() {
  sqlite3_finalize(statement_);
  sqlite3_close(db_);
  statement_ = nullptr;
  db_ = nullptr;
}

void SessionMonitor::receive(const std::string& message) {
  mini::Json data;
  if (!mini::parseJson(message, data)) return;
  auto field = [&](const char* key) {
    const auto* value = data.find(key);
    return value ? value->asText() : std::string{};
  };
  const auto id = lowerAscii(field("session_id"));
  const auto event = field("event");
  if (event == "ReadStateChanged") {
    // A read notification has no completed-turn ID. Reconcile against the
    // committed receipt, even if the notification was delayed or reordered.
    receiptsDirty_ = true;
    return;
  }
  const auto turn = field("turn_id");
  if (!std::regex_match(id, kUuid)) return;
  auto it = pushed_.find(id);
  if (event == "SessionEnd") {
    if (it == pushed_.end()) return;
    auto& p = it->second;
    p.clearPending();
    p.ended = true;
    p.status = SessionStatus::Aborted;
    p.detail.clear();
    p.planText.clear();
    rebuild();
    return;
  }
  if (turn.empty() || turn.size() > 128) return;
  const bool start = event == "UserPromptSubmit";
  const bool tool = event == "PreToolUse" || event == "PostToolUse";
  const bool approval = event == "PermissionRequest";
  const bool resume = event == "PreModelRequest";
  if (!start && !tool && !approval && !resume && event != "Stop" && event != "Interrupt") return;
  const auto call = field("call_id");
  if (tool && (call.empty() || call.size() > 256)) return;
  if (resume && (it == pushed_.end() || !it->second.approval)) return;

  // Background hooks may finish out of order. Only a prompt can replace a live turn.
  const auto now = nowUnixMs();
  auto& p = pushed_[id];
  if (p.turnId != turn) {
    if ((!p.turnId.empty() && !start) || p.previousTurns.count(turn)) return;
    auto previous = std::move(p.previousTurns);
    if (!p.turnId.empty()) previous.insert(p.turnId);
    p = Pushed{};
    p.previousTurns = std::move(previous);
    p.turnId = turn;
    p.status = SessionStatus::Running;
    p.startedAt = now;
    const auto project = field("project");
    p.title = (project.empty() ? "" : project + " · ") + id.substr(0, 8);
    activeIds_.insert(id);
    indexDirty_ = receiptsDirty_ = true;
  } else if (start || p.ended || p.status == SessionStatus::Aborted ||
             p.status == SessionStatus::Done || p.status == SessionStatus::Failed) {
    return;
  }
  if (event == "Stop" || event == "Interrupt") {
    if (event == "Stop") receiptsDirty_ = true;
    p.clearPending();
    p.approval = false;
    p.noticeId.clear();
    p.status = event == "Stop" ? SessionStatus::Done : SessionStatus::Aborted;
    p.completedAt = now;
    p.detail = field("detail");
    if (p.planId.empty()) {
      p.planText = field("plan");
      if (!p.planText.empty()) p.planId = turn;
    }
  } else if (approval) {
    if (p.approval && p.detail == field("detail")) return;
    p.approval = true;
    p.detail = field("detail");
    p.noticeId = "approval:" + turn + ":" + std::to_string(now);
  } else if (resume) {
    p.approval = false;
    p.noticeId.clear();
    p.detail.clear();
  } else if (event == "PostToolUse") {
    p.closedCalls.insert(call);
    if (call == p.pendingCallId) p.clearPending();
  } else if (tool && !p.closedCalls.count(call) && call != p.pendingCallId) {
    if (field("name") == "send_message_to_user_async") {
      p.detail = field("detail");
      if (!p.detail.empty()) p.noticeId = call;
    } else {
      p.ask(data, now);
    }
  }
  rebuild();
}

void SessionMonitor::rebuild() {
  SessionView next;
  auto& list = next.visible;
  auto& pending = next.pending;
  auto& plans = next.plans;
  // A hook can precede creation of the transcript and index, or run without either.
  std::map<std::string, std::string> titles(recent_.begin(), recent_.end());
  for (const auto& [id, p] : pushed_) {
    if (!p.ended) next.hookActive = true;
    auto& title = titles[id];
    if (title.empty() || title == id.substr(0, 8)) title = p.title;
  }
  for (const auto& entry : titles) {
    const auto file = runtimes_.find(entry.first);
    auto push = pushed_.find(entry.first);
    Turn* disk = file != runtimes_.end() && file->second.caughtUp ? &file->second : nullptr;
    Pushed* liveTurn = push == pushed_.end() ? nullptr : &push->second;
    Turn* selected = liveTurn ? liveTurn : disk;
    if (disk && liveTurn) {
      auto& p = *liveTurn;
      const bool same = disk->turnId.empty() ? disk->startedAt >= p.startedAt
                                             : disk->turnId == p.turnId;
      if (!same && disk->startedAt > p.startedAt) {
        selected = disk;
        liveTurn = nullptr;
      } else if (same && p.status != SessionStatus::Aborted) {
        // Rollouts carry the authoritative plan, asynchronous replies and failures.
        p.receiptSeen |= disk->receiptSeen;
        if (!disk->planId.empty() && p.planId.empty()) {
          p.planId = disk->planId;
          p.planText = disk->planText;
        }
        if (!p.pendingCallId.empty() && disk->answeredCallId == p.pendingCallId) {
          p.closedCalls.insert(p.pendingCallId);
          p.clearPending();
        }
        if (disk->status == SessionStatus::Failed || disk->status == SessionStatus::Aborted ||
            (disk->status == SessionStatus::Done && p.status != SessionStatus::Done)) {
          selected = disk;
          liveTurn = nullptr;
        } else if (p.status == SessionStatus::Running && disk->status == SessionStatus::Waiting &&
                   !p.closedCalls.count(disk->pendingCallId)) {
          selected = disk;
        }
      }
    }
    if (!selected || selected->status == SessionStatus::Idle ||
        selected->status == SessionStatus::Aborted)
      continue;
    auto& rt = *selected;
    const auto receipt = receipts_.find(entry.first);
    const bool unread = receipt != receipts_.end() && receipt->second.unread;
    SessionMessage message;
    message.threadId = entry.first;
    message.title = entry.second.empty() ? entry.first.substr(0, 8) : entry.second;
    message.status = rt.status;
    message.turnId = rt.turnId;
    if (liveTurn) {
      message.detail = liveTurn->detail;
      message.noticeId = liveTurn->noticeId;
      message.approval = liveTurn->approval;
      if (message.approval) message.status = SessionStatus::Waiting;
    }
    message.startedAt = rt.startedAt;
    message.completedAt = rt.completedAt;
    message.unread = unread;
    bool isRunning = rt.status == SessionStatus::Running;
    bool isWaiting = rt.status == SessionStatus::Waiting;
    const bool live = rt.completedAt >= startedAt_ && startedAt_ > 0;
    if (rt.status == SessionStatus::Done && receipt != receipts_.end()) {
      // A fast read can skip the unread snapshot entirely. A read receipt for a
      // previous turn must never dismiss the completion we just received.
      const auto& published = receipt->second.publishedTurn;
      const bool legacy = published.empty() || rt.turnId.empty();
      if (legacy ? unread : published == rt.turnId) rt.receiptSeen = true;
    }
    const bool isUnreadDone =
        rt.status == SessionStatus::Done && (unread || (live && !rt.receiptSeen));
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

  if (next.hookActive == view_.hookActive &&
      std::equal(list.begin(), list.end(), view_.visible.begin(), view_.visible.end(),
                 sameMessage) &&
      std::equal(pending.begin(), pending.end(), view_.pending.begin(), view_.pending.end(),
                 sameRequest) &&
      std::equal(plans.begin(), plans.end(), view_.plans.begin(), view_.plans.end(), samePlan)) {
    return;
  }
  next.hasWaiting = !pending.empty() || !plans.empty();
  for (const SessionMessage& message : list) {
    if (message.approval) next.hasWaiting = true;
    if (message.status != SessionStatus::Running && next.attentionCount < 99) ++next.attentionCount;
    if (message.status == SessionStatus::Failed) next.hasFailed = true;
    if (message.status == SessionStatus::Running) next.hasRunning = true;
    if (message.status == SessionStatus::Done) next.hasUnread = true;
  }
  view_ = std::move(next);
  ++revision_;
}

namespace {

// Re-arm before touching the filesystem. On overflow we recover from a fresh snapshot.
class DirectoryChanges {
 public:
  DirectoryChanges() { op_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
  ~DirectoryChanges() {
    if (active_) {
      CancelIoEx(dir_, &op_);
      DWORD bytes;
      GetOverlappedResult(dir_, &op_, &bytes, TRUE);
    }
    if (dir_ != INVALID_HANDLE_VALUE) CloseHandle(dir_);
    if (op_.hEvent) CloseHandle(op_.hEvent);
  }

  HANDLE event() const { return active_ ? op_.hEvent : nullptr; }

  void open(const fs::path& path, bool recursive) {
    if (active_ || !op_.hEvent) return;
    if (dir_ != INVALID_HANDLE_VALUE) CloseHandle(dir_);
    recursive_ = recursive;
    dir_ = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir_ != INVALID_HANDLE_VALUE) arm();
  }

  bool drain(SessionMonitor& monitor) {
    DWORD bytes = 0;
    active_ = false;
    if (!GetOverlappedResult(dir_, &op_, &bytes, FALSE)) {
      monitor.rescan();
      return true;
    }
    std::set<std::wstring> paths;
    for (DWORD offset = 0; offset < bytes;) {
      auto* item = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(buffer_ + offset);
      std::wstring name(item->FileName, item->FileNameLength / sizeof(wchar_t));
      if (recursive_ || name == L"session_index.jsonl" || name == L"state_5.sqlite" ||
          name == L"state_5.sqlite-wal" || name == L"state_5.sqlite-journal" ||
          (name == L"sessions" && item->Action != FILE_ACTION_MODIFIED))
        paths.insert(std::move(name));
      if (!item->NextEntryOffset) break;
      offset += item->NextEntryOffset;
    }
    arm();
    if (!bytes) monitor.rescan();
    for (const auto& path : paths) monitor.changed(path);
    return !bytes || !paths.empty();
  }

 private:
  void arm() {
    ResetEvent(op_.hEvent);
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE |
                         FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_DIR_NAME;
    active_ = ReadDirectoryChangesW(dir_, buffer_, sizeof(buffer_), recursive_, filter,
                                    nullptr, &op_, nullptr);
  }
  HANDLE dir_ = INVALID_HANDLE_VALUE;
  OVERLAPPED op_{};
  alignas(DWORD) unsigned char buffer_[32768];
  bool recursive_ = false, active_ = false;
};

}  // namespace

SessionWatcher::~SessionWatcher() { stop(); }

void SessionWatcher::start(std::function<void()> notify, SessionMode mode,
                           std::function<void()> onReady) {
  stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!stopEvent_) return;
  worker_ = std::thread([this, mode, notify = std::move(notify), onReady = std::move(onReady)] {
    HANDLE incoming = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!incoming) return;
    std::mutex queueMutex;
    std::vector<std::string> queue;
    std::thread listener([&] {
      hookpipe::listen(stopEvent_, [&](const std::string& data) {
        std::lock_guard<std::mutex> lock(queueMutex);
        if (queue.size() < 128) queue.push_back(data);
        SetEvent(incoming);
      }, onReady);
    });
    const auto home = codexHomePath();
    SessionMonitor monitor(home, mode == SessionMode::Plugin);
    DirectoryChanges root, sessions;
    uint64_t revision = 0;
    auto publish = [&] {
      if (monitor.revision() == revision) return;
      revision = monitor.revision();
      {
        std::lock_guard<std::mutex> lock(mutex_);
        latest_ = monitor.view();
      }
      notify();
    };
    bool readFiles = mode == SessionMode::Desktop;
    while (true) {
      if (readFiles) {
        root.open(home, false);
        sessions.open(home / L"sessions", true);
        readFiles = monitor.readChanges();
        publish();
      }
      HANDLE waiters[] = {stopEvent_, incoming, nullptr, nullptr};
      DWORD count = 2;
      if (root.event()) waiters[count++] = root.event();
      if (sessions.event()) waiters[count++] = sessions.event();
      // Block indefinitely while idle. Only a pending database write or backlog wakes us.
      const DWORD wait = readFiles ? 0 : monitor.receiptWaitMs();
      const DWORD result = WaitForMultipleObjects(count, waiters, FALSE, wait);
      if (result == WAIT_TIMEOUT) {
        readFiles = true;
        continue;
      }
      if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) break;
      const HANDLE event = waiters[result - WAIT_OBJECT_0];
      if (event == incoming) {
        std::vector<std::string> messages;
        {
          std::lock_guard<std::mutex> lock(queueMutex);
          messages.swap(queue);
        }
        for (auto& message : messages) monitor.receive(message);
        publish();  // No filesystem operation on the path to the first UI update.
        readFiles = mode != SessionMode::HooksOnly;
      } else {
        readFiles |= (event == root.event() ? root : sessions).drain(monitor);
      }
    }
    SetEvent(stopEvent_);
    listener.join();
    CloseHandle(incoming);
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
  synthetic.receipts_["c"].unread = true;
  synthetic.rebuild();
  synthetic.receipts_["c"].unread = false;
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

  SessionMonitor plugin(fs::path{}, true);
  const std::string id = "12345678-1111-2222-3333-123456789abc";
  auto push = [&](const std::string& fields) {
    plugin.receive("{\"session_id\":\"" + id + "\",\"turn_id\":\"turn\"," + fields + "}");
  };
  push(R"("event":"UserPromptSubmit","project":"项目")");
  if (!plugin.view().hasRunning || plugin.view().visible.front().title != "项目 · 12345678")
    return fail("push before index");
  push(R"("event":"PreToolUse","name":"request_user_input_async","call_id":"async1","arguments":{"questions":[{"title":"继续吗？","options":["是","否"]}]})");
  if (plugin.view().pending.size() != 1 ||
      plugin.view().pending.front().questions.front().question != "继续吗？")
    return fail("pushed question");
  // A backlog for the previous turn must not replace a live question.
  auto& file = plugin.runtimes_[id];
  file.caughtUp = true;
  file.turnId = "old";
  file.status = SessionStatus::Done;
  plugin.rebuild();
  if (!plugin.view().hasWaiting) return fail("old rollout replaced live turn");
  file = async;  // The fixture above already received the matching asynchronous reply.
  file.caughtUp = true;
  file.turnId = "turn";
  plugin.rebuild();
  if (!plugin.view().hasRunning || plugin.view().hasWaiting) return fail("async reconciliation");
  push(R"("event":"Stop","detail":"已经完成")");
  if (!plugin.view().hasUnread || plugin.view().visible.front().detail != "已经完成")
    return fail("pushed completion");
  const auto revision = plugin.revision();
  file.status = SessionStatus::Done;
  file.completedAt = nowUnixMs() + 200;
  plugin.rebuild();
  if (plugin.revision() != revision) return fail("late rollout duplicated completion");
  file.planId = "plan";
  file.planText = "方案";
  plugin.rebuild();
  if (plugin.view().plans.size() != 1) return fail("late plan");
  plugin.receipts_[id] = {true, "old"};
  plugin.rebuild();
  plugin.receipts_[id] = {false, "old"};
  plugin.rebuild();
  if (!plugin.view().hasUnread) return fail("old receipt dismissed new completion");
  plugin.receipts_[id] = {false, "turn"};
  plugin.rebuild();
  if (!plugin.view().visible.empty() || !plugin.view().plans.empty())
    return fail("immediate read after pushed completion");
  return true;
}
