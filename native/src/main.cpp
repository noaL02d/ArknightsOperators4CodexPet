#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <timeapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <system_error>
#include <string>
#include <thread>
#include <vector>

#include "codex_ui.h"
#include "config.h"
#include "image.h"
#include "json.h"
#include "log.h"
#include "renderer.h"
#include "card_window.h"
#include "session.h"
#include "presentation.h"
#include <chrono>
#include "spine_player.h"

namespace {

constexpr int kLoadTimer = 4;
constexpr int kTimerWatch = 2;
constexpr int kTimerLayout = 3;
constexpr UINT kSessionsChanged = WM_APP + 30;
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kUiSubmitDone = WM_APP + 25;
constexpr UINT kTrayId = 1;
constexpr float kBaseHeight = 375.0f;
constexpr float kDefaultScale = 0.56f;
constexpr double kFrameIntervalMs = 1000.0 / 60.0;

enum MenuCommand : UINT {
  kCmdToggleShow = 100,
  kCmdOpenCodex,
  kCmdFormBase,
  kCmdFormBattle,
  kCmdBaseStand,
  kCmdBaseSit,
  kCmdBaseLie,
  kCmdBattleDefault,
  kCmdBattleSkill1,
  kCmdBattleSkill2,
  kCmdBattleSkill3,
  kCmdScale50,
  kCmdScale56,
  kCmdScale70,
  kCmdScale85,
  kCmdScale100,
  kCmdScale125,
  kCmdScale150,
  kCmdScaleReset,
  kCmdToggleTop,
  kCmdToggleAutostart,
  kCmdQuit,
  kCmdRefresh,
  kCmdFolder,
  kOperatorStart = 1000,
};

struct UiSubmission {
  HWND window = nullptr;
  std::string threadId;
  std::string itemId;
  bool isPlan = false;
  std::mutex mutex;
  CodexUiResult result;
  bool finished = false;
};

struct Character {
  OperatorManifest manifest;
  SpinePlayer player;
  PetStateMachine stateMachine;
  void reset(const Config& config) {
    stateMachine.caps = manifest.caps;
    stateMachine.reset(config.form, config.baseState, config.battleState);
  }
};

struct App {
  HINSTANCE instance = nullptr;
  HWND window = nullptr;
  HMENU trayMenu = nullptr;
  HICON icon = nullptr;
  HICON smallIcon = nullptr;
  Renderer renderer;
  std::unique_ptr<Character> pet = std::make_unique<Character>();
  std::vector<OperatorInfo> operators;
  std::future<std::unique_ptr<Character>> loading;
  SessionWatcher sessionWatcher;
  SessionView sessions;
  CardWindow card;
  Texture2D* dotTexture = nullptr;
  POINT dotPosition{};
  RECT badge{};
  bool dotVisible = false;
  NotificationController notifications;
  int64_t startedAt = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch())
                          .count();
  bool notifyOnShow = false;
  Texture2D* numberTexture = nullptr;
  int number = 0;
  std::shared_ptr<UiSubmission> submission;

  Config config;
  LayoutStore layouts;
  std::wstring assetRoot;
  std::wstring configPath;
  std::wstring exePath;
  bool codexRunning = false;
  SessionMode sessionMode = SessionMode::Desktop;
  bool userHidden = false;
  bool dragging = false;
  bool dragMoved = false;
  DragMode dragMode = DragMode::None;
  POINT dragCursorStart{};
  POINT dragWindowStart{};
  POINT windowPosition{};
  int dragLastSign = 0;
  ULONGLONG lastClickTick = 0;
  ULONGLONG lastWheelTick = 0;
  double lastFrameMs = 0.0;
  float dpiScale = 1.0f;
  bool frameTimerRunning = false;
  double nextFrameMs = 0.0;
  bool quitting = false;
};

App g_app;
int snapshotFrames = 20;
std::string g_slotFilter;
bool g_reverseOrder = false;
double nowMilliseconds();

void refreshLayout(bool force = false) {
  if (auto layout = g_app.layouts.read(g_app.pet->manifest, force))
    g_app.pet->player.setLayout(std::move(*layout));
}

void saveConfig() {
  auto& config = g_app.config;
  const auto& pet = *g_app.pet;
  config.form = pet.stateMachine.form;
  config.baseState = pet.stateMachine.baseState;
  config.battleState = pet.stateMachine.battleState;
  config.operatorId = pet.manifest.id;
  persistConfig(config, g_app.configPath);
}

bool isCodexRunning() {
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return true;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  bool found = false;
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (_wcsicmp(entry.szExeFile, L"ChatGPT.exe") == 0 ||
          _wcsicmp(entry.szExeFile, L"Codex.exe") == 0) {
        found = true;
        break;
      }
    } while (Process32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return found;
}

void setAutostart(bool enabled) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
                    KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
    return;
  }
  if (enabled) {
    std::wstring command = L"\"" + g_app.exePath + L"\"";
    RegSetValueExW(key, L"ArknightsOperators4CodexPet", 0, REG_SZ,
                   reinterpret_cast<const BYTE*>(command.c_str()),
                   static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  } else {
    RegDeleteValueW(key, L"ArknightsOperators4CodexPet");
  }
  RegCloseKey(key);
}

int scaledWidth(float scale) {
  float height = kBaseHeight * scale;
  float ratio = g_app.pet->manifest.referenceWidth / g_app.pet->manifest.referenceHeight;
  return static_cast<int>(std::lround(height * ratio * g_app.dpiScale));
}

int scaledHeight(float scale) {
  return static_cast<int>(std::lround(kBaseHeight * scale * g_app.dpiScale));
}

bool applyViewportSize() {
  int width = scaledWidth(g_app.config.scale);
  int height = scaledHeight(g_app.config.scale);
  if (!g_app.renderer.resize(width, height)) return false;
  g_app.pet->player.setViewport(g_app.renderer.width(), g_app.renderer.height(), g_app.dpiScale);
  return true;
}

void clampPosition(POINT& position, int width, int height) {
  HMONITOR monitor = MonitorFromPoint(position, MONITOR_DEFAULTTONEAREST);
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, &info)) return;
  const RECT& area = info.rcWork;
  position.x = (std::max)(area.left - width + 80, (std::min)(position.x, area.right - 80));
  position.y = (std::max)(area.top - height + 80, (std::min)(position.y, area.bottom - 40));
}

void defaultPosition(POINT& position, int width, int height) {
  RECT area{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
  position.x = area.right - width - 40;
  position.y = area.bottom - height - 40;
}

void moveWindowTo(POINT position) {
  int width = scaledWidth(g_app.config.scale);
  int height = scaledHeight(g_app.config.scale);
  clampPosition(position, width, height);
  g_app.windowPosition = position;
  SetWindowPos(g_app.window, nullptr, position.x, position.y, 0, 0,
               SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOSIZE);
}

Texture2D* createDotTexture(Renderer& renderer) {
  const int size = 64;
  std::vector<unsigned char> rgba(static_cast<size_t>(size) * size * 4);
  const float half = size * 0.5f;
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      float dx = (static_cast<float>(x) + 0.5f) - half;
      float dy = (static_cast<float>(y) + 0.5f) - half;
      float d = std::sqrt(dx * dx + dy * dy) / half / 0.62f;
      float core = std::clamp((1.0f - d) / 0.10f, 0.0f, 1.0f);
      float ring =
          std::clamp((d - 1.0f) / 0.08f, 0.0f, 1.0f) * std::clamp((1.42f - d) / 0.22f, 0.0f, 1.0f);
      float alpha = std::max(core, ring * 0.90f);
      float shade = core;
      float value = 255.0f * shade + 20.0f * ring;
      auto* out = &rgba[(static_cast<size_t>(y) * size + x) * 4];
      out[0] = static_cast<unsigned char>(std::clamp(value, 0.0f, 255.0f));
      out[1] = out[0];
      out[2] = out[0];
      out[3] = static_cast<unsigned char>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
    }
  }
  return renderer.createTexture(rgba.data(), size, size);
}

Texture2D* numberTexture(int number) {
  // Small high-contrast 3x5 digits in a dark badge.
  static const unsigned digits[] = {31599, 11415, 29671, 29647, 23497,
                                    31183, 31215, 29257, 31727, 31695};
  constexpr int size = 36;
  std::vector<unsigned char> pixels(size * size * 4);
  for (int y = 0; y < size; ++y)
    for (int x = 0; x < size; ++x) {
      if ((x - 18) * (x - 18) + (y - 18) * (y - 18) > 17 * 17) continue;
      int col = (x - 4) / 4, row = (y - 8) / 4;
      bool white = false;
      if (y >= 8 && row < 5) {
        if (number < 10) col -= 2;
        if (col >= 0 && col < 7 && col != 3) {
          int d = number < 10 ? number : col < 3 ? number / 10 : number % 10;
          white = digits[d] & (1u << (14 - row * 3 - col % 4));
        }
      }
      auto* v = &pixels[(y * size + x) * 4];
      v[0] = v[1] = v[2] = white ? 255 : 26;
      v[3] = 255;
    }
  return g_app.renderer.createTexture(pixels.data(), size, size);
}

