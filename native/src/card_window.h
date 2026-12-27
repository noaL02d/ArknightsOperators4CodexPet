#pragma once

#include <windows.h>

#include <map>
#include <string>
#include <vector>

#include "session.h"

class CardWindow {
 public:
  static constexpr UINT kDismiss = WM_APP + 31;
  static constexpr UINT kRowClick = WM_APP + 21;
  static constexpr UINT kSubmitQuestion = WM_APP + 22;
  static constexpr UINT kOpenThread = WM_APP + 23;
  static constexpr UINT kShowList = WM_APP + 24;
  static constexpr UINT kSubmitPlan = WM_APP + 26;

  bool create(HINSTANCE instance, HWND owner);
  void destroy();

  void setMessages(std::vector<SessionMessage> messages, float dpiScale);
  void setPending(std::vector<PendingRequest> pending, float dpiScale, bool openView);
  void setPlan(const PendingPlan& plan, float dpiScale);
  void setDpiScale(float dpiScale);
  void showPending(size_t index);
  void show(int x, int y);
  void moveTo(int x, int y);
  void hide();

  bool interacting() const;
  bool showingList() const { return mode_ == Mode::List; }
  bool savePreview(const std::wstring& path);
  bool visible() const { return visible_; }
  HWND hwnd() const { return hwnd_; }
  int width() const { return width_; }
  int height() const { return height_; }
  size_t rowCount() const { return messages_.size(); }
  const std::vector<SessionMessage>& messages() const { return messages_; }
  const std::vector<PendingRequest>& pending() const { return pending_; }
  size_t pendingIndex() const { return pendingIndex_; }
  const PendingRequest* currentRequest() const;
  const PendingPlan* currentPlan() const { return planMode_ ? &plan_ : nullptr; }
  std::vector<QuestionAnswer> currentAnswers() const;

  void setSubmitting(bool submitting);
  void setSubmissionResult(bool success, const std::wstring& message);
  void clearSubmissionState();

 private:
  enum class Mode { List, Question };
  enum class Action {
    Close,
    Row,
    SwitchPending,
    HeaderOpen,
    Option,
    Custom,
    Previous,
    Next,
    Submit,
    ShowList
  };
  struct HitRegion {
    RECT rect{};
    Action action = Action::Row;
    int index = -1;
  };
  struct ListRow {
    int top;
    int bottom;
    std::wstring detail;
  };

  static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
  static LRESULT CALLBACK replyProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
  static LRESULT CALLBACK editProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                   UINT_PTR subclassId, DWORD_PTR refData);
  LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam);
  LRESULT handleReply(UINT message, WPARAM wParam, LPARAM lParam);
  LRESULT handleEdit(UINT message, WPARAM wParam, LPARAM lParam);

  bool createReplyWindow();
  void destroyReplyWindow();
  void showReplyEditor();
  void hideReplyEditor(bool commit);
  void moveReplyEditor();
  void commitDraft();
  void ensureAnswers();
  void clampScroll();
  void layoutAndPaint(bool presentNow = true);
  void paintPanelBackground();
  void paintList();
  void paintQuestion();
  void present();
  bool ensureBitmap(int width, int height);
  void resizeAndPaint();
  int dp(float value) const;

  void addHit(const RECT& rect, Action action, int index = -1);
  HitRegion* hitAt(int x, int y);
  void activate(const HitRegion& hit);
  void switchPending(int delta);
  void switchQuestion(int delta);
  void submit();
  bool allAnswered() const;
  void resetScroll();

  HFONT cachedFont(int height, int weight);
  std::map<std::pair<int, int>, HFONT> fonts_;
  std::vector<unsigned char> background_;
  int hover_ = -1;
  HWND hwnd_ = nullptr;
  HWND owner_ = nullptr;
  HDC dc_ = nullptr;
  HBITMAP bitmap_ = nullptr;
  HGDIOBJ previous_ = nullptr;
  void* bits_ = nullptr;
  int width_ = 0;
  int height_ = 0;
  float dpi_ = 1.0f;
  Mode mode_ = Mode::List;
  bool visible_ = false;
  int scroll_ = 0;
  int contentHeight_ = 0;
  int viewportHeight_ = 0;
  std::vector<SessionMessage> messages_;
  std::vector<ListRow> listRows_;
  std::vector<PendingRequest> pending_;
  PendingPlan plan_;
  bool planMode_ = false;
  size_t pendingIndex_ = 0;
  size_t questionIndex_ = 0;
  std::map<std::pair<std::string, std::string>, std::vector<QuestionAnswer>> answers_;
  std::vector<unsigned char> mask_;
  std::vector<HitRegion> hits_;

  HWND replyWindow_ = nullptr;
  HWND edit_ = nullptr;
  HFONT editFont_ = nullptr;
  HBRUSH editBrush_ = nullptr;
  bool editing_ = false;
  bool editPlaceholder_ = false;
  bool suppressEditChange_ = false;
  RECT customRect_{};
  RECT contentRect_{};
  int editHeight_ = 0;
  bool editOverflow_ = false;

  bool submitting_ = false;
  std::wstring error_;
  std::wstring status_;
};
