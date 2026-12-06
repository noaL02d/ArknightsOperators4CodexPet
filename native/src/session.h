#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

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
  int64_t updatedAt = 0;
  bool unread = false;

  int64_t sortTime() const {
    return (status == SessionStatus::Done || status == SessionStatus::Failed) ? completedAt
                                                                             : startedAt;
  }
};

class SessionMonitor {
 public:
  void tick(int64_t nowMs);
  void refreshReceipts(int64_t nowMs);

  const std::vector<SessionMessage>& visible() const { return visible_; }
  const std::vector<PendingRequest>& pending() const { return pending_; }
  const std::vector<PendingPlan>& plans() const { return plans_; }
  bool hasRunning() const { return hasRunning_; }
  bool hasUnread() const { return hasUnread_; }
  bool hasWaiting() const { return hasWaiting_; }
  uint64_t revision() const { return revision_; }
  bool runQuestionSelfTest(std::string* error = nullptr);

 private:
  struct Runtime {
    std::string path;
    uint64_t offset = 0;
    std::string remainder;
    SessionStatus status = SessionStatus::Idle;
    int64_t startedAt = 0;
    int64_t completedAt = 0;
    int64_t updatedAt = 0;
    std::string pendingCallId;
    std::string pendingTurnId;
    int64_t pendingAt = 0;
    std::vector<PendingQuestion> pendingQuestions;
    std::string planId;
    std::string planText;
  };

  void refreshIndex(int64_t nowMs);
  void scanRollouts(int64_t nowMs);
  void tailRuntime(const std::string& id, Runtime& runtime);
  void applyLine(Runtime& runtime, const std::string& line);
  void rebuild();

  std::vector<std::pair<std::string, std::string>> recent_;  // id, title
  std::map<std::string, std::string> rolloutById_;
  std::set<std::string> subagentIds_;
  std::map<std::string, Runtime> runtimes_;
  std::map<std::string, bool> unread_;
  std::vector<SessionMessage> visible_;
  std::vector<PendingRequest> pending_;
  std::vector<PendingPlan> plans_;
  bool hasRunning_ = false;
  bool hasUnread_ = false;
  bool hasWaiting_ = false;
  uint64_t revision_ = 0;
  int64_t indexAt_ = 0;
  int64_t scanAt_ = 0;
  int64_t receiptsAt_ = 0;
  bool receiptsLoaded_ = false;
  void* db_ = nullptr;
  void* statement_ = nullptr;
};

std::string codexHomePath();
int64_t nowUnixMs();