void drawDot() {
  float x = 0.0f;
  float y = 0.0f;
  g_app.dotVisible = g_app.pet->player.dotScreenPosition(x, y);
  if (!g_app.dotVisible || !g_app.dotTexture) return;
  g_app.dotPosition = {static_cast<LONG>(std::lround(x)), static_cast<LONG>(std::lround(y))};
  float size = 19.0f * g_app.dpiScale;
  float r = 0.55f;
  float g = 0.58f;
  float b = 0.65f;
  float a = 0.9f;
  if (g_app.sessions.hasWaiting) {
    r = 1.0f;
    g = 0.78f;
    b = 0.34f;
    float t = static_cast<float>(nowMilliseconds() / 1000.0);
    a = 0.82f + 0.18f * (0.5f + 0.5f * std::sin(t * 3.8f));
  } else if (g_app.sessions.hasFailed) {
    r = 1;
    g = .29f;
    b = .26f;
    a = 1;
  } else if (g_app.sessions.hasRunning) {
    r = 0.35f;
    g = 0.65f;
    b = 1.0f;
    float t = static_cast<float>(nowMilliseconds() / 1000.0);
    a = 0.72f + 0.28f * (0.5f + 0.5f * std::sin(t * 4.5f));
  } else if (g_app.sessions.hasUnread) {
    r = 0.43f;
    g = 0.91f;
    b = 0.66f;
    a = 1.0f;
  }
  float left = x - size * 0.5f;
  float top = y - size * 0.5f;
  Vertex quad[4] = {
      {left, top, 0.0f, 0.0f, r, g, b, a},
      {left + size, top, 1.0f, 0.0f, r, g, b, a},
      {left + size, top + size, 1.0f, 1.0f, r, g, b, a},
      {left, top + size, 0.0f, 1.0f, r, g, b, a},
  };
  g_app.renderer.drawQuad(g_app.dotTexture, Blend::Normal, quad);
  g_app.badge = {};
  int number = g_app.sessions.attentionCount;
  if (number > 1) {
    if (number != g_app.number) {
      g_app.renderer.dropTexture(g_app.numberTexture);
      g_app.numberTexture = numberTexture(number);
      g_app.number = number;
    }
    float d = 14 * g_app.dpiScale;
    float l = x + (x + d < g_app.renderer.width() ? 0 : -d), t = y >= d ? y - d : y;
    g_app.badge = {LONG(l), LONG(t), LONG(l + d), LONG(t + d)};
    Vertex badge[] = {{l, t, 0, 0, 1, 1, 1, 1},
                      {l + d, t, 1, 0, 1, 1, 1, 1},
                      {l + d, t + d, 1, 1, 1, 1, 1, 1},
                      {l, t + d, 0, 1, 1, 1, 1, 1}};
    if (g_app.numberTexture) g_app.renderer.drawQuad(g_app.numberTexture, Blend::Normal, badge);
  }
}

void renderFrame() {
  if (!g_app.renderer.begin()) return;
  g_app.pet->player.render(g_app.renderer);
  drawDot();
  g_app.renderer.end();
  g_app.renderer.present(g_app.window, g_app.windowPosition.x, g_app.windowPosition.y);
}

POINT dotScreenPoint() {
  return POINT{g_app.windowPosition.x + g_app.dotPosition.x,
               g_app.windowPosition.y + g_app.dotPosition.y};
}

bool computeCardPosition(int& x, int& y) {
  int width = g_app.card.width();
  int height = g_app.card.height();
  if (width <= 0 || height <= 0) return false;
  float centerClient = 0.0f;
  float lineClient = 0.0f;
  if (!g_app.pet->player.cardAnchor(centerClient, lineClient)) return false;
  POINT anchor{g_app.windowPosition.x + static_cast<LONG>(std::lround(centerClient)),
               g_app.windowPosition.y + static_cast<LONG>(std::lround(lineClient))};
  const auto point = placeCard(anchor, width, height, g_app.dpiScale);
  x = point.x;
  y = point.y;
  return true;
}

void positionCardWindow() {
  if (!g_app.card.hwnd()) return;
  int x = 0;
  int y = 0;
  if (!computeCardPosition(x, y)) return;
  g_app.card.show(x, y);
}

void followCard() {
  if (!g_app.card.visible() || (!g_app.dragging && g_app.card.interacting())) return;
  int targetX = 0;
  int targetY = 0;
  if (!computeCardPosition(targetX, targetY)) return;
  RECT current{};
  GetWindowRect(g_app.card.hwnd(), &current);
  if (current.left != targetX || current.top != targetY) {
    g_app.card.moveTo(targetX, targetY);
  }
}

void syncCard() {
  const auto& messages = g_app.sessions.visible;
  const auto& pending = g_app.sessions.pending;
  const auto& plans = g_app.sessions.plans;
  const bool canShow = !g_app.userHidden && g_app.codexRunning;
  if (messages.empty() && pending.empty() && plans.empty()) {
    if (g_app.card.visible()) g_app.card.hide();
    g_app.notifyOnShow = false;
    return;
  }
  bool important = g_app.notifications.update(g_app.sessions, g_app.startedAt);
  if (!canShow) {
    g_app.notifyOnShow |= important;
    return;
  }
  important |= g_app.notifyOnShow;
  g_app.notifyOnShow = false;
  if (!important && !g_app.card.visible()) return;
  bool keepList = g_app.card.visible() && g_app.card.showingList() && !important;
  // A completion from another thread must not reopen an old plan.
  const bool latestPlan =
      !plans.empty() && std::none_of(messages.begin(), messages.end(), [&](const auto& m) {
        return (m.status == SessionStatus::Done || m.status == SessionStatus::Failed) &&
               m.completedAt > plans.front().completedAt;
      });
  if (!pending.empty() && !keepList &&
      !(g_app.card.currentPlan() && !plans.empty() && g_app.card.interacting())) {
    g_app.card.setPending(pending, g_app.dpiScale, true);
  } else if (!plans.empty() && !keepList &&
             (latestPlan || (g_app.card.currentPlan() && g_app.card.interacting()))) {
    auto selected = plans.begin();
    if (auto current = g_app.card.currentPlan(); current && g_app.card.interacting())
      for (auto it = plans.begin(); it != plans.end(); ++it)
        if (it->planId == current->planId && it->threadId == current->threadId) selected = it;
    g_app.card.setPlan(*selected, g_app.dpiScale);
  } else
    g_app.card.setMessages(messages, g_app.dpiScale);
  if (!g_app.card.visible() || !g_app.card.interacting()) positionCardWindow();
}

void toggleCard() {
  if (g_app.card.visible()) {
    g_app.card.hide();
    return;
  }
  const auto& pending = g_app.sessions.pending;
  if (!pending.empty()) {
    g_app.card.setPending(pending, g_app.dpiScale, true);
    positionCardWindow();
    return;
  }
  if (!g_app.sessions.plans.empty() && g_app.sessions.visible.size() == 1) {
    g_app.card.setPlan(g_app.sessions.plans.front(), g_app.dpiScale);
    positionCardWindow();
    return;
  }

  g_app.card.setMessages(g_app.sessions.visible, g_app.dpiScale);
  positionCardWindow();
}

int pendingIndexForThread(const std::string& threadId) {
  const auto& pending = g_app.sessions.pending;
  for (size_t i = 0; i < pending.size(); ++i) {
    if (pending[i].threadId == threadId) return static_cast<int>(i);
  }
  return -1;
}

void startUiSubmission(const std::string& threadId, const std::string& itemId, bool isPlan,
                       std::function<void(CodexUiResult&)> submit) {
  auto submission = std::make_shared<UiSubmission>();
  submission->window = g_app.window;
  submission->threadId = threadId;
  submission->itemId = itemId;
  submission->isPlan = isPlan;
  try {
    std::thread([submission, submit = std::move(submit)] {
      CodexUiResult result;
      submit(result);
      std::lock_guard<std::mutex> lock(submission->mutex);
      submission->result = std::move(result);
      submission->finished = true;
      if (submission->window) PostMessageW(submission->window, kUiSubmitDone, 0, 0);
    }).detach();
  } catch (const std::system_error&) {
    g_app.card.setSubmissionResult(false, L"无法启动提交，请打开 Codex 确认");
    return;
  }
  g_app.submission = std::move(submission);
  g_app.card.setSubmitting(true);
}

void startQuestionSubmission() {
  const PendingRequest* request = g_app.card.currentRequest();
  if (!request) {
    g_app.card.setSubmissionResult(false, L"没有待回答的问题");
    return;
  }
  if (g_app.submission) {
    g_app.card.setSubmissionResult(false, L"已有提交正在处理");
    return;
  }
  std::vector<QuestionAnswer> answers = g_app.card.currentAnswers();
  if (answers.size() != request->questions.size()) {
    g_app.card.setSubmissionResult(false, L"回答数量与问题数量不一致");
    return;
  }
  for (const QuestionAnswer& answer : answers) {
    if (!answer.answered()) {
      g_app.card.setSubmissionResult(false, L"还有未回答的题目");
      return;
    }
  }
  startUiSubmission(request->threadId, request->callId, false,
                    [request = *request, answers = std::move(answers)](CodexUiResult& result) {
                      codexUiSubmit(request, answers, result);
                    });
}

void startPlanSubmission(bool implement) {
  const PendingPlan* plan = g_app.card.currentPlan();
  if (!plan) return;
  if (g_app.submission) {
    g_app.card.setSubmissionResult(false, L"已有提交正在处理");
    return;
  }
  const auto answers = g_app.card.currentAnswers();
  const std::string revision = answers.empty() ? std::string() : answers[0].custom;
  if (!implement && revision.empty()) {
    g_app.card.setSubmissionResult(false, L"请输入修改意见");
    return;
  }
  startUiSubmission(plan->threadId, plan->planId, true,
                    [plan = *plan, revision, implement](CodexUiResult& result) {
                      codexUiPlanAction(plan, revision, implement, result);
                    });
}

