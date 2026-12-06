#include "card_window.h"

#include <commctrl.h>
#include <richedit.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <string>

#include "image.h"

namespace {

constexpr int kMaxRows = 10;
constexpr float kCardWidthDip = 320.0f;
constexpr float kQuestionHeightDip = 440.0f;

float sdRoundRect(float px, float py, float left, float top, float right, float bottom,
                  float radius) {
  float cx = (left + right) * 0.5f;
  float cy = (top + bottom) * 0.5f;
  float hx = (right - left) * 0.5f;
  float hy = (bottom - top) * 0.5f;
  float qx = std::fabs(px - cx) - (hx - radius);
  float qy = std::fabs(py - cy) - (hy - radius);
  float ax = std::max(qx, 0.0f);
  float ay = std::max(qy, 0.0f);
  return std::sqrt(ax * ax + ay * ay) + std::min(std::max(qx, qy), 0.0f) - radius;
}

void formatTime(int64_t ms, wchar_t* out, size_t count) {
  if (ms <= 0) {
    wcsncpy(out, L"", count);
    return;
  }
  std::time_t seconds = static_cast<std::time_t>(ms / 1000);
  std::tm local{};
  localtime_s(&local, &seconds);
  std::tm todayTm{};
  std::time_t now = std::time(nullptr);
  localtime_s(&todayTm, &now);
  if (local.tm_year == todayTm.tm_year && local.tm_yday == todayTm.tm_yday) {
    swprintf(out, count, L"%02d:%02d", local.tm_hour, local.tm_min);
  } else {
    swprintf(out, count, L"%02d-%02d %02d:%02d", local.tm_mon + 1, local.tm_mday,
             local.tm_hour, local.tm_min);
  }
}

HFONT makeFont(int pixelHeight, int weight) {
  return CreateFontW(-pixelHeight, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                     DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void applyRichEditFormat(HWND edit, int dipHeight, COLORREF color = RGB(255, 255, 255)) {
  if (!edit) return;
  CHARFORMAT2W format{};
  format.cbSize = sizeof(format);
  format.dwMask = CFM_COLOR | CFM_FACE | CFM_SIZE;
  format.crTextColor = color;
  format.yHeight = dipHeight * 15;
  wcscpy(format.szFaceName, L"Microsoft YaHei UI");
  SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&format));
  SendMessageW(edit, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&format));
}

std::wstring cleanText(const std::string& text) {
  std::wstring value = widen(text);
  for (wchar_t& c : value) {
    if (c == L'\r') c = L'\n';
    if (c == 0) c = L' ';
  }
  return value;
}

std::wstring trimWide(std::wstring value) {
  auto isSpace = [](wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\n' || c == L'\r';
  };
  while (!value.empty() && isSpace(value.front())) value.erase(value.begin());
  while (!value.empty() && isSpace(value.back())) value.pop_back();
  return value;
}

int measureText(HDC dc, HFONT font, const std::wstring& text, int width) {
  if (text.empty() || width <= 0) return 0;
  HGDIOBJ previous = SelectObject(dc, font);
  RECT rect{0, 0, width, 0};
  DrawTextW(dc, text.c_str(), -1, &rect, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
  SelectObject(dc, previous);
  return rect.bottom - rect.top;
}

void drawText(HDC dc, HFONT font, COLORREF color, const std::wstring& text,
              const RECT& rect, UINT flags = DT_WORDBREAK | DT_NOPREFIX) {
  HGDIOBJ previous = SelectObject(dc, font);
  SetTextColor(dc, color);
  RECT target = rect;
  DrawTextW(dc, text.c_str(), -1, &target, flags);
  SelectObject(dc, previous);
}

void fillRoundRect(HDC dc, const RECT& rect, int radius, COLORREF color) {
  HBRUSH brush = CreateSolidBrush(color);
  HGDIOBJ previous = SelectObject(dc, brush);
  HPEN pen = CreatePen(PS_NULL, 0, color);
  HGDIOBJ previousPen = SelectObject(dc, pen);
  RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius, radius);
  SelectObject(dc, previousPen);
  SelectObject(dc, previous);
  DeleteObject(pen);
  DeleteObject(brush);
}

void fillSolidRect(HDC dc, const RECT& rect, COLORREF color) {
  HBRUSH brush = CreateSolidBrush(color);
  FillRect(dc, &rect, brush);
  DeleteObject(brush);
}

}  // namespace

int CardWindow::dp(float value) const {
  return static_cast<int>(std::lround(value * dpi_));
}

bool CardWindow::create(HINSTANCE instance, HWND owner) {
  owner_ = owner;
  WNDCLASSEXW windowClass{};
  windowClass.cbSize = sizeof(windowClass);
  windowClass.lpfnWndProc = windowProc;
  windowClass.hInstance = instance;
  windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  windowClass.lpszClassName = L"ArknightsPetCard";
  RegisterClassExW(&windowClass);

  hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                          windowClass.lpszClassName, L"Codex Messages", WS_POPUP, 0, 0, 10, 10,
                          owner, nullptr, instance, this);
  return hwnd_ != nullptr;
}

void CardWindow::destroy() {
  destroyReplyWindow();
  if (hwnd_) {
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
  }
  if (bitmap_) {
    if (dc_ && previous_) SelectObject(dc_, previous_);
    DeleteObject(bitmap_);
    bitmap_ = nullptr;
    bits_ = nullptr;
    previous_ = nullptr;
  }
  if (dc_) {
    DeleteDC(dc_);
    dc_ = nullptr;
  }
}

