#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct sqlite3;
struct sqlite3_stmt;
namespace mini {
struct Json;
}

enum class SessionMode { Desktop, Plugin, HooksOnly };
enum class SessionStatus { Idle, Running, Waiting, Done, Aborted, Failed };

struct PendingQuestionOption {
  std::string label;
  std::string description;
};

struct PendingQuestion {
  std::string id;
  std::string header;
  std::string question;
  bool isOther = true;
  std::vector<PendingQuestionOption> options;
};

struct PendingRequest {
  std::string threadId;
  std::string title;
  std::string callId;
  std::string turnId;
  int64_t requestedAt = 0;
  std::vector<PendingQuestion> questions;
};

struct PendingPlan {
  std::string threadId;
  std::string title;
  std::string planId;
  std::string text;
  int64_t completedAt = 0;
};

struct QuestionAnswer {
  int option = -1;
  std::string custom;

  bool answered() const { return option >= 0 || !custom.empty(); }
};

struct SessionMessage {
  std::string threadId;
  std::string title;
  SessionStatus status = SessionStatus::Idle;
  int64_t startedAt = 0;
  int64_t completedAt = 0;
  bool unread = false;
  std::string detail;
  bool approval = false;
  std::string turnId;
  std::string noticeId;

  int64_t sortTime() const {
    return (status == SessionStatus::Done || status == SessionStatus::Failed) ? completedAt
                                                                              : startedAt;
  }
};

struct SessionView {
  std::vector<SessionMessage> visible;
  std::vector<PendingRequest> pending;
  std::vector<PendingPlan> plans;
  int attentionCount = 0;
  bool hasFailed = false;
  bool hasRunning = false;
  bool hasUnread = false;
  bool hasWaiting = false;
  bool hookActive = false;
};

class SessionMonitor {
 public:
  explicit SessionMonitor(std::filesystem::path home, bool plugin = false);
  ~SessionMonitor();
  SessionMonitor(const SessionMonitor&) = delete;
  SessionMonitor& operator=(const SessionMonitor&) = delete;

  bool readChanges();
  void receive(const std::string& message);
  void changed(const std::filesystem::path& relative);
  uint32_t receiptWaitMs() const;
  void rescan() { scan_ = indexDirty_ = receiptsDirty_ = true; }
  const SessionView& view() const { return view_; }
  uint64_t revision() const { return revision_; }
  static bool runQuestionSelfTest(std::string* error = nullptr);

 private:
  struct Turn {
    std::string turnId;
    SessionStatus status = SessionStatus::Idle;
    int64_t startedAt = 0;
    int64_t completedAt = 0;
    bool receiptSeen = false;
    bool async = false;
    std::set<size_t> answered;
    std::string pendingCallId;
    std::string pendingTurnId;
    int64_t pendingAt = 0;
    std::vector<PendingQuestion> pendingQuestions;
    std::string planId;
    std::string planText;
    std::string answeredCallId;

    void clearPending();
    bool ask(const mini::Json& item, int64_t at);
  };

  struct Runtime : Turn {
    std::filesystem::path path;
    uint32_t volume = 0;
    uint64_t fileIndex = 0;
    uint64_t offset = 0;
    std::string remainder;
    bool skippingLine = false;
    bool caughtUp = false;
  };

  struct Pushed : Turn {
    std::string title, detail, noticeId;
    bool approval = false;
    bool ended = false;
    std::set<std::string> previousTurns;
    std::set<std::string> closedCalls;
  };

  void scanRollouts();
  void refreshIndex();
  void refreshReceipts();
  void closeReceipts();
  bool tailRuntime(Runtime& runtime);
  static void applyLine(Runtime& runtime, const std::string& line);
  void rebuild();

  std::filesystem::path home_;
  bool plugin_ = false;
  std::set<std::string> activeIds_, dirtyIds_;
  std::map<std::string, std::filesystem::file_time_type> updated_;
  int64_t startedAt_ = 0;
  std::vector<std::pair<std::string, std::string>> recent_;  // id, title
  std::map<std::string, std::filesystem::path> rolloutById_;
  std::map<std::string, Runtime> runtimes_;
  std::map<std::string, Pushed> pushed_;
  struct Receipt {
    bool unread = false;
    std::string publishedTurn;
  };
  std::map<std::string, Receipt> receipts_;
  uint64_t receiptDue_ = 0;
  SessionView view_;
  uint64_t revision_ = 0;
  bool scan_ = true;
  bool receiptsDirty_ = true;
  bool indexDirty_ = true;
  sqlite3* db_ = nullptr;
  sqlite3_stmt* statement_ = nullptr;
};

class SessionWatcher {
 public:
  ~SessionWatcher();
  void start(std::function<void()> notify, SessionMode mode, std::function<void()> onReady = {});
  void stop();
  bool takeLatest(SessionView& view);

 private:
  std::thread worker_;
  std::mutex mutex_;
  void* stopEvent_ = nullptr;
  std::optional<SessionView> latest_;
};