double nowMilliseconds() {
  static LARGE_INTEGER frequency = [] {
    LARGE_INTEGER value{};
    QueryPerformanceFrequency(&value);
    return value;
  }();
  LARGE_INTEGER counter{};
  QueryPerformanceCounter(&counter);
  return static_cast<double>(counter.QuadPart) * 1000.0 / static_cast<double>(frequency.QuadPart);
}

void updateFrameTimer() {
  bool visible = g_app.codexRunning && !g_app.userHidden;
  if (visible && !g_app.frameTimerRunning) {
    timeBeginPeriod(1);
    g_app.lastFrameMs = nowMilliseconds();
    g_app.nextFrameMs = g_app.lastFrameMs + kFrameIntervalMs;
    g_app.frameTimerRunning = true;
  } else if (!visible && g_app.frameTimerRunning) {
    timeEndPeriod(1);
    g_app.frameTimerRunning = false;
  }
}

void updateVisibility() {
  bool visible = g_app.codexRunning && !g_app.userHidden;
  if (visible) {
    ShowWindow(g_app.window, SW_SHOWNOACTIVATE);
    SetWindowPos(g_app.window, g_app.config.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST,
                 g_app.windowPosition.x, g_app.windowPosition.y, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE);
    renderFrame();
    syncCard();
  } else {
    ShowWindow(g_app.window, SW_HIDE);
    g_app.card.hide();
  }
  updateFrameTimer();
}

void playPlan(PetPlan plan) { g_app.pet->player.play(plan); }

void applyScale(float scale, POINT anchorScreen, bool fromCursor) {
  float next = (std::min)(2.0f, (std::max)(0.4f, scale));
  const float previousScale = g_app.config.scale;
  POINT oldPosition = g_app.windowPosition;
  int oldWidth = scaledWidth(g_app.config.scale);
  int oldHeight = scaledHeight(g_app.config.scale);
  bool inside = anchorScreen.x >= oldPosition.x && anchorScreen.x <= oldPosition.x + oldWidth &&
                anchorScreen.y >= oldPosition.y && anchorScreen.y <= oldPosition.y + oldHeight;
  float worldX = 0.0f;
  float worldY = 0.0f;
  if (fromCursor && inside) {
    g_app.pet->player.screenToWorld(static_cast<float>(anchorScreen.x - oldPosition.x),
                                    static_cast<float>(anchorScreen.y - oldPosition.y), worldX,
                                    worldY);
  }
  g_app.config.scale = next;
  int newWidth = scaledWidth(next);
  int newHeight = scaledHeight(next);
  POINT position = oldPosition;
  if (!applyViewportSize()) {
    g_app.config.scale = previousScale;
    applyViewportSize();
    return;
  }
  if (fromCursor && inside) {
    float screenX = 0.0f;
    float screenY = 0.0f;
    g_app.pet->player.worldToScreen(worldX, worldY, screenX, screenY);
    position.x = static_cast<LONG>(std::lround(anchorScreen.x - screenX));
    position.y = static_cast<LONG>(std::lround(anchorScreen.y - screenY));
  } else {
    position.x = oldPosition.x + (oldWidth - newWidth) / 2;
    position.y = oldPosition.y + (oldHeight - newHeight);
  }
  g_app.windowPosition = position;
  clampPosition(g_app.windowPosition, newWidth, newHeight);
  SetWindowPos(g_app.window, nullptr, g_app.windowPosition.x, g_app.windowPosition.y, newWidth,
               newHeight, SWP_NOZORDER | SWP_NOACTIVATE);
  if (g_app.dragging) {
    GetCursorPos(&g_app.dragCursorStart);
    g_app.dragWindowStart = g_app.windowPosition;
  }
  renderFrame();
  g_app.config.x = g_app.windowPosition.x;
  g_app.config.y = g_app.windowPosition.y;
  saveConfig();
}

void openCodex(const std::string& threadId = std::string()) {
  std::wstring url =
      threadId.empty() ? std::wstring(L"codex://launch") : widen("codex://threads/" + threadId);
  ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

HICON createIconFromPng(const std::wstring& path, int size) {
  std::vector<unsigned char> rgba;
  int width = 0;
  int height = 0;
  if (!loadImageRGBA(path, rgba, width, height) || width <= 0 || height <= 0) return nullptr;
  BITMAPV5HEADER header{};
  header.bV5Size = sizeof(header);
  header.bV5Width = size;
  header.bV5Height = -size;
  header.bV5Planes = 1;
  header.bV5BitCount = 32;
  header.bV5Compression = BI_BITFIELDS;
  header.bV5RedMask = 0x00FF0000;
  header.bV5GreenMask = 0x0000FF00;
  header.bV5BlueMask = 0x000000FF;
  header.bV5AlphaMask = 0xFF000000;
  void* bits = nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&header), DIB_RGB_COLORS,
                                   &bits, nullptr, 0);
  if (!color || !bits) {
    if (color) DeleteObject(color);
    DeleteDC(dc);
    return nullptr;
  }
  auto* destination = static_cast<unsigned char*>(bits);
  for (int y = 0; y < size; ++y) {
    for (int x = 0; x < size; ++x) {
      int sx = x * width / size;
      int sy = y * height / size;
      const unsigned char* src = rgba.data() + (static_cast<size_t>(sy) * width + sx) * 4;
      unsigned char* dst = destination + (static_cast<size_t>(y) * size + x) * 4;
      unsigned int alpha = src[3];
      dst[0] = static_cast<unsigned char>(src[2] * alpha / 255);
      dst[1] = static_cast<unsigned char>(src[1] * alpha / 255);
      dst[2] = static_cast<unsigned char>(src[0] * alpha / 255);
      dst[3] = static_cast<unsigned char>(alpha);
    }
  }
  HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
  ICONINFO info{};
  info.fIcon = TRUE;
  info.hbmColor = color;
  info.hbmMask = mask;
  HICON icon = CreateIconIndirect(&info);
  DeleteObject(mask);
  DeleteObject(color);
  DeleteDC(dc);
  return icon;
}

void updateTrayIcon(DWORD action) {
  NOTIFYICONDATAW tray{};
  tray.cbSize = sizeof(tray);
  tray.hWnd = g_app.window;
  tray.uID = kTrayId;
  tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  tray.uCallbackMessage = kTrayMessage;
  tray.hIcon = g_app.icon ? g_app.icon : LoadIconW(nullptr, IDI_APPLICATION);
  wcsncpy(tray.szTip, (widen(g_app.pet->manifest.name) + L" · Codex Pet").c_str(), 127);
  Shell_NotifyIconW(action, &tray);
}

std::unique_ptr<Character> prepareOperator(const std::string& id, Config config, bool restore) {
  auto next = std::make_unique<Character>();
  if (!loadOperatorManifest(g_app.assetRoot, id, next->manifest)) return {};
  if (restore) {
    config.form = Form::Base;
    config.baseState = BaseState::Stand;
    config.battleState = BattleState::Default;
    loadConfig(config, profileDir(id) + L"\\state.json", true);
  }
  if (!next->player.load(g_app.renderer, next->manifest, config.form)) return {};
  next->reset(config);
  return next;
}

bool activateOperator(std::unique_ptr<Character> next) {
  if (!next) return false;
  next->player.setOnIdle([] { g_app.pet->stateMachine.markIdle(); });
  saveConfig();
  const int oldWidth = g_app.renderer.width();
  g_app.pet.swap(next);
  if (!applyViewportSize()) {
    g_app.pet.swap(next);
    applyViewportSize();
    return false;
  }
  refreshLayout(true);
  g_app.pet->player.play(g_app.pet->stateMachine.idlePlan());
  g_app.pet->player.update(0);
  g_app.windowPosition.x += (oldWidth - g_app.renderer.width()) / 2;
  clampPosition(g_app.windowPosition, g_app.renderer.width(), g_app.renderer.height());
  SetWindowPos(g_app.window, nullptr, g_app.windowPosition.x, g_app.windowPosition.y,
               g_app.renderer.width(), g_app.renderer.height(), SWP_NOACTIVATE | SWP_NOZORDER);
  g_app.config.x = g_app.windowPosition.x;
  g_app.config.y = g_app.windowPosition.y;
  auto oldSmall = g_app.smallIcon;
  g_app.smallIcon = createIconFromPng(g_app.pet->manifest.avatarPath, 16);
  SendMessageW(g_app.window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_app.smallIcon));
  if (oldSmall) DestroyIcon(oldSmall);
  auto oldIcon = g_app.icon;
  g_app.icon = createIconFromPng(g_app.pet->manifest.avatarPath, 32);
  SendMessageW(g_app.window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_app.icon));
  updateTrayIcon(NIM_MODIFY);
  if (oldIcon) DestroyIcon(oldIcon);
  if (g_app.frameTimerRunning) renderFrame();
  followCard();
  saveConfig();
  return true;
}