LRESULT CALLBACK CardWindow::windowProc(HWND window, UINT message, WPARAM wParam,
                                        LPARAM lParam) {
  if (message == WM_NCCREATE) {
    auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
    auto* self = reinterpret_cast<CardWindow*>(create->lpCreateParams);
    if (self) self->hwnd_ = window;
    SetWindowLongPtrW(window, GWLP_USERDATA,
                      reinterpret_cast<LONG_PTR>(create->lpCreateParams));
  }
  auto* self = reinterpret_cast<CardWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (self) return self->handle(message, wParam, lParam);
  return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK CardWindow::replyProc(HWND window, UINT message, WPARAM wParam,
                                       LPARAM lParam) {
  auto* self = reinterpret_cast<CardWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (self) return self->handleReply(message, wParam, lParam);
  return DefWindowProcW(window, message, wParam, lParam);
}

LRESULT CALLBACK CardWindow::editProc(HWND window, UINT message, WPARAM wParam,
                                      LPARAM lParam, UINT_PTR, DWORD_PTR refData) {
  auto* self = reinterpret_cast<CardWindow*>(refData);
  if (self) {
    LRESULT result = self->handleEdit(message, wParam, lParam);
    if (result != -1) return result;
  }
  return DefSubclassProc(window, message, wParam, lParam);
}

LRESULT CardWindow::handle(UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_NCHITTEST:
      return HTCLIENT;
    case WM_MOUSEACTIVATE: {
      POINT point{};
      GetCursorPos(&point);
      ScreenToClient(hwnd_, &point);
      HitRegion* hit = hitAt(point.x, point.y);
      return hit && hit->action == Action::Custom ? MA_ACTIVATE : MA_NOACTIVATE;
    }
    case WM_ERASEBKGND:
      return 1;
    case WM_LBUTTONDOWN:
      return 0;
    case WM_LBUTTONUP: {
      const int x = GET_X_LPARAM(lParam);
      const int y = GET_Y_LPARAM(lParam);
      HitRegion* hit = hitAt(x, y);
      if (hit) activate(*hit);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      if (mode_ != Mode::Question || contentHeight_ <= viewportHeight_) return 0;
      const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
      scroll_ -= (delta / WHEEL_DELTA) * dp(54);
      clampScroll();
      layoutAndPaint();
      return 0;
    }
    case WM_SETCURSOR: {
      POINT point{};
      GetCursorPos(&point);
      ScreenToClient(hwnd_, &point);
      SetCursor(LoadCursorW(nullptr, hitAt(point.x, point.y) ? IDC_HAND : IDC_ARROW));
      return TRUE;
    }
    default:
      break;
  }
  return DefWindowProcW(hwnd_, message, wParam, lParam);
}

LRESULT CardWindow::handleReply(UINT message, WPARAM wParam, LPARAM lParam) {
  switch (message) {
    case WM_COMMAND:
      if (reinterpret_cast<HWND>(lParam) == edit_ && HIWORD(wParam) == EN_CHANGE &&
          !suppressEditChange_ && !editPlaceholder_) {
        commitDraft();
        layoutAndPaint();
      }
      return 0;
    case WM_ERASEBKGND: {
      return 1;
    }
    case WM_CTLCOLOREDIT: {
      HDC dc = reinterpret_cast<HDC>(wParam);
      SetTextColor(dc, RGB(255, 255, 255));
      SetBkColor(dc, RGB(48, 54, 66));
      SetBkMode(dc, OPAQUE);
      return reinterpret_cast<LRESULT>(editBrush_);
    }
    case WM_SIZE:
      if (edit_) {
        MoveWindow(edit_, 0, 0, std::max(1, static_cast<int>(LOWORD(lParam))),
                   std::max(1, static_cast<int>(HIWORD(lParam))), TRUE);
      }
      return 0;
    default:
      break;
  }
  return DefWindowProcW(replyWindow_, message, wParam, lParam);
}

LRESULT CardWindow::handleEdit(UINT message, WPARAM wParam, LPARAM lParam) {
  if (editPlaceholder_ &&
      ((message == WM_CHAR && wParam >= L' ') || message == WM_PASTE ||
       message == WM_IME_STARTCOMPOSITION)) {
    editPlaceholder_ = false;
    suppressEditChange_ = true;
    SetWindowTextW(edit_, L"");
    applyRichEditFormat(edit_, 12);
    suppressEditChange_ = false;
  }
  if (message == WM_KILLFOCUS && editing_) {
    commitDraft();
    if (GetWindowTextLengthW(edit_) == 0) {
      editPlaceholder_ = true;
      suppressEditChange_ = true;
      SetWindowTextW(edit_, L"自行回复");
      applyRichEditFormat(edit_, 12, RGB(151, 164, 184));
      suppressEditChange_ = false;
    }
    layoutAndPaint();
  }
  if (message == WM_KEYDOWN) {
    if (wParam == VK_RETURN && (GetKeyState(VK_SHIFT) & 0x8000) == 0) {
      if (editPlaceholder_ || GetWindowTextLengthW(edit_) == 0) return 0;
      commitDraft();
      SetFocus(hwnd_);
      if (planMode_) {
        submit();
        return 0;
      }
      const PendingRequest* request = currentRequest();
      if (request && allAnswered() &&
          questionIndex_ + 1 >= static_cast<size_t>(request->questions.size())) {
        submit();
      } else {
        layoutAndPaint();
      }
      return 0;
    }
    if (wParam == VK_ESCAPE) {
      SetFocus(hwnd_);
      return 0;
    }
  }
  (void)lParam;
  return -1;
}

bool CardWindow::createReplyWindow() {
  if (replyWindow_ && edit_) return true;
  static HMODULE richEditLibrary = LoadLibraryW(L"Msftedit.dll");
  if (!richEditLibrary) return false;
  editBrush_ = CreateSolidBrush(RGB(48, 54, 66));
  editFont_ = makeFont(dp(12), FW_NORMAL);

  WNDCLASSEXW cls{};
  cls.cbSize = sizeof(cls);
  cls.lpfnWndProc = replyProc;
  cls.hInstance = GetModuleHandleW(nullptr);
  cls.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
  cls.lpszClassName = L"ArknightsPetReply";
  RegisterClassExW(&cls);

  replyWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, cls.lpszClassName,
                                 L"Reply", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 10, 10,
                                 owner_, nullptr,
                                 cls.hInstance, this);
  if (!replyWindow_) return false;
  SetWindowLongPtrW(replyWindow_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

  edit_ = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | WS_VISIBLE | ES_MULTILINE |
                              ES_AUTOVSCROLL | ES_LEFT | ES_NOHIDESEL | WS_VSCROLL,
                          0, 0, 10, 10, replyWindow_, nullptr, cls.hInstance, nullptr);
  if (!edit_) return false;
  SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), TRUE);
  SendMessageW(edit_, EM_SETLIMITTEXT, 4000, 0);
  SendMessageW(edit_, EM_SETBKGNDCOLOR, 0, RGB(48, 54, 66));
  SendMessageW(edit_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN,
               MAKELPARAM(dp(10), dp(10)));
  applyRichEditFormat(edit_, 12);
  SetWindowSubclass(edit_, editProc, 1, reinterpret_cast<DWORD_PTR>(this));
  return true;
}

void CardWindow::destroyReplyWindow() {
  if (edit_) {
    RemoveWindowSubclass(edit_, editProc, 1);
    DestroyWindow(edit_);
    edit_ = nullptr;
  }
  if (replyWindow_) {
    DestroyWindow(replyWindow_);
    replyWindow_ = nullptr;
  }
  if (editFont_) {
    DeleteObject(editFont_);
    editFont_ = nullptr;
  }
  if (editBrush_) {
    DeleteObject(editBrush_);
    editBrush_ = nullptr;
  }
}

void CardWindow::ensureAnswers() {
  const PendingRequest* request = currentRequest();
  if (!request) return;
  auto& answers = answers_[request->callId];
  answers.resize(request->questions.size());
  for (QuestionAnswer& answer : answers) {
    if (answer.option >= 0) answer.custom.clear();
  }
}

const PendingRequest* CardWindow::currentRequest() const {
  if (pendingIndex_ >= pending_.size()) return nullptr;
  return &pending_[pendingIndex_];
}

std::vector<QuestionAnswer> CardWindow::currentAnswers() const {
  const PendingRequest* request = currentRequest();
  if (!request) return {};
  auto found = answers_.find(request->callId);
  if (found == answers_.end()) return std::vector<QuestionAnswer>(request->questions.size());
  return found->second;
}

void CardWindow::setMessages(std::vector<SessionMessage> messages, float dpiScale) {
  hideReplyEditor(true);
  planMode_ = false;
  mode_ = Mode::List;
  messages_ = std::move(messages);
  if (messages_.size() > kMaxRows) messages_.resize(kMaxRows);
  dpi_ = dpiScale;
  scroll_ = 0;
  width_ = dp(kCardWidthDip);
  height_ = dp(12) * 2 + dp(26) + static_cast<int>(messages_.size()) * dp(46);
  if (!ensureBitmap(width_, height_)) return;
  mask_.assign(static_cast<size_t>(width_) * height_, 0);
  layoutAndPaint();
}

void CardWindow::setPending(std::vector<PendingRequest> pending, float dpiScale,
                            bool openView) {
  planMode_ = false;
  const std::string previousCall = currentRequest() ? currentRequest()->callId : std::string();
  dpi_ = dpiScale;
  pending_ = std::move(pending);

  std::map<std::string, bool> alive;
  for (const PendingRequest& request : pending_) alive[request.callId] = true;
  for (auto it = answers_.begin(); it != answers_.end();) {
    if (!alive.count(it->first)) {
      it = answers_.erase(it);
    } else {
      ++it;
    }
  }

  size_t nextIndex = 0;
  for (size_t i = 0; i < pending_.size(); ++i) {
    if (!previousCall.empty() && pending_[i].callId == previousCall) {
      nextIndex = i;
      break;
    }
  }
  pendingIndex_ = pending_.empty() ? 0 : std::min(nextIndex, pending_.size() - 1);
  const std::string nextCall = currentRequest() ? currentRequest()->callId : std::string();
  if (nextCall != previousCall) {
    questionIndex_ = 0;
    scroll_ = 0;
    editing_ = false;
    submitting_ = false;
    error_.clear();
    status_.clear();
    hideReplyEditor(false);
  }

  if (pending_.empty()) {
    mode_ = Mode::List;
    width_ = dp(kCardWidthDip);
    height_ = dp(12) * 2 + dp(26) + static_cast<int>(messages_.size()) * dp(46);
    ensureBitmap(width_, height_);
  } else if (openView || mode_ == Mode::Question) {
    mode_ = Mode::Question;
    width_ = dp(kCardWidthDip);
    height_ = dp(kQuestionHeightDip);
    ensureBitmap(width_, height_);
  }
  ensureAnswers();
  const PendingRequest* request = currentRequest();
  if (request && questionIndex_ >= request->questions.size()) questionIndex_ = 0;
  mask_.assign(static_cast<size_t>(width_) * height_, 0);
  layoutAndPaint();
  moveReplyEditor();
}

void CardWindow::setPlan(const PendingPlan& plan, float dpiScale) {
  const bool changed = !planMode_ || plan_.planId != plan.planId ||
                       plan_.threadId != plan.threadId;
  if (changed) hideReplyEditor(true);
  plan_ = plan;
  planMode_ = true;
  dpi_ = dpiScale;
  PendingRequest request;
  request.threadId = plan.threadId;
  request.title = plan.title;
  request.callId = "plan:" + plan.planId;
  PendingQuestion question;
  question.id = "plan_action";
  question.header = "计划已完成";
  question.question = plan.title;
  question.options.push_back({"实施计划", "在 Codex 中执行当前计划"});
  request.questions.push_back(std::move(question));
  pending_.assign(1, std::move(request));
  pendingIndex_ = 0;
  if (changed) {
    answers_[pending_[0].callId].resize(1);
    questionIndex_ = 0;
    scroll_ = 0;
    submitting_ = false;
    error_.clear();
    status_.clear();
  }
  mode_ = Mode::Question;
  width_ = dp(kCardWidthDip);
  height_ = dp(kQuestionHeightDip);
  if (!ensureBitmap(width_, height_)) return;
  mask_.assign(static_cast<size_t>(width_) * height_, 0);
  layoutAndPaint();
}

void CardWindow::showPending(size_t index) {
  if (index >= pending_.size()) return;
  hideReplyEditor(true);
  pendingIndex_ = index;
  questionIndex_ = 0;
  scroll_ = 0;
  mode_ = Mode::Question;
  width_ = dp(kCardWidthDip);
  height_ = dp(kQuestionHeightDip);
  ensureBitmap(width_, height_);
  ensureAnswers();
  mask_.assign(static_cast<size_t>(width_) * height_, 0);
  layoutAndPaint();
}

bool CardWindow::ensureBitmap(int width, int height) {
  if (width == width_ && height == height_ && bitmap_) return true;
  if (bitmap_) {
    if (dc_ && previous_) SelectObject(dc_, previous_);
    DeleteObject(bitmap_);
    bitmap_ = nullptr;
    bits_ = nullptr;
    previous_ = nullptr;
  }
  if (!dc_) dc_ = CreateCompatibleDC(nullptr);
  if (!dc_) return false;
  BITMAPINFO info{};
  info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  info.bmiHeader.biWidth = width;
  info.bmiHeader.biHeight = -height;
  info.bmiHeader.biPlanes = 1;
  info.bmiHeader.biBitCount = 32;
  info.bmiHeader.biCompression = BI_RGB;
  bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &bits_, nullptr, 0);
  if (!bitmap_ || !bits_) return false;
  previous_ = SelectObject(dc_, bitmap_);
  width_ = width;
  height_ = height;
  return true;
}