void showTrayMenu(HWND window) {
  HMENU menu = CreatePopupMenu();
  AppendMenuW(menu, MF_STRING, kCmdToggleShow, g_app.userHidden ? L"显示宠物" : L"隐藏宠物");
  AppendMenuW(menu, MF_STRING, kCmdOpenCodex, L"打开 Codex");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  auto& sm = g_app.pet->stateMachine;
  HMENU operators = CreatePopupMenu();
  for (size_t i = 0; i < g_app.operators.size(); ++i) {
    auto& op = g_app.operators[i];
    AppendMenuW(operators, MF_STRING | (op.id == g_app.pet->manifest.id ? MF_CHECKED : 0),
                kOperatorStart + i, widen(op.name).c_str());
  }
  AppendMenuW(operators, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(operators, MF_STRING, kCmdRefresh, L"重新扫描");
  AppendMenuW(operators, MF_STRING, kCmdFolder, L"打开干员目录");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(operators), L"干员");
  HMENU forms = CreatePopupMenu(), states = CreatePopupMenu();
  for (auto f : {Form::Base, Form::Battle})
    if (sm.caps.first(f) >= 0)
      AppendMenuW(forms, MF_STRING | (sm.form == f ? MF_CHECKED : 0), kCmdFormBase + int(f),
                  f == Form::Base ? L"基建" : L"战斗");
  const wchar_t* labels[] = {L"站", L"坐", L"躺", L"默认", L"技能一", L"技能二", L"技能三"};
  for (int i = 0; i < 7; ++i)
    if (sm.caps.has(i) && (i < 3) == (sm.form == Form::Base))
      AppendMenuW(states, MF_STRING | (sm.index(sm.form) == i ? MF_CHECKED : 0), kCmdBaseStand + i,
                  labels[i]);
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(forms), L"形态");
  AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(states), L"状态");
  {
    HMENU size = CreatePopupMenu();
    AppendMenuW(size, MF_STRING, kCmdScale50, L"50%");
    AppendMenuW(size, MF_STRING, kCmdScale56, L"56%");
    AppendMenuW(size, MF_STRING, kCmdScale70, L"70%");
    AppendMenuW(size, MF_STRING, kCmdScale85, L"85%");
    AppendMenuW(size, MF_STRING, kCmdScale100, L"100%");
    AppendMenuW(size, MF_STRING, kCmdScale125, L"125%");
    AppendMenuW(size, MF_STRING, kCmdScale150, L"150%");
    AppendMenuW(size, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(size, MF_STRING, kCmdScaleReset, L"恢复 56%");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(size), L"大小");
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING | (g_app.config.alwaysOnTop ? MF_CHECKED : 0), kCmdToggleTop,
              L"始终置顶");
  if (g_app.sessionMode != SessionMode::Plugin)
    AppendMenuW(menu, MF_STRING | (g_app.config.autostart ? MF_CHECKED : 0), kCmdToggleAutostart,
                L"随 Windows 启动");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, kCmdQuit, L"退出");

  POINT cursor{};
  GetCursorPos(&cursor);
  SetForegroundWindow(window);
  UINT command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, cursor.x,
                                cursor.y, 0, window, nullptr);
  PostMessageW(window, WM_NULL, 0, 0);
  DestroyMenu(menu);
  if (!command) return;
  if (command >= kOperatorStart && command - kOperatorStart < g_app.operators.size()) {
    if (!g_app.loading.valid()) {
      saveConfig();
      try {
        g_app.loading =
            std::async(std::launch::async, prepareOperator,
                       g_app.operators[command - kOperatorStart].id, g_app.config, true);
        SetTimer(window, kLoadTimer, 16, nullptr);
      } catch (const std::exception&) {
        MessageBoxW(window, L"无法启动加载线程，已保留当前干员。", L"Codex Pet", MB_ICONWARNING);
      }
    }
    return;
  }
  if (command == kCmdRefresh) {
    g_app.operators = scanOperators(g_app.assetRoot);
    PostMessageW(window, kTrayMessage, 0, WM_RBUTTONUP);
    return;
  }
  if (command == kCmdFolder) {
    ShellExecuteW(nullptr, L"open", (g_app.assetRoot + L"\\operators").c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
    return;
  }
  if (command >= kCmdBaseStand && command <= kCmdBattleSkill3) {
    playPlan(g_app.pet->stateMachine.select(command - kCmdBaseStand));
    saveConfig();
    return;
  }

  POINT anchor = g_app.windowPosition;
  anchor.x += scaledWidth(g_app.config.scale) / 2;
  anchor.y += scaledHeight(g_app.config.scale) / 2;
  switch (command) {
    case kCmdToggleShow:
      g_app.userHidden = !g_app.userHidden;
      updateVisibility();
      break;
    case kCmdOpenCodex:
      openCodex();
      break;
    case kCmdFormBase:
      playPlan(g_app.pet->stateMachine.setForm(Form::Base));
      saveConfig();
      break;
    case kCmdFormBattle:
      playPlan(g_app.pet->stateMachine.setForm(Form::Battle));
      saveConfig();
      break;
    case kCmdScale50:
      applyScale(0.50f, anchor, false);
      break;
    case kCmdScale56:
      applyScale(0.56f, anchor, false);
      break;
    case kCmdScale70:
      applyScale(0.70f, anchor, false);
      break;
    case kCmdScale85:
      applyScale(0.85f, anchor, false);
      break;
    case kCmdScale100:
      applyScale(1.00f, anchor, false);
      break;
    case kCmdScale125:
      applyScale(1.25f, anchor, false);
      break;
    case kCmdScale150:
      applyScale(1.50f, anchor, false);
      break;
    case kCmdScaleReset:
      applyScale(kDefaultScale, anchor, false);
      break;
    case kCmdToggleTop:
      g_app.config.alwaysOnTop = !g_app.config.alwaysOnTop;
      SetWindowPos(g_app.window, g_app.config.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0,
                   0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      saveConfig();
      break;
    case kCmdToggleAutostart:
      g_app.config.autostart = !g_app.config.autostart;
      setAutostart(g_app.config.autostart);
      saveConfig();
      break;
    case kCmdQuit:
      PostMessageW(window, WM_CLOSE, 0, 0);
      break;
    default:
      break;
  }
}

void onPointerDown(HWND window, LPARAM lParam) {
  int x = GET_X_LPARAM(lParam);
  int y = GET_Y_LPARAM(lParam);
  if (!g_app.pet->player.hitTest(static_cast<float>(x), static_cast<float>(y))) return;
  g_app.dragging = true;
  g_app.dragMoved = false;
  g_app.dragMode = DragMode::None;
  g_app.dragLastSign = 0;
  GetCursorPos(&g_app.dragCursorStart);
  g_app.dragWindowStart = g_app.windowPosition;
  SetCapture(window);
}

void onPointerMove(HWND window, LPARAM lParam) {
  int x = GET_X_LPARAM(lParam);
  int y = GET_Y_LPARAM(lParam);
  if (!g_app.dragging) {
    bool over = g_app.pet->player.hitTest(static_cast<float>(x), static_cast<float>(y));
    SetCursor(LoadCursorW(nullptr, over ? IDC_HAND : IDC_ARROW));
    return;
  }
  POINT cursor{};
  GetCursorPos(&cursor);
  int dx = cursor.x - g_app.dragCursorStart.x;
  int dy = cursor.y - g_app.dragCursorStart.y;
  if (!g_app.dragMoved && std::abs(dx) + std::abs(dy) > 3) {
    g_app.dragMoved = true;
    PetPlan plan = g_app.pet->stateMachine.dragStart();
    g_app.dragMode = plan.dragMode;
    playPlan(plan);
    SetCursor(LoadCursorW(nullptr, plan.dragMode == DragMode::None ? IDC_ARROW : IDC_SIZEALL));
  }
  if (!g_app.dragMoved || g_app.dragMode == DragMode::None) return;
  if (std::abs(dx) >= 2) {
    int sign = dx > 0 ? 1 : -1;
    if (sign != g_app.dragLastSign) {
      g_app.dragLastSign = sign;
      g_app.pet->player.setFacing(sign);
    }
  }
  POINT target{g_app.dragWindowStart.x + dx, g_app.dragWindowStart.y + dy};
  moveWindowTo(target);
}

void onPointerUp(bool captureLost) {
  if (!g_app.dragging) return;
  g_app.dragging = false;
  if (!captureLost) ReleaseCapture();
  if (g_app.dragMoved) {
    playPlan(g_app.pet->stateMachine.dragEnd());
    g_app.config.x = g_app.windowPosition.x;
    g_app.config.y = g_app.windowPosition.y;
    saveConfig();
    SetCursor(LoadCursorW(nullptr, IDC_HAND));
    return;
  }
  if (captureLost) return;
  ULONGLONG now = GetTickCount64();
  if (g_app.lastClickTick && now - g_app.lastClickTick < 300) {
    g_app.lastClickTick = 0;
    openCodex();
    return;
  }
  g_app.lastClickTick = now;
  playPlan(g_app.pet->stateMachine.click());
}

LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_NCHITTEST: {
      POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
      ScreenToClient(window, &point);
      if (g_app.dotVisible) {
        float dx = static_cast<float>(point.x - g_app.dotPosition.x);
        float dy = static_cast<float>(point.y - g_app.dotPosition.y);
        float radius = 12.0f * g_app.dpiScale;
        if (dx * dx + dy * dy <= radius * radius || PtInRect(&g_app.badge, point)) return HTCLIENT;
      }
      if (!g_app.pet->player.hitTest(static_cast<float>(point.x), static_cast<float>(point.y))) {
        return HTTRANSPARENT;
      }
      return HTCLIENT;
    }
    case WM_LBUTTONDOWN:
      if (g_app.dotVisible) {
        int x = GET_X_LPARAM(lParam);
        int y = GET_Y_LPARAM(lParam);
        float dx = static_cast<float>(x - g_app.dotPosition.x);
        float dy = static_cast<float>(y - g_app.dotPosition.y);
        float radius = 12.0f * g_app.dpiScale;
        if (dx * dx + dy * dy <= radius * radius || PtInRect(&g_app.badge, POINT{x, y})) {
          PETLOG("pet: dot click\n");
          toggleCard();
          return 0;
        }
      }
      onPointerDown(window, lParam);
      return 0;
    case WM_MOUSEMOVE:
      onPointerMove(window, lParam);
      return 0;
    case WM_LBUTTONUP:
      onPointerUp(false);
      return 0;
    case WM_CAPTURECHANGED:
      onPointerUp(true);
      return 0;
    case WM_MBUTTONDOWN: {
      int x = GET_X_LPARAM(lParam);
      int y = GET_Y_LPARAM(lParam);
      if (g_app.pet->player.hitTest(static_cast<float>(x), static_cast<float>(y))) {
        POINT cursor{};
        GetCursorPos(&cursor);
        applyScale(kDefaultScale, cursor, true);
      }
      return 0;
    }
    case WM_MOUSEWHEEL: {
      if (!g_app.dragging) return 0;
      int delta = GET_WHEEL_DELTA_WPARAM(wParam);
      ULONGLONG now = GetTickCount64();
      if (now - g_app.lastWheelTick < 100) return 0;
      g_app.lastWheelTick = now;
      POINT cursor{};
      GetCursorPos(&cursor);
      applyScale(g_app.config.scale + (delta > 0 ? 0.06f : -0.06f), cursor, true);
      return 0;
    }
    case WM_XBUTTONDOWN: {
      if (g_app.pet->stateMachine.busy) return TRUE;
      WORD button = GET_XBUTTON_WPARAM(wParam);
      playPlan(button == XBUTTON1 ? g_app.pet->stateMachine.cycleState()
                                  : g_app.pet->stateMachine.toggleForm());
      g_app.config.form = g_app.pet->stateMachine.form;
      g_app.config.baseState = g_app.pet->stateMachine.baseState;
      g_app.config.battleState = g_app.pet->stateMachine.battleState;
      saveConfig();
      return TRUE;
    }
    case WM_RBUTTONUP: {
      int x = GET_X_LPARAM(lParam);
      int y = GET_Y_LPARAM(lParam);
      if (g_app.pet->player.hitTest(static_cast<float>(x), static_cast<float>(y))) {
        showTrayMenu(window);
      }
      return 0;
    }
    case CardWindow::kDismiss:
      g_app.card.hide();
      return 0;
    case kSessionsChanged: {
      if (!g_app.sessionWatcher.takeLatest(g_app.sessions)) return 0;
      if (g_app.sessionMode == SessionMode::Plugin && !g_app.sessions.hookActive) {
        PostMessageW(window, WM_CLOSE, 0, 0);
      } else if (g_app.sessions.hookActive && !g_app.codexRunning) {
        g_app.codexRunning = true;
        updateVisibility();
      } else {
        syncCard();
      }
      return 0;
    }
    case WM_TIMER:
      if (wParam == kLoadTimer && g_app.loading.valid() && !g_app.dragging &&
          g_app.loading.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        KillTimer(window, kLoadTimer);
        bool ok = false;
        try {
          ok = activateOperator(g_app.loading.get());
        } catch (const std::exception&) {
        }
        if (!ok)
          MessageBoxW(window, L"无法加载干员。请检查模型、贴图和待机动作。已保留上一位干员。",
                      L"Codex Pet", MB_ICONWARNING);
        return 0;
      }
      if (wParam == kTimerWatch) {
        bool running = g_app.sessions.hookActive || isCodexRunning();
        if (running != g_app.codexRunning) {
          g_app.codexRunning = running;
          updateVisibility();
        }
        return 0;
      }
      if (wParam == kTimerLayout) {
        refreshLayout();

        return 0;
      }
      break;
    case WM_DPICHANGED: {
      g_app.dpiScale = static_cast<float>(LOWORD(wParam)) / USER_DEFAULT_SCREEN_DPI;
      if (g_app.renderer.width() == 0) return 0;
      const auto& suggested = *reinterpret_cast<const RECT*>(lParam);
      g_app.windowPosition = {suggested.left, suggested.top};
      const int width = scaledWidth(g_app.config.scale);
      const int height = scaledHeight(g_app.config.scale);
      const bool resized = applyViewportSize();
      g_app.card.setDpiScale(g_app.dpiScale);
      SetWindowPos(window, nullptr, suggested.left, suggested.top, width, height,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      if (g_app.dragging) {
        GetCursorPos(&g_app.dragCursorStart);
        g_app.dragWindowStart = g_app.windowPosition;
      }
      if (resized && g_app.frameTimerRunning) renderFrame();
      followCard();
      return 0;
    }
    case WM_MOVE:
      followCard();
      return 0;
    case CardWindow::kRowClick: {
      int index = static_cast<int>(wParam);
      const auto messages = g_app.card.messages();
      if (index >= 0 && index < static_cast<int>(messages.size())) {
        const int pendingIndex = pendingIndexForThread(messages[index].threadId);
        if (pendingIndex >= 0) {
          g_app.card.setPending(g_app.sessions.pending, g_app.dpiScale, true);
          g_app.card.showPending(static_cast<size_t>(pendingIndex));
          positionCardWindow();
          return 0;
        }
        for (const auto& plan : g_app.sessions.plans)
          if (plan.threadId == messages[index].threadId) {
            g_app.card.setPlan(plan, g_app.dpiScale);
            positionCardWindow();
            return 0;
          }
        openCodex(messages[index].threadId);
        g_app.card.hide();
      }
      return 0;
    }
    case CardWindow::kOpenThread: {
      const PendingRequest* request = g_app.card.currentRequest();
      if (request) openCodex(request->threadId);
      return 0;
    }
    case CardWindow::kShowList:
      g_app.card.setMessages(g_app.sessions.visible, g_app.dpiScale);
      if (g_app.card.visible()) positionCardWindow();
      return 0;
    case CardWindow::kSubmitQuestion:
      startQuestionSubmission();
      return 0;
    case CardWindow::kSubmitPlan:
      startPlanSubmission(wParam != 0);
      return 0;
    case kUiSubmitDone: {
      const auto submission = g_app.submission;
      if (!submission) return 0;
      CodexUiResult result;
      {
        std::lock_guard<std::mutex> lock(submission->mutex);
        if (!submission->finished) return 0;
        result = std::move(submission->result);
      }
      g_app.submission.reset();
      const PendingRequest* current = g_app.card.currentRequest();
      const PendingPlan* currentPlan = g_app.card.currentPlan();
      if ((submission->isPlan && currentPlan && currentPlan->threadId == submission->threadId &&
           currentPlan->planId == submission->itemId) ||
          (!submission->isPlan && current && current->threadId == submission->threadId &&
           current->callId == submission->itemId)) {
        g_app.card.setSubmissionResult(result.ok, result.message);
      }
      return 0;
    }
    case kTrayMessage:
      if (LOWORD(lParam) == WM_LBUTTONUP) {
        g_app.userHidden = !g_app.userHidden;
        updateVisibility();
      } else if (LOWORD(lParam) == WM_RBUTTONUP) {
        showTrayMenu(window);
      }
      return 0;
    case WM_CLOSE:
      g_app.quitting = true;
      DestroyWindow(window);
      return 0;
    case WM_DESTROY:
      KillTimer(window, kTimerWatch);
      KillTimer(window, kTimerLayout);
      if (g_app.submission) {
        std::lock_guard<std::mutex> lock(g_app.submission->mutex);
        g_app.submission->window = nullptr;
      }
      g_app.card.destroy();
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}

int benchmarkFrames = 0;
bool updateOnly = false;
std::string actionKey;
bool leftFacing = false, snapshotDot = false, tracePlacement = false;
int runSnapshot(const std::wstring& outputPath) {
  PETLOG("pet: snapshot form=%d base=%d battle=%d scale=%.2f\n",
         static_cast<int>(g_app.config.form), static_cast<int>(g_app.config.baseState),
         static_cast<int>(g_app.config.battleState), g_app.config.scale);
  if (!g_app.renderer.init()) return 2;
  if (!g_app.pet->player.load(g_app.renderer, g_app.pet->manifest, g_app.config.form)) return 3;
  g_app.pet->player.setSlotFilter(g_slotFilter);
  g_app.pet->player.setReverseOrder(g_reverseOrder);
  if (!applyViewportSize()) return 4;
  g_app.pet->reset(g_app.config);
  g_app.pet->player.play(g_app.pet->stateMachine.idlePlan());
  if (leftFacing) g_app.pet->player.setFacing(-1);
  g_app.pet->player.update(0);
  if (!actionKey.empty()) {
    auto& sm = g_app.pet->stateMachine;
    if (actionKey == "click")
      g_app.pet->player.play(sm.click());
    else if (actionKey == "drag")
      g_app.pet->player.play(sm.dragStart());
    else if (actionKey == "toggle")
      g_app.pet->player.play(sm.toggleForm());
    else if (g_app.pet->manifest.animations[int(sm.form)].count(actionKey)) {
      auto preview = sm.idlePlan();
      preview.steps.back().anim = actionKey;
      g_app.pet->player.play(preview);
    } else
      return 5;
  }
  for (int i = 0; i < snapshotFrames; ++i) {
    g_app.pet->player.update(1.0f / 30.0f);
    if (tracePlacement && i + 1 < snapshotFrames) g_app.pet->player.printPlacement();
  }
  if (benchmarkFrames) {
    std::vector<double> times;
    times.reserve(benchmarkFrames);
    for (int i = -120; i < benchmarkFrames; ++i) {
      const auto start = nowMilliseconds();
      g_app.pet->player.update(1.f / 60);
      if (!updateOnly) {
        if (!g_app.renderer.begin()) return 4;
        g_app.pet->player.render(g_app.renderer);
        if (!g_app.renderer.end()) return 4;
      }
      if (i >= 0) times.push_back(nowMilliseconds() - start);
    }
    std::sort(times.begin(), times.end());
    printf("%s frames=%d p50=%.4fms p95=%.4fms p99=%.4fms\n",
           updateOnly ? "update" : "offscreen+readback", benchmarkFrames, times[times.size() / 2],
           times[times.size() * 95 / 100], times[times.size() * 99 / 100]);
    return 0;
  }
  if (!g_app.renderer.begin()) return 4;
  g_app.pet->player.render(g_app.renderer);
  g_app.pet->player.printPlacement();
  if (snapshotDot) {
    g_app.dotTexture = createDotTexture(g_app.renderer);
    g_app.sessions.hasWaiting = true;
    drawDot();
  }
  if (!g_app.renderer.end() || !g_app.renderer.savePng(outputPath)) return 4;
  g_app.pet->player.shutdown();
  g_app.renderer.shutdown();
  return 0;
}

void printPlan(const char* label, const PetPlan& plan) {
  printf("%-28s busy=%d drag=%d:", label, plan.busy ? 1 : 0, static_cast<int>(plan.dragMode));
  for (const Step& step : plan.steps) {
    printf(" %s/%s%s", step.model == Form::Base ? "base" : "battle", step.anim.c_str(),
           step.loop ? "(loop)" : "");
  }
  printf("\n");
}

void testPlan(PetStateMachine& sm, const char* label, PetPlan plan) {
  printPlan(label, plan);
  sm.markIdle();
}

bool runSelfTest() {
  PetStateMachine sm;
  sm.caps = g_app.pet->manifest.caps;
  sm.reset(Form::Base, BaseState::Stand, BattleState::Default);
  const auto idle = sm.idlePlan();
  testPlan(sm, "base idle", idle);
  testPlan(sm, "base click", sm.click());
  testPlan(sm, "base drag start", sm.dragStart());
  testPlan(sm, "base drag end", sm.dragEnd());
  testPlan(sm, "base -> sit", sm.setBaseState(BaseState::Sit));
  testPlan(sm, "base -> lie", sm.setBaseState(BaseState::Lie));
  testPlan(sm, "base -> stand", sm.setBaseState(BaseState::Stand));
  testPlan(sm, "form -> battle(default)", sm.setForm(Form::Battle));
  testPlan(sm, "battle click(default)", sm.click());
  testPlan(sm, "battle drag start(default)", sm.dragStart());
  testPlan(sm, "battle drag end(default)", sm.dragEnd());
  testPlan(sm, "state -> skill1", sm.setBattleState(BattleState::Skill1));
  testPlan(sm, "battle click(skill1)", sm.click());
  testPlan(sm, "battle drag start(skill1)", sm.dragStart());
  testPlan(sm, "state -> skill2", sm.setBattleState(BattleState::Skill2));
  testPlan(sm, "battle drag start(skill2)", sm.dragStart());
  testPlan(sm, "battle drag end(skill2)", sm.dragEnd());
  testPlan(sm, "battle click(skill2)", sm.click());
  testPlan(sm, "state -> skill3", sm.setBattleState(BattleState::Skill3));
  testPlan(sm, "battle drag start(skill3)", sm.dragStart());
  testPlan(sm, "battle drag end(skill3)", sm.dragEnd());
  testPlan(sm, "battle click(skill3)", sm.click());
  testPlan(sm, "state -> default", sm.setBattleState(BattleState::Default));
  testPlan(sm, "form -> base", sm.setForm(Form::Base));
  testPlan(sm, "form -> battle(default)", sm.setForm(Form::Battle));
  testPlan(sm, "form -> base", sm.setForm(Form::Base));
  testPlan(sm, "state -> skill3 (from base)", sm.setBattleState(BattleState::Skill3));
  testPlan(sm, "form -> base (skill3)", sm.setForm(Form::Base));
  testPlan(sm, "form -> battle (skill3)", sm.setForm(Form::Battle));
  testPlan(sm, "state -> default (from battle)", sm.setBattleState(BattleState::Default));
  for (int i = 0; i < 7; ++i)
    if (sm.caps.has(i)) {
      sm.select(i);
      sm.markIdle();
      for (auto plan :
           {sm.click(), sm.dragStart(), sm.dragEnd(), sm.cycleState(), sm.toggleForm()}) {
        if (plan.steps.empty() || !plan.steps.back().loop || plan.idleKey.empty()) return false;
        for (const auto& step : plan.steps)
          if (!g_app.pet->manifest.animations[int(step.model)].count(step.anim)) return false;
      }
    }
  OperatorManifest minimal;
  if (!resolveClips(minimal, 0, {"Relax"}) || minimal.caps.has(1) || minimal.caps.has(3))
    return false;
  sm.caps = minimal.caps;
  sm.reset(Form::Battle, BaseState::Lie, BattleState::Skill3);
  if (sm.toggleForm().steps.back().anim != "standIdle" ||
      sm.cycleState().steps.back().anim != "standIdle")
    return false;
  NotificationController events;
  SessionView v;
  v.visible.push_back({"test", "", SessionStatus::Done, 10, 20, false});
  if (events.update(v, 30)) return false;
  v.visible.front().completedAt = 50;
  if (!events.update(v, 30) || events.update(v, 30)) return false;
  v.pending.push_back({"test", "title", "call"});
  if (!events.update(v, 30) || events.update(v, 30)) return false;
  v.visible.front().turnId = "turn-id";
  if (!events.update(v, 30)) return false;
  v.visible.front().completedAt++;
  if (events.update(v, 30)) return false;
  v.visible.front().noticeId = "notice-id";
  if (!events.update(v, 30) || events.update(v, 30)) return false;
  // A custom anchor can itself be outside the pet's client area.
  auto& player = g_app.pet->player;
  player.setViewport(200, 200, 1.f);
  PetLayout layout;
  auto& marker = layout.states[idle.idleKey];
  marker.hasCard = true;
  player.screenToWorld(-20, -10, marker.cardX, marker.cardY);
  player.setLayout(std::move(layout));
  player.play(idle);
  for (float scale : {1.f, 1.25f, 1.5f, 2.f}) {
    g_app.dpiScale = scale;
    auto& preview = g_app.card;
    PendingRequest request{"test", "title", "call"};
    request.questions.push_back({"q", "", std::string(2048, 'A'), true, {{"a", "b"}}});
    preview.setPending({request}, scale, true);
    bool ok = preview.width() == int(320 * scale) && preview.height() == int(440 * scale);
    // Move from visible to partially and fully above the screen, then back.
    for (POINT pet : {POINT{600, 960}, POINT{-1780, 60}, POINT{50, 0}, POINT{600, 960}}) {
      g_app.windowPosition = pet;
      int x = 0, y = 0;
      ok = ok && computeCardPosition(x, y) && x == pet.x - 20 - int(160 * scale) &&
           y == pet.y - 10 - int(452 * scale);
    }
    preview.setMessages(std::vector<SessionMessage>(16), scale);
    ok = ok && preview.height() == int(440 * scale) && preview.rowCount() == 16;
    preview.destroy();
    if (!ok) return false;
  }
  printf("behavior: PASS\n");
  return true;
}

void runDump(const std::string& key) {
  if (!g_app.renderer.init()) return;
  if (!g_app.pet->player.load(g_app.renderer, g_app.pet->manifest, Form::Base)) return;
  g_app.pet->player.dumpAnimation(key);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  g_app.instance = instance;
  g_app.exePath = [] {
    wchar_t buffer[MAX_PATH * 4];
    DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH * 4);
    return std::wstring(buffer, length);
  }();
  g_app.assetRoot = findAssetRoot();
  g_app.configPath = configDirectory() + L"\\config.json";
  loadConfig(g_app.config, g_app.configPath);
  g_app.operators = scanOperators(g_app.assetRoot);
  std::string requested;
  bool validate = false;
  int stress = 0, windowFrames = 0;
  bool watchTest = false;
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::wstring snapshotPath, cardPreview;
  bool selfTest = false;
  bool selfTestQuestions = false;
  bool dumpCodexUi = false;
  std::string dumpKey;
  for (int i = 1; i < argc; ++i) {
    if (_wcsicmp(argv[i], L"--benchmark-window") == 0 && i + 1 < argc) {
      windowFrames = std::clamp(_wtoi(argv[++i]), 60, 36000);
    } else if (_wcsicmp(argv[i], L"--plugin") == 0) {
      g_app.sessionMode = SessionMode::Plugin;
    } else if (_wcsicmp(argv[i], L"--hooks-only") == 0) {
      g_app.sessionMode = SessionMode::HooksOnly;
    } else if (_wcsicmp(argv[i], L"--watch-test") == 0) {
      watchTest = true;
    } else if (_wcsicmp(argv[i], L"--assets") == 0 && i + 1 < argc) {
      g_app.assetRoot = argv[++i];
      g_app.operators = scanOperators(g_app.assetRoot);
    } else if (_wcsicmp(argv[i], L"--stress-load") == 0 && i + 1 < argc) {
      stress = std::clamp(_wtoi(argv[++i]), 1, 1000);
    } else if (_wcsicmp(argv[i], L"--card") == 0 && i + 1 < argc) {
      cardPreview = argv[++i];
    } else if (_wcsicmp(argv[i], L"--list-operators") == 0) {
      for (const auto& op : g_app.operators) printf("%s\t%s\n", op.id.c_str(), op.name.c_str());
      LocalFree(argv);
      return 0;
    } else if ((_wcsicmp(argv[i], L"--operator") == 0 ||
                _wcsicmp(argv[i], L"--validate-operator") == 0) &&
               i + 1 < argc) {
      validate = _wcsicmp(argv[i], L"--validate-operator") == 0;
      requested = narrow(argv[++i]);
    } else if (_wcsicmp(argv[i], L"--action") == 0 && i + 1 < argc) {
      actionKey = narrow(argv[++i]);
    } else if (_wcsicmp(argv[i], L"--left") == 0) {
      leftFacing = true;
    } else if (_wcsicmp(argv[i], L"--trace-placement") == 0) {
      tracePlacement = true;
    } else if (_wcsicmp(argv[i], L"--dot") == 0) {
      snapshotDot = true;
    } else if ((_wcsicmp(argv[i], L"--benchmark") == 0 ||
                _wcsicmp(argv[i], L"--benchmark-update") == 0) &&
               i + 1 < argc) {
      updateOnly = _wcsicmp(argv[i], L"--benchmark-update") == 0;
      benchmarkFrames = std::clamp(_wtoi(argv[++i]), 100, 100000);
    } else if (_wcsicmp(argv[i], L"--snapshot") == 0 && i + 1 < argc) {
      snapshotPath = argv[i + 1];
    } else if (_wcsicmp(argv[i], L"--selftest") == 0) {
      selfTest = true;
    } else if (_wcsicmp(argv[i], L"--selftest-questions") == 0) {
      selfTestQuestions = true;
    } else if (_wcsicmp(argv[i], L"--dump-codex-ui") == 0) {
      dumpCodexUi = true;
    } else if (_wcsicmp(argv[i], L"--dump") == 0 && i + 1 < argc) {
      dumpKey = narrow(argv[i + 1]);
    } else if (_wcsicmp(argv[i], L"--slot") == 0 && i + 1 < argc) {
      g_slotFilter = narrow(argv[i + 1]);
    } else if (_wcsicmp(argv[i], L"--reverse") == 0) {
      g_reverseOrder = true;
    } else if (_wcsicmp(argv[i], L"--scale") == 0 && i + 1 < argc) {
      g_app.config.scale = static_cast<float>(_wtof(argv[i + 1]));
    } else if (_wcsicmp(argv[i], L"--form") == 0 && i + 1 < argc) {
      g_app.config.form = _wcsicmp(argv[i + 1], L"battle") == 0 ? Form::Battle : Form::Base;
    } else if (_wcsicmp(argv[i], L"--base") == 0 && i + 1 < argc) {
      g_app.config.baseState =
          _wcsicmp(argv[i + 1], L"sit") == 0
              ? BaseState::Sit
              : (_wcsicmp(argv[i + 1], L"lie") == 0 ? BaseState::Lie : BaseState::Stand);
    } else if (_wcsicmp(argv[i], L"--battle") == 0 && i + 1 < argc) {
      g_app.config.battleState =
          _wcsicmp(argv[i + 1], L"skill1") == 0
              ? BattleState::Skill1
              : (_wcsicmp(argv[i + 1], L"skill2") == 0
                     ? BattleState::Skill2
                     : (_wcsicmp(argv[i + 1], L"skill3") == 0 ? BattleState::Skill3
                                                              : BattleState::Default));
    } else if (_wcsicmp(argv[i], L"--frames") == 0 && i + 1 < argc) {
      snapshotFrames = _wtoi(argv[i + 1]);
    }
  }
  if (argv) LocalFree(argv);

  if (watchTest) {
    // The fixture harness uses a private CODEX_HOME. Never open or submit a question here.
    if (!_wgetenv(L"CODEX_HOME") || !_wgetenv(L"ARKNIGHTS_PET_TEST_PIPE")) return 2;
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_app.sessionWatcher.start([ready] { SetEvent(ready); }, g_app.sessionMode,
                               [] { printf("watching\n"); });
    int stage = 0;
    ULONGLONG until = GetTickCount64() + 15000;
    while (GetTickCount64() < until && stage < 3) {
      if (WaitForSingleObject(ready, 150) != WAIT_OBJECT_0 ||
          !g_app.sessionWatcher.takeLatest(g_app.sessions))
        continue;
      if (g_app.sessionMode != SessionMode::Desktop) {
        int running = 0, waiting = 0, done = 0, failed = 0;
        for (const auto& m : g_app.sessions.visible) {
          running += m.status == SessionStatus::Running;
          waiting += m.status == SessionStatus::Waiting;
          done += m.status == SessionStatus::Done;
          failed += m.status == SessionStatus::Failed;
        }
        printf("view %d %d %d %d\n", running, waiting, done, failed);
        if (g_app.sessions.visible.empty()) stage = 3;
        continue;
      }
      if ((stage == 0 && g_app.sessions.hasRunning) || (stage == 1 && g_app.sessions.hasWaiting) ||
          (stage == 2 && g_app.sessions.hasUnread && !g_app.sessions.hasWaiting))
        printf("stage %d\n", ++stage);
    }
    g_app.sessionWatcher.stop();
    CloseHandle(ready);
    return stage == 3 ? 0 : 3;
  }
  if (!cardPreview.empty()) {
    auto& card = g_app.card;
    if (cardPreview == L"list") {
      card.setMessages({{"a", "桌面宠物布局设计", SessionStatus::Waiting, 1700000000000, 0, false,
                         "需要下载布局编辑器的运行时。\n请在 Codex 中确认是否允许联网。", true},
                        {"b", "整理本周项目进展", SessionStatus::Failed, 0, 1700000000000},
                        {"c", "导出动画预览", SessionStatus::Running, 1700000000000, 0, false,
                         "七种状态的截图已导出，正在检查提示点的位置。"},
                        {"d", "更新干员配置", SessionStatus::Done, 0, 1700000000000, false,
                         "已更新动作映射。基建和战斗形态都已通过验证，切换干员后仍会保留各自的姿势、"
                         "缩放比例和布局设置。可以从托盘菜单中重新扫描本地干员目录。"}},
                       1);
    } else if (cardPreview == L"question") {
      PendingRequest request{"test", "桌面宠物布局设计", "example"};
      request.questions.push_back({"a",
                                   "消息提醒",
                                   "希望怎样展示新的会话消息？",
                                   true,
                                   {{"自动展开", "完成、失败或需要回答时自动显示。"},
                                    {"仅显示提示点", "点击干员旁的提示点查看详细内容。"}}});
      card.setPending({request}, 1, true);
    } else if (cardPreview == L"plan")
      card.setPlan({"test", "更新干员配置", "p", "检查动作映射，保留可用的基建和战斗姿势。"}, 1);
    else
      return 1;
    bool ok = card.savePreview(snapshotPath);
    card.destroy();
    return ok ? 0 : 1;
  }
  if (selfTestQuestions) {
    std::string error;
    const bool ok = SessionMonitor::runQuestionSelfTest(&error);
    printf("question parser: %s%s%s\n", ok ? "PASS" : "FAIL", error.empty() ? "" : " - ",
           error.c_str());
    return ok ? 0 : 1;
  }
  if (dumpCodexUi) {
    const std::string dump = codexUiDump();
    fputs(dump.c_str(), stdout);
    return 0;
  }
  auto id = requested.empty() ? g_app.config.operatorId : requested;
  if (!loadOperatorManifest(g_app.assetRoot, id, g_app.pet->manifest)) {
    if (!requested.empty() || g_app.operators.empty() ||
        !loadOperatorManifest(g_app.assetRoot, g_app.operators.front().id, g_app.pet->manifest)) {
      fprintf(stderr, "Invalid operator '%s': check id, pet.json and Spine 3.8 paths\n",
              id.c_str());
      if (argc == 1)
        MessageBoxW(nullptr, L"无可用干员，请检查 assets/operators。", L"Codex Pet", MB_ICONERROR);
      return 1;
    }
  }
  if (stress) {
    if (!g_app.renderer.init() || g_app.operators.empty()) return 1;
    if (!g_app.renderer.resize(320, 320)) return 2;
    for (int i = 0; i < stress; ++i) {
      auto next = prepareOperator(g_app.operators[i % g_app.operators.size()].id, {}, false);
      if (!next) return 3;
      next->player.setViewport(320, 320, 1);
      next->player.play(next->stateMachine.idlePlan());
      next->player.update(.016f);
      if (!g_app.renderer.begin()) return 4;
      next->player.render(g_app.renderer);
      if (!g_app.renderer.end()) return 4;
      g_app.pet = std::move(next);
    }
    g_app.pet.reset();
    printf("loads=%d remaining textures=%zu\n", stress, g_app.renderer.textureCount());
    return g_app.renderer.textureCount() != 0;
  }
  if (selfTest || validate) {
    if (!g_app.renderer.init() ||
        !g_app.pet->player.load(g_app.renderer, g_app.pet->manifest, Form::Base))
      return 3;
    for (int i = 0; i < 7; ++i)
      if (g_app.pet->manifest.caps.has(i))
        printf("state %s %s\n", stateName(i), g_app.pet->manifest.caps.idle[i].c_str());
    if (validate)
      for (int i = 0; i < 2; ++i) {
        for (const auto& [key, name] : g_app.pet->manifest.animations[i])
          printf("mapped\t%d\t%s\t%s\n", i, key.c_str(), name.c_str());
        for (auto& name : g_app.pet->manifest.unmapped[i])
          printf("unmapped\t%d\t%s\n", i, name.c_str());
      }
    if (selfTest) return runSelfTest() ? 0 : 1;
    return 0;
  }
  if (!dumpKey.empty()) {
    runDump(dumpKey);
    return 0;
  }

  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  auto getDpiForWindow = reinterpret_cast<GetDpiForWindowFn>(
      reinterpret_cast<void*>(GetProcAddress(user32, "GetDpiForWindow")));
  g_app.dpiScale = 1.0f;

  if (benchmarkFrames || !snapshotPath.empty()) {
    int code = runSnapshot(snapshotPath);
    return code;
  }

  loadConfig(g_app.config, profileDir(g_app.pet->manifest.id) + L"\\state.json", true);
  HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\ArknightsOperators4CodexPetNative");
  if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    return 0;
  }

  int width = scaledWidth(g_app.config.scale);
  int height = scaledHeight(g_app.config.scale);
  POINT position{g_app.config.x, g_app.config.y};
  if (g_app.config.x == INT_MIN || g_app.config.y == INT_MIN) {
    defaultPosition(position, width, height);
  }
  clampPosition(position, width, height);
  g_app.windowPosition = position;

  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = L"ArknightsOperators4CodexPetNative";
  g_app.icon = createIconFromPng(g_app.pet->manifest.avatarPath, 32);
  g_app.smallIcon = createIconFromPng(g_app.pet->manifest.avatarPath, 16);
  windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  if (!RegisterClassExW(&windowClass)) return 1;

  DWORD windowStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
  if (g_app.config.alwaysOnTop) windowStyle |= WS_EX_TOPMOST;
  g_app.window =
      CreateWindowExW(windowStyle, windowClass.lpszClassName, L"Codex Pet", WS_POPUP, position.x,
                      position.y, width, height, nullptr, nullptr, instance, nullptr);
  if (!g_app.window) return 1;
  SendMessageW(g_app.window, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(g_app.icon));
  SendMessageW(g_app.window, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(g_app.smallIcon));
  if (getDpiForWindow) {
    UINT dpi = getDpiForWindow(g_app.window);
    PETLOG("pet: window dpi %u\n", dpi);
    if (dpi) g_app.dpiScale = static_cast<float>(dpi) / USER_DEFAULT_SCREEN_DPI;
  }
  width = scaledWidth(g_app.config.scale);
  height = scaledHeight(g_app.config.scale);
  if (g_app.config.x == INT_MIN || g_app.config.y == INT_MIN) {
    defaultPosition(position, width, height);
  }
  clampPosition(position, width, height);
  g_app.windowPosition = position;
  if (!g_app.renderer.initForWindow(g_app.window)) {
    MessageBoxW(nullptr, L"无法初始化 Direct3D 11 / DirectComposition。", L"Codex Pet",
                MB_ICONERROR);
    return 1;
  }
  g_app.dotTexture = createDotTexture(g_app.renderer);
  if (!g_app.pet->player.load(g_app.renderer, g_app.pet->manifest, g_app.config.form)) {
    bool recovered = false;
    for (const auto& op : g_app.operators) {
      if (op.id == id || !requested.empty()) continue;
      auto next = prepareOperator(op.id, g_app.config, true);
      if (next) {
        g_app.pet = std::move(next);
        recovered = true;
        break;
      }
    }
    if (!recovered) {
      MessageBoxW(nullptr, L"无法加载 Spine 模型。", L"Codex Pet", MB_ICONERROR);
      return 1;
    }
    width = scaledWidth(g_app.config.scale);
  }
  g_app.pet->reset(g_app.config);
  g_app.pet->player.setOnIdle([] { g_app.pet->stateMachine.markIdle(); });
  refreshLayout();
  g_app.card.create(instance, g_app.window);
  if (!applyViewportSize()) {
    MessageBoxW(nullptr, L"无法创建渲染目标。", L"Codex Pet", MB_ICONERROR);
    return 1;
  }
  g_app.pet->player.play(g_app.pet->stateMachine.idlePlan());
  g_app.pet->player.update(0);
  SetWindowPos(g_app.window, nullptr, position.x, position.y, width, height,
               SWP_NOZORDER | SWP_NOACTIVATE);
  PETLOG("pet: dpi=%.2f size=%dx%d\n", g_app.dpiScale, width, height);
  renderFrame();

  if (windowFrames) {
    // Exercise the actual DXGI path without showing windows or attaching to live conversations.
    std::vector<double> times;
    timeBeginPeriod(1);
    double start = nowMilliseconds();
    for (int i = 0; i < windowFrames; ++i) {
      auto due = start + i * kFrameIntervalMs;
      for (;;) {
        auto wait = due - nowMilliseconds();
        if (wait <= 0) break;
        MsgWaitForMultipleObjectsEx(0, nullptr, DWORD(wait) + 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG event{};
        while (PeekMessageW(&event, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&event);
          DispatchMessageW(&event);
        }
      }
      auto before = nowMilliseconds();
      g_app.pet->player.update(1.f / 60);
      renderFrame();
      times.push_back(nowMilliseconds() - before);
    }
    timeEndPeriod(1);
    const double elapsed = nowMilliseconds() - start;
    std::sort(times.begin(), times.end());
    printf("DXGI %dx%d frames=%d fps=%.2f p50=%.3fms p95=%.3fms\n", width, height, windowFrames,
           (windowFrames - 1) * 1000 / elapsed, times[times.size() / 2],
           times[times.size() * 95 / 100]);
    DestroyWindow(g_app.window);
    CloseHandle(mutex);
    return 0;
  }
  saveConfig();
  updateTrayIcon(NIM_ADD);
  g_app.codexRunning = g_app.sessionMode != SessionMode::Desktop || isCodexRunning();
  if (g_app.codexRunning) {
    ShowWindow(g_app.window, SW_SHOWNOACTIVATE);
  }
  updateFrameTimer();
  g_app.sessionWatcher.start(
      [window = g_app.window] { PostMessageW(window, kSessionsChanged, 0, 0); },
      g_app.sessionMode);
  if (g_app.sessionMode == SessionMode::Desktop)
    SetTimer(g_app.window, kTimerWatch, 2000, nullptr);
  SetTimer(g_app.window, kTimerLayout, 1200, nullptr);
  MSG message{};
  while (!g_app.quitting) {
    DWORD timeout = INFINITE;
    if (g_app.frameTimerRunning) {
      double now = nowMilliseconds();
      double wait = g_app.nextFrameMs - now;
      timeout = wait > 0.0 ? static_cast<DWORD>(wait) + 1 : 0;
    }
    MsgWaitForMultipleObjectsEx(0, nullptr, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) {
        g_app.quitting = true;
        break;
      }
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    if (g_app.quitting) break;
    if (!g_app.frameTimerRunning) continue;
    double now = nowMilliseconds();
    if (now < g_app.nextFrameMs) continue;
    float delta = static_cast<float>((now - g_app.lastFrameMs) / 1000.0);
    g_app.lastFrameMs = now;
#ifdef PET_CONSOLE
    LARGE_INTEGER freq{}, t0{}, t1{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
#endif
    g_app.pet->player.update(delta);
    renderFrame();
    {
      static double lastFollow = 0.0;
      if (g_app.card.visible() && now - lastFollow > 32.0) {
        lastFollow = now;
        followCard();
      }
    }
#ifdef PET_CONSOLE
    QueryPerformanceCounter(&t1);
    static double statStart = now;
    static int statFrames = 0;
    static double statMs = 0.0;
    statFrames++;
    statMs += static_cast<double>(t1.QuadPart - t0.QuadPart) * 1000.0 / freq.QuadPart;
    if (now - statStart >= 2000.0) {
      double seconds = (now - statStart) / 1000.0;
      PETLOG("pet: fps=%.1f frame=%.2fms\n", statFrames / seconds, statMs / statFrames);
      statStart = now;
      statFrames = 0;
      statMs = 0.0;
    }
#endif
    g_app.nextFrameMs += kFrameIntervalMs;
    if (g_app.nextFrameMs <= now) g_app.nextFrameMs = now + kFrameIntervalMs;
  }
  if (g_app.frameTimerRunning) timeEndPeriod(1);
  g_app.sessionWatcher.stop();
  if (g_app.loading.valid()) g_app.loading = {};
  NOTIFYICONDATAW removeTray{};
  removeTray.cbSize = sizeof(removeTray);
  removeTray.hWnd = g_app.window;
  removeTray.uID = kTrayId;
  Shell_NotifyIconW(NIM_DELETE, &removeTray);
  g_app.pet->player.shutdown();
  g_app.renderer.shutdown();
  if (g_app.icon) DestroyIcon(g_app.icon);
  if (g_app.smallIcon) DestroyIcon(g_app.smallIcon);
  if (mutex) CloseHandle(mutex);
  return 0;
}

#ifdef PET_CONSOLE
int main() { return wWinMain(GetModuleHandleW(nullptr), nullptr, nullptr, 0); }
#endif