void CardWindow::paintPanelBackground() {
  if (!bits_) return;
  auto* pixels = static_cast<uint32_t*>(bits_);
  const int w = width_;
  const int h = height_;
  const float radius = 12.0f * dpi_;
  const float inset = 6.0f * dpi_;
  const float left = inset;
  const float top = inset * 0.5f;
  const float right = w - inset;
  const float bottom = h - inset * 0.5f;

  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const float px = x + 0.5f;
      const float py = y + 0.5f;
      const float distance = sdRoundRect(px, py, left, top, right, bottom, radius);
      const float panel = std::clamp(0.5f - distance, 0.0f, 1.0f);
      const float shadowDistance =
          sdRoundRect(px, py - 4 * dpi_, left - 4 * dpi_, top, right + 4 * dpi_,
                      bottom + 6 * dpi_, radius + 4 * dpi_);
      const float shadow =
          std::clamp((2.0f * dpi_ - shadowDistance) / (10.0f * dpi_), 0.0f, 1.0f) * 0.45f;
      const float alpha = panel * 0.95f + shadow * (1.0f - panel);
      float r = 17.0f;
      float g = 19.0f;
      float b = 24.0f;
      if (panel > 0.0f && distance > -1.2f * dpi_) {
        r += (255.0f - r) * 0.09f;
        g += (255.0f - g) * 0.09f;
        b += (255.0f - b) * 0.09f;
      }
      auto* out = reinterpret_cast<unsigned char*>(&pixels[y * w + x]);
      out[0] = static_cast<unsigned char>(std::clamp(b, 0.0f, 255.0f));
      out[1] = static_cast<unsigned char>(std::clamp(g, 0.0f, 255.0f));
      out[2] = static_cast<unsigned char>(std::clamp(r, 0.0f, 255.0f));
      const unsigned char alphaByte =
          static_cast<unsigned char>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
      out[3] = alphaByte;
      mask_[static_cast<size_t>(y) * w + x] = alphaByte;
    }
  }
}

void CardWindow::paintList() {
  paintPanelBackground();
  hits_.clear();
  const int padding = dp(12);
  const int headerHeight = dp(26);
  const int rowHeight = dp(46);
  const int dotRadius = dp(4);
  const int dotX = padding + dp(6);

  for (size_t i = 0; i < messages_.size(); ++i) {
    const SessionMessage& message = messages_[i];
    const int rowTop = padding + headerHeight + static_cast<int>(i) * rowHeight;
    const int cy = rowTop + rowHeight / 2;
    unsigned char cr = 139, cg = 147, cb = 165;
    if (message.status == SessionStatus::Waiting) {
      cr = 255;
      cg = 200;
      cb = 87;
    } else if (message.status == SessionStatus::Running) {
      cr = 89;
      cg = 167;
      cb = 255;
    } else if (message.status == SessionStatus::Done) {
      cr = 110;
      cg = 231;
      cb = 168;
    }
    auto* pixels = static_cast<uint32_t*>(bits_);
    for (int y = cy - dotRadius - 1; y <= cy + dotRadius + 1; ++y) {
      if (y < 0 || y >= height_) continue;
      for (int x = dotX - dotRadius - 1; x <= dotX + dotRadius + 1; ++x) {
        if (x < 0 || x >= width_) continue;
        const float dx = static_cast<float>(x) + 0.5f - dotX;
        const float dy = static_cast<float>(y) + 0.5f - cy;
        const float distance = std::sqrt(dx * dx + dy * dy);
        const float coverage = std::clamp(dotRadius + 0.5f - distance, 0.0f, 1.0f);
        if (coverage <= 0.0f) continue;
        auto* out = reinterpret_cast<unsigned char*>(&pixels[y * width_ + x]);
        out[0] = static_cast<unsigned char>(out[0] * (1 - coverage) + cb * coverage);
        out[1] = static_cast<unsigned char>(out[1] * (1 - coverage) + cg * coverage);
        out[2] = static_cast<unsigned char>(out[2] * (1 - coverage) + cr * coverage);
      }
    }
    if (i + 1 < messages_.size()) {
      const int lineY = rowTop + rowHeight;
      for (int x = padding; x < width_ - padding; ++x) {
        if (lineY < 0 || lineY >= height_) continue;
        auto* out = reinterpret_cast<unsigned char*>(&pixels[lineY * width_ + x]);
        out[0] = static_cast<unsigned char>(out[0] * 0.94f + 255 * 0.06f);
        out[1] = static_cast<unsigned char>(out[1] * 0.94f + 255 * 0.06f);
        out[2] = static_cast<unsigned char>(out[2] * 0.94f + 255 * 0.06f);
      }
    }
    RECT rowRect{padding, rowTop, width_ - padding, rowTop + rowHeight};
    addHit(rowRect, Action::Row, static_cast<int>(i));
  }

  SetBkMode(dc_, TRANSPARENT);
  HFONT titleFont = makeFont(dp(11), FW_SEMIBOLD);
  drawText(dc_, titleFont, RGB(139, 147, 165), L"Codex 会话",
           RECT{padding + dp(4), padding + dp(1), width_ - padding, padding + headerHeight},
           DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);

  HFONT nameFont = makeFont(dp(12), FW_SEMIBOLD);
  HFONT subFont = makeFont(dp(10), FW_NORMAL);
  const int textLeft = dotX + dotRadius + dp(10);
  for (size_t i = 0; i < messages_.size(); ++i) {
    const SessionMessage& message = messages_[i];
    const int rowTop = padding + headerHeight + static_cast<int>(i) * rowHeight;
    drawText(dc_, nameFont, RGB(233, 237, 245), cleanText(message.title),
             RECT{textLeft, rowTop + dp(5), width_ - padding, rowTop + dp(24)},
             DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    wchar_t time[32]{};
    int64_t stamp = message.startedAt;
    if (message.status == SessionStatus::Done) stamp = message.completedAt;
    formatTime(stamp, time, 32);
    std::wstring sub;
    if (message.status == SessionStatus::Waiting) {
      sub = std::wstring(L"等待回答 · ") + time;
    } else if (message.status == SessionStatus::Running) {
      sub = std::wstring(L"运行中 · ") + time;
    } else if (message.status == SessionStatus::Done) {
      sub = std::wstring(L"已完成 · ") + time;
    } else {
      sub = time;
    }
    drawText(dc_, subFont, RGB(139, 147, 165), sub,
             RECT{textLeft, rowTop + dp(24), width_ - padding, rowTop + dp(41)},
             DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
  }
  DeleteObject(titleFont);
  DeleteObject(nameFont);
  DeleteObject(subFont);

  auto* pixels = static_cast<uint32_t*>(bits_);
  for (size_t i = 0; i < static_cast<size_t>(width_) * height_; ++i) {
    auto* out = reinterpret_cast<unsigned char*>(&pixels[i]);
    const unsigned int alpha = mask_[i];
    out[0] = static_cast<unsigned char>(out[0] * alpha / 255);
    out[1] = static_cast<unsigned char>(out[1] * alpha / 255);
    out[2] = static_cast<unsigned char>(out[2] * alpha / 255);
    out[3] = static_cast<unsigned char>(alpha);
  }
}

void CardWindow::paintQuestion() {
  paintPanelBackground();
  hits_.clear();
  SetBkMode(dc_, TRANSPARENT);
  const PendingRequest* request = currentRequest();
  if (!request || request->questions.empty()) return;

  const int padding = dp(12);
  const int headerHeight = dp(42);
  const int footerHeight = dp(44);
  const int buttonHeight = dp(32);
  const int footerTop = height_ - padding - footerHeight;
  const int noticeHeight = (error_.empty() && status_.empty()) ? 0 : dp(28);
  int lowerBoundary = footerTop;
  int noticeTop = -1;
  if (noticeHeight > 0) {
    noticeTop = lowerBoundary - noticeHeight;
    lowerBoundary = noticeTop - dp(4);
  }
  const int bodyTop = padding + headerHeight;
  const int bodyBottom = lowerBoundary;
  const int bodyLeft = padding;
  const int bodyRight = width_ - padding - dp(8);
  viewportHeight_ = std::max(0, bodyBottom - bodyTop);
  contentRect_ = RECT{bodyLeft, bodyTop, bodyRight, bodyBottom};
  customRect_ = RECT{};

  if (pending_.size() > 1) {
    RECT leftArrow{width_ - padding - dp(70), padding + dp(2), width_ - padding - dp(50),
                   padding + dp(20)};
    RECT rightArrow{width_ - padding - dp(24), padding + dp(2), width_ - padding - dp(4),
                    padding + dp(20)};
    fillRoundRect(dc_, leftArrow, dp(5), RGB(34, 38, 48));
    fillRoundRect(dc_, rightArrow, dp(5), RGB(34, 38, 48));
    HFONT arrowFont = makeFont(dp(11), FW_SEMIBOLD);
    drawText(dc_, arrowFont, RGB(205, 214, 232), L"‹",
             RECT{leftArrow.left, leftArrow.top, leftArrow.right, leftArrow.bottom},
             DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    drawText(dc_, arrowFont, RGB(205, 214, 232), L"›",
             RECT{rightArrow.left, rightArrow.top, rightArrow.right, rightArrow.bottom},
             DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    DeleteObject(arrowFont);
    addHit(leftArrow, Action::SwitchPending, -1);
    addHit(rightArrow, Action::SwitchPending, 1);
  }

  HFONT titleFont = makeFont(dp(11), FW_SEMIBOLD);
  HFONT subFont = makeFont(dp(10), FW_NORMAL);
  wchar_t progress[64]{};
  if (planMode_) wcscpy(progress, L"计划已就绪");
  else swprintf(progress, 64, L"计划询问  %zu/%zu", pendingIndex_ + 1, pending_.size());
  drawText(dc_, titleFont, RGB(255, 200, 87), progress,
           RECT{padding + dp(2), padding, width_ - padding - dp(72), padding + dp(18)},
           DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
  drawText(dc_, subFont, RGB(139, 147, 165), cleanText(request->title),
           RECT{padding + dp(2), padding + dp(18), width_ - padding - dp(40),
                padding + dp(38)},
           DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
  RECT openRect{width_ - padding - dp(38), padding + dp(16), width_ - padding,
                padding + dp(36)};
  fillRoundRect(dc_, openRect, dp(5), RGB(33, 37, 47));
  drawText(dc_, subFont, RGB(180, 194, 217), L"打开",
           RECT{openRect.left, openRect.top, openRect.right, openRect.bottom},
           DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  addHit(openRect, Action::HeaderOpen);

  const PendingQuestion& question = request->questions[questionIndex_];
  auto& answers = answers_[request->callId];
  const QuestionAnswer& answer = answers[questionIndex_];
  HFONT metaFont = makeFont(dp(10), FW_NORMAL);
  HFONT questionFont = makeFont(dp(12), FW_NORMAL);
  HFONT questionHeadFont = makeFont(dp(12), FW_SEMIBOLD);
  HFONT optionFont = makeFont(dp(11), FW_SEMIBOLD);
  HFONT optionDescFont = makeFont(dp(10), FW_NORMAL);
  const int textWidth = bodyRight - bodyLeft - dp(10);

  int cursor = 0;
  wchar_t qmeta[64]{};
  if (!planMode_) swprintf(qmeta, 64, L"第 %zu / %zu 题", questionIndex_ + 1,
                            request->questions.size());
  const int metaHeight = measureText(dc_, metaFont, qmeta, textWidth);
  cursor += metaHeight + dp(5);
  int headerHeightText = 0;
  if (!question.header.empty()) {
    headerHeightText = measureText(dc_, questionHeadFont, cleanText(question.header), textWidth);
    cursor += headerHeightText + dp(4);
  }
  const std::wstring questionText = cleanText(question.question);
  const int questionTextHeight = measureText(dc_, questionFont, questionText, textWidth);
  cursor += questionTextHeight + dp(8);

  struct OptionLayout {
    int index = -1;
    int top = 0;
    int height = 0;
    int labelHeight = 0;
    int descHeight = 0;
  };
  std::vector<OptionLayout> optionLayouts;
  for (size_t i = 0; i < question.options.size(); ++i) {
    const auto& option = question.options[i];
    OptionLayout layout;
    layout.index = static_cast<int>(i);
    layout.top = cursor;
    layout.labelHeight = measureText(dc_, optionFont, cleanText(option.label),
                                     textWidth - dp(28));
    layout.descHeight = option.description.empty()
                            ? 0
                            : measureText(dc_, optionDescFont, cleanText(option.description),
                                          textWidth - dp(28));
    layout.height = dp(14) + layout.labelHeight + (layout.descHeight ? dp(4) + layout.descHeight : 0);
    layout.height = std::max(layout.height, dp(40));
    cursor += layout.height + dp(6);
    optionLayouts.push_back(layout);
  }

  const int customTop = cursor;
  const bool customSelected = answer.option < 0 && !answer.custom.empty();
  const int measuredEdit = dp(20) + measureText(dc_, questionFont,
                             cleanText(answer.custom), textWidth - dp(18));
  editOverflow_ = measuredEdit > dp(160);
  editHeight_ = std::clamp(measuredEdit, dp(64), dp(160));
  const int customHeight = editHeight_;
  if (question.isOther) cursor += customHeight + dp(4);
  contentHeight_ = cursor;
  if (question.isOther && GetFocus() == edit_) {
    scroll_ = std::max(scroll_, customTop + customHeight - viewportHeight_);
  }
  clampScroll();

  const int scrolledTop = bodyTop - scroll_;
  int saved = SaveDC(dc_);
  IntersectClipRect(dc_, bodyLeft, bodyTop, bodyRight, bodyBottom);
  drawText(dc_, metaFont, RGB(139, 147, 165), qmeta,
           RECT{bodyLeft, scrolledTop, bodyRight, scrolledTop + metaHeight});
  int y = scrolledTop + metaHeight + dp(5);
  if (!question.header.empty()) {
    drawText(dc_, questionHeadFont, RGB(233, 237, 245), cleanText(question.header),
             RECT{bodyLeft, y, bodyRight, y + headerHeightText});
    y += headerHeightText + dp(4);
  }
  drawText(dc_, questionFont, RGB(214, 221, 235), questionText,
           RECT{bodyLeft, y, bodyRight, y + questionTextHeight});
  y += questionTextHeight + dp(8);

  for (const OptionLayout& layout : optionLayouts) {
    const auto& option = question.options[layout.index];
    const int top = scrolledTop + layout.top;
    RECT card{bodyLeft, top, bodyRight, top + layout.height};
    const bool selected = answer.option == layout.index;
    fillRoundRect(dc_, card, dp(7), selected ? RGB(48, 46, 37) : RGB(29, 33, 42));
    const int radioX = bodyLeft + dp(13);
    const int radioY = top + dp(16);
    HBRUSH radioBrush = CreateSolidBrush(selected ? RGB(255, 200, 87) : RGB(74, 82, 99));
    HGDIOBJ oldBrush = SelectObject(dc_, radioBrush);
    HPEN radioPen = CreatePen(PS_SOLID, std::max(1, dp(1)),
                              selected ? RGB(255, 200, 87) : RGB(85, 94, 112));
    HGDIOBJ oldPen = SelectObject(dc_, radioPen);
    Ellipse(dc_, radioX - dp(5), radioY - dp(5), radioX + dp(5), radioY + dp(5));
    SelectObject(dc_, oldPen);
    SelectObject(dc_, oldBrush);
    DeleteObject(radioPen);
    DeleteObject(radioBrush);
    if (selected) {
      HBRUSH inner = CreateSolidBrush(RGB(23, 25, 31));
      HGDIOBJ old = SelectObject(dc_, inner);
      HPEN innerPen = CreatePen(PS_NULL, 0, RGB(23, 25, 31));
      HGDIOBJ oldInnerPen = SelectObject(dc_, innerPen);
      Ellipse(dc_, radioX - dp(2), radioY - dp(2), radioX + dp(2), radioY + dp(2));
      SelectObject(dc_, oldInnerPen);
      SelectObject(dc_, old);
      DeleteObject(innerPen);
      DeleteObject(inner);
    }
    drawText(dc_, optionFont, selected ? RGB(255, 226, 160) : RGB(233, 237, 245),
             cleanText(option.label),
             RECT{bodyLeft + dp(26), top + dp(8), bodyRight - dp(6),
                  top + dp(8) + layout.labelHeight});
    if (!option.description.empty()) {
      drawText(dc_, optionDescFont, RGB(139, 147, 165), cleanText(option.description),
               RECT{bodyLeft + dp(26), top + dp(8) + layout.labelHeight + dp(4),
                    bodyRight - dp(6),
                    top + dp(8) + layout.labelHeight + dp(4) + layout.descHeight});
    }
    RECT clipped{card.left, std::max(static_cast<int>(card.top), bodyTop), card.right,
                 std::min(static_cast<int>(card.bottom), bodyBottom)};
    if (clipped.bottom > clipped.top) addHit(clipped, Action::Option, layout.index);
  }

  if (question.isOther) {
    const int top = scrolledTop + customTop;
    RECT card{bodyLeft, top, bodyRight, top + customHeight};
    fillRoundRect(dc_, card, dp(7), customSelected ? RGB(61, 65, 68) : RGB(48, 54, 66));
    customRect_ = card;
    RECT clipped{card.left, std::max(static_cast<int>(card.top), bodyTop), card.right,
                 std::min(static_cast<int>(card.bottom), bodyBottom)};
    if (clipped.bottom > clipped.top) addHit(clipped, Action::Custom);
  }
  RestoreDC(dc_, saved);

  if (contentHeight_ > viewportHeight_ && viewportHeight_ > 0) {
    const int trackX = width_ - padding - dp(3);
    RECT track{trackX, bodyTop, trackX + dp(2), bodyBottom};
    fillSolidRect(dc_, track, RGB(40, 45, 56));
    int thumbHeight = std::max(dp(22), viewportHeight_ * viewportHeight_ / contentHeight_);
    int maxScroll = std::max(1, contentHeight_ - viewportHeight_);
    int thumbTop = bodyTop + (viewportHeight_ - thumbHeight) * scroll_ / maxScroll;
    RECT thumb{trackX, thumbTop, trackX + dp(2), thumbTop + thumbHeight};
    fillSolidRect(dc_, thumb, RGB(96, 105, 126));
  }

  if (noticeTop >= 0) {
    const bool isError = !error_.empty();
    const std::wstring notice = isError ? error_ : status_;
    drawText(dc_, subFont, isError ? RGB(255, 125, 125) : RGB(110, 231, 168), notice,
             RECT{padding + dp(2), noticeTop, width_ - padding - dp(2), footerTop - dp(2)});
  }

  const int gap = dp(5);
  const int buttonY = footerTop;
  const int listWidth = dp(58);
  const int prevWidth = dp(68);
  const int primaryLeft = padding + listWidth + prevWidth + gap * 2;
  const int primaryWidth = width_ - padding - primaryLeft;
  RECT listRect{padding, buttonY, padding + listWidth, buttonY + buttonHeight};
  RECT prevRect{padding + listWidth + gap, buttonY, padding + listWidth + gap + prevWidth,
                buttonY + buttonHeight};
  RECT primaryRect{primaryLeft, buttonY, primaryLeft + primaryWidth, buttonY + buttonHeight};
  const bool canPrev = questionIndex_ > 0 && !submitting_;
  const bool isLast = questionIndex_ + 1 >= request->questions.size();
  const bool canPrimary = !submitting_ && (planMode_ ? !answer.custom.empty()
                                                         : (!isLast || allAnswered()));

  fillRoundRect(dc_, listRect, dp(6), RGB(33, 37, 47));
  drawText(dc_, subFont, RGB(190, 200, 220), L"清单",
           RECT{listRect.left, listRect.top, listRect.right, listRect.bottom},
           DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  addHit(listRect, Action::ShowList);

  fillRoundRect(dc_, prevRect, dp(6), canPrev ? RGB(33, 37, 47) : RGB(27, 30, 37));
  drawText(dc_, subFont, canPrev ? RGB(190, 200, 220) : RGB(83, 90, 104), L"上一题",
           RECT{prevRect.left, prevRect.top, prevRect.right, prevRect.bottom},
           DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  if (canPrev) addHit(prevRect, Action::Previous);

  fillRoundRect(dc_, primaryRect, dp(6),
                canPrimary ? RGB(65, 88, 122) : RGB(31, 36, 47));
  std::wstring primaryText = submitting_ ? L"提交中…"
      : planMode_ ? L"发送修改意见"
      : (isLast ? (allAnswered() ? L"提交回答" : L"还有未答题目") : L"下一题");
  drawText(dc_, titleFont, canPrimary ? RGB(232, 241, 255) : RGB(104, 114, 134),
           primaryText,
           RECT{primaryRect.left, primaryRect.top, primaryRect.right, primaryRect.bottom},
           DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
  if (canPrimary) addHit(primaryRect, (isLast || planMode_) ? Action::Submit : Action::Next);

  DeleteObject(metaFont);
  DeleteObject(questionFont);
  DeleteObject(questionHeadFont);
  DeleteObject(optionFont);
  DeleteObject(optionDescFont);
  DeleteObject(titleFont);
  DeleteObject(subFont);

  auto* pixels = static_cast<uint32_t*>(bits_);
  for (size_t i = 0; i < static_cast<size_t>(width_) * height_; ++i) {
    auto* out = reinterpret_cast<unsigned char*>(&pixels[i]);
    const unsigned int alpha = mask_[i];
    out[0] = static_cast<unsigned char>(out[0] * alpha / 255);
    out[1] = static_cast<unsigned char>(out[1] * alpha / 255);
    out[2] = static_cast<unsigned char>(out[2] * alpha / 255);
    out[3] = static_cast<unsigned char>(alpha);
  }
}

void CardWindow::layoutAndPaint(bool presentNow) {
  if (!bits_ || !dc_) return;
  if (mode_ == Mode::Question) {
    paintQuestion();
  } else {
    paintList();
  }
  if (presentNow) present();
  moveReplyEditor();
}

void CardWindow::present() {
  if (!hwnd_ || !dc_ || !bits_) return;
  HDC screen = GetDC(nullptr);
  if (!screen) return;
  RECT rect{};
  GetWindowRect(hwnd_, &rect);
  POINT destination{rect.left, rect.top};
  POINT source{0, 0};
  SIZE size{width_, height_};
  BLENDFUNCTION blend{};
  blend.BlendOp = AC_SRC_OVER;
  blend.SourceConstantAlpha = 255;
  blend.AlphaFormat = AC_SRC_ALPHA;
  UpdateLayeredWindow(hwnd_, screen, &destination, &size, dc_, &source, 0, &blend, ULW_ALPHA);
  ReleaseDC(nullptr, screen);
}

void CardWindow::show(int x, int y) {
  if (!hwnd_ || !bits_) return;
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, width_, height_, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  present();
  visible_ = true;
  moveReplyEditor();
}

void CardWindow::moveTo(int x, int y) {
  if (!hwnd_ || !visible_) return;
  SetWindowPos(hwnd_, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
  moveReplyEditor();
}

void CardWindow::hide() {
  hideReplyEditor(true);
  if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
  visible_ = false;
}

void CardWindow::showReplyEditor() {
  moveReplyEditor();
  if (!edit_ || !IsWindowVisible(replyWindow_)) return;
  SetForegroundWindow(hwnd_);
  SetForegroundWindow(replyWindow_);
  SetFocus(edit_);
}

void CardWindow::hideReplyEditor(bool commit) {
  if (commit) commitDraft();
  editing_ = false;
  if (replyWindow_) ShowWindow(replyWindow_, SW_HIDE);
}

void CardWindow::commitDraft() {
  if (!edit_ || !editing_ || editPlaceholder_) return;
  const int length = GetWindowTextLengthW(edit_);
  std::wstring value(static_cast<size_t>(length + 1), L'\0');
  if (length > 0) GetWindowTextW(edit_, value.data(), length + 1);
  value = trimWide(value);
  PendingRequest* request = const_cast<PendingRequest*>(currentRequest());
  if (!request || questionIndex_ >= request->questions.size()) return;
  auto& answers = answers_[request->callId];
  if (questionIndex_ >= answers.size()) return;
  QuestionAnswer& answer = answers[questionIndex_];
  if (value.empty()) {
    answer.custom.clear();
  } else {
    answer.option = -1;
    answer.custom = narrow(value);
  }
}

void CardWindow::moveReplyEditor() {
  const PendingRequest* request = currentRequest();
  const bool available = mode_ == Mode::Question && request &&
                         questionIndex_ < request->questions.size() &&
                         request->questions[questionIndex_].isOther;
  if (!available || !hwnd_) {
    if (replyWindow_) ShowWindow(replyWindow_, SW_HIDE);
    return;
  }
  if (!createReplyWindow()) return;
  EnableWindow(edit_, !submitting_);
  if (!editing_) {
    const auto& answers = answers_[request->callId];
    const std::wstring value = questionIndex_ < answers.size()
                                   ? cleanText(answers[questionIndex_].custom) : L"";
    editPlaceholder_ = value.empty();
    suppressEditChange_ = true;
    SetWindowTextW(edit_, editPlaceholder_ ? (planMode_ ? L"输入修改意见" : L"自行回复")
                                           : value.c_str());
    applyRichEditFormat(edit_, 12, editPlaceholder_ ? RGB(151, 164, 184)
                                                       : RGB(255, 255, 255));
    suppressEditChange_ = false;
    editing_ = true;
  }
  if (!visible_) return;
  RECT box{customRect_.left + dp(2), customRect_.top + dp(2),
           customRect_.right - dp(2), customRect_.bottom - dp(2)};
  RECT clipped{};
  if (!IntersectRect(&clipped, &box, &contentRect_)) {
    ShowWindow(replyWindow_, SW_HIDE);
    return;
  }
  RECT cardRect{};
  GetWindowRect(hwnd_, &cardRect);
  const int boxWidth = box.right - box.left;
  const int boxHeight = box.bottom - box.top;
  HRGN rounded = CreateRoundRectRgn(0, 0, boxWidth + 1, boxHeight + 1, dp(7), dp(7));
  HRGN crop = CreateRectRgn(clipped.left - box.left, clipped.top - box.top,
                            clipped.right - box.left, clipped.bottom - box.top);
  CombineRgn(rounded, rounded, crop, RGN_AND);
  DeleteObject(crop);
  SetWindowRgn(replyWindow_, rounded, FALSE);
  ShowScrollBar(edit_, SB_VERT, editOverflow_);
  SetWindowPos(replyWindow_, HWND_TOPMOST, cardRect.left + box.left, cardRect.top + box.top,
               boxWidth, boxHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void CardWindow::addHit(const RECT& rect, Action action, int index) {
  if (rect.right <= rect.left || rect.bottom <= rect.top) return;
  HitRegion hit;
  hit.rect = rect;
  hit.action = action;
  hit.index = index;
  hits_.push_back(hit);
}

CardWindow::HitRegion* CardWindow::hitAt(int x, int y) {
  for (auto it = hits_.rbegin(); it != hits_.rend(); ++it) {
    if (x >= it->rect.left && x < it->rect.right && y >= it->rect.top &&
        y < it->rect.bottom) {
      return &*it;
    }
  }
  return nullptr;
}

void CardWindow::activate(const HitRegion& hit) {
  if (submitting_ && hit.action != Action::HeaderOpen) return;
  if (!submitting_ && hit.action != Action::Submit && hit.action != Action::HeaderOpen) {
    if (!error_.empty() || !status_.empty()) {
      error_.clear();
      status_.clear();
    }
  }
  switch (hit.action) {
    case Action::Row:
      if (hit.index >= 0 && hit.index < static_cast<int>(messages_.size())) {
        if (owner_) SendMessageW(owner_, kRowClick, static_cast<WPARAM>(hit.index), 0);
      }
      break;
    case Action::SwitchPending:
      switchPending(hit.index);
      break;
    case Action::HeaderOpen:
      if (owner_) SendMessageW(owner_, kOpenThread, 0, 0);
      break;
    case Action::Option: {
      if (planMode_) {
        hideReplyEditor(true);
        submitting_ = true;
        layoutAndPaint();
        if (owner_) SendMessageW(owner_, kSubmitPlan, 1, 0);
        break;
      }
      hideReplyEditor(true);
      PendingRequest* request = const_cast<PendingRequest*>(currentRequest());
      if (!request) break;
      auto& answers = answers_[request->callId];
      if (questionIndex_ >= answers.size()) break;
      answers[questionIndex_].option = hit.index;
      answers[questionIndex_].custom.clear();
      layoutAndPaint();
      break;
    }
    case Action::Custom:
      showReplyEditor();
      break;
    case Action::Previous:
      switchQuestion(-1);
      break;
    case Action::Next:
      switchQuestion(1);
      break;
    case Action::Submit:
      submit();
      break;
    case Action::ShowList:
      hideReplyEditor(true);
      if (owner_) SendMessageW(owner_, kShowList, 0, 0);
      break;
  }
}

void CardWindow::switchPending(int delta) {
  if (pending_.size() < 2) return;
  hideReplyEditor(true);
  int next = static_cast<int>(pendingIndex_) + delta;
  if (next < 0) next = static_cast<int>(pending_.size()) - 1;
  if (next >= static_cast<int>(pending_.size())) next = 0;
  pendingIndex_ = static_cast<size_t>(next);
  questionIndex_ = 0;
  resetScroll();
  ensureAnswers();
  layoutAndPaint();
}

void CardWindow::switchQuestion(int delta) {
  const PendingRequest* request = currentRequest();
  if (!request) return;
  int next = static_cast<int>(questionIndex_) + delta;
  if (next < 0 || next >= static_cast<int>(request->questions.size())) return;
  hideReplyEditor(true);
  questionIndex_ = static_cast<size_t>(next);
  resetScroll();
  ensureAnswers();
  layoutAndPaint();
}

void CardWindow::submit() {
  if (submitting_) return;
  if (planMode_) {
    hideReplyEditor(true);
    const auto answers = currentAnswers();
    if (answers.empty() || answers[0].custom.empty()) return;
    submitting_ = true;
    error_.clear();
    status_.clear();
    layoutAndPaint();
    if (owner_) SendMessageW(owner_, kSubmitPlan, 0, 0);
    return;
  }
  if (!allAnswered()) return;
  hideReplyEditor(true);
  if (!allAnswered()) {
    layoutAndPaint();
    return;
  }
  submitting_ = true;
  error_.clear();
  status_.clear();
  layoutAndPaint();
  if (owner_) SendMessageW(owner_, kSubmitQuestion, pendingIndex_, 0);
}

bool CardWindow::allAnswered() const {
  const PendingRequest* request = currentRequest();
  if (!request || request->questions.empty()) return false;
  auto found = answers_.find(request->callId);
  if (found == answers_.end() || found->second.size() != request->questions.size()) return false;
  for (size_t i = 0; i < found->second.size(); ++i) {
    const QuestionAnswer& answer = found->second[i];
    const PendingQuestion& question = request->questions[i];
    if (answer.option >= 0 && static_cast<size_t>(answer.option) < question.options.size()) continue;
    if (question.isOther && !answer.custom.empty()) continue;
    return false;
  }
  return true;
}

void CardWindow::clampScroll() {
  const int maxScroll = std::max(0, contentHeight_ - viewportHeight_);
  scroll_ = std::clamp(scroll_, 0, maxScroll);
}

void CardWindow::resetScroll() {
  scroll_ = 0;
}

void CardWindow::setSubmitting(bool submitting) {
  submitting_ = submitting;
  layoutAndPaint();
}

void CardWindow::setSubmissionResult(bool success, const std::wstring& message) {
  submitting_ = false;
  if (success) {
    error_.clear();
    status_ = message.empty() ? L"已提交，等待 Codex 继续" : message;
  } else {
    status_.clear();
    error_ = message.empty() ? L"提交失败，请打开 Codex 确认" : message;
  }
  layoutAndPaint();
}

void CardWindow::clearSubmissionState() {
  submitting_ = false;
  error_.clear();
  status_.clear();
  layoutAndPaint();
}
