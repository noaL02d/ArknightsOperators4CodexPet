#include "codex_ui.h"

#include <windows.h>

#include <shellapi.h>
#include <uiautomation.h>
#include <uiautomationclient.h>
#include <uiautomationcore.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "image.h"

namespace {

template <typename T>
class ComPtr {
 public:
  ComPtr() = default;
  ComPtr(const ComPtr&) = delete;
  ComPtr& operator=(const ComPtr&) = delete;
  ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
  ComPtr& operator=(ComPtr&& other) noexcept {
    if (this != &other) {
      reset();
      ptr_ = other.ptr_;
      other.ptr_ = nullptr;
    }
    return *this;
  }
  ~ComPtr() { reset(); }

  T* get() const { return ptr_; }
  T** put() {
    reset();
    return &ptr_;
  }
  T* operator->() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }

  void reset() {
    if (ptr_) {
      ptr_->Release();
      ptr_ = nullptr;
    }
  }

 private:
  T* ptr_ = nullptr;
};

struct Bstr {
  BSTR value = nullptr;
  ~Bstr() {
    if (value) SysFreeString(value);
  }
};

struct UiElement {
  ComPtr<IUIAutomationElement> element;
  std::wstring name;
  RECT rect{};
  int controlType = 0;
  bool offscreen = false;
  bool enabled = false;
};

struct WindowSearch {
  HWND window = nullptr;
  long long area = 0;
};

struct ChildSearch {
  HWND window = nullptr;
  long long area = 0;
};

std::wstring trimText(std::wstring value) {
  auto isSpace = [](wchar_t c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
  };
  while (!value.empty() && isSpace(value.front())) value.erase(value.begin());
  while (!value.empty() && isSpace(value.back())) value.pop_back();
  return value;
}

std::wstring normalize(std::wstring value) {
  value = trimText(std::move(value));
  std::wstring result;
  bool space = false;
  for (wchar_t c : value) {
    if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
      space = true;
      continue;
    }
    if (space && !result.empty()) result.push_back(L' ');
    space = false;
    result.push_back(c);
  }
  while (!result.empty() &&
         (result.back() == L'.' || result.back() == L'…' || result.back() == L'。')) {
    result.pop_back();
  }
  return result;
}

bool startsWith(const std::wstring& text, const std::wstring& prefix) {
  return text.size() >= prefix.size() &&
         text.compare(0, prefix.size(), prefix) == 0;
}

std::wstring windowClass(HWND window) {
  wchar_t buffer[256]{};
  GetClassNameW(window, buffer, 256);
  return buffer;
}

std::wstring windowTitle(HWND window) {
  wchar_t buffer[512]{};
  GetWindowTextW(window, buffer, 512);
  return buffer;
}

bool isCodexProcess(HWND window) {
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  if (!pid) return false;
  HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (!process) return false;
  wchar_t path[MAX_PATH * 4]{};
  DWORD size = MAX_PATH * 4;
  bool ok = QueryFullProcessImageNameW(process, 0, path, &size) != FALSE;
  CloseHandle(process);
  if (!ok) return false;
  std::wstring name(path, size);
  const size_t slash = name.find_last_of(L"\\/");
  if (slash != std::wstring::npos) name = name.substr(slash + 1);
  return _wcsicmp(name.c_str(), L"ChatGPT.exe") == 0;
}

BOOL CALLBACK enumWindowProc(HWND window, LPARAM data) {
  auto* search = reinterpret_cast<WindowSearch*>(data);
  if (!IsWindowVisible(window)) return TRUE;
  if (windowClass(window) != L"Chrome_WidgetWin_1") return TRUE;
  if (!isCodexProcess(window)) return TRUE;
  RECT rect{};
  if (!GetWindowRect(window, &rect)) return TRUE;
  const long long area = static_cast<long long>(rect.right - rect.left) *
                         static_cast<long long>(rect.bottom - rect.top);
  if (area > search->area) {
    search->area = area;
    search->window = window;
  }
  return TRUE;
}

HWND findCodexWindow() {
  WindowSearch search;
  EnumWindows(enumWindowProc, reinterpret_cast<LPARAM>(&search));
  return search.window;
}

BOOL CALLBACK enumChildProc(HWND window, LPARAM data) {
  auto* search = reinterpret_cast<ChildSearch*>(data);
  if (windowClass(window) != L"Chrome_RenderWidgetHostHWND") return TRUE;
  RECT rect{};
  if (!GetWindowRect(window, &rect)) return TRUE;
  const long long area = static_cast<long long>(rect.right - rect.left) *
                         static_cast<long long>(rect.bottom - rect.top);
  if (area > search->area) {
    search->area = area;
    search->window = window;
  }
  return TRUE;
}

HWND findRendererWindow(HWND mainWindow) {
  ChildSearch search;
  EnumChildWindows(mainWindow, enumChildProc, reinterpret_cast<LPARAM>(&search));
  return search.window ? search.window : mainWindow;
}

bool initializeAutomation(ComPtr<IUIAutomation>& automation) {
  const HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_IUIAutomation,
                                      reinterpret_cast<void**>(automation.put()));
  return SUCCEEDED(hr) && automation;
}

bool collectElements(IUIAutomation* automation, IUIAutomationElement* root,
                     std::vector<UiElement>& output) {
  if (!automation || !root) return false;
  ComPtr<IUIAutomationCondition> condition;
  if (FAILED(automation->CreateTrueCondition(condition.put()))) return false;
  ComPtr<IUIAutomationElementArray> array;
  if (FAILED(root->FindAll(TreeScope_Descendants, condition.get(), array.put()))) return false;
  int length = 0;
  if (FAILED(array->get_Length(&length))) return false;
  output.clear();
  output.reserve(static_cast<size_t>(std::min(length, 3000)));
  for (int i = 0; i < length && i < 3000; ++i) {
    ComPtr<IUIAutomationElement> element;
    if (FAILED(array->GetElement(i, element.put())) || !element) continue;
    UiElement item;
    Bstr name;
    if (SUCCEEDED(element->get_CurrentName(&name.value)) && name.value) item.name = name.value;
    item.name = normalize(std::move(item.name));
    if (FAILED(element->get_CurrentBoundingRectangle(&item.rect))) continue;
    element->get_CurrentControlType(&item.controlType);
    BOOL flag = FALSE;
    element->get_CurrentIsOffscreen(&flag);
    item.offscreen = flag != FALSE;
    flag = FALSE;
    element->get_CurrentIsEnabled(&flag);
    item.enabled = flag != FALSE;
    item.element = std::move(element);
    output.push_back(std::move(item));
  }
  return !output.empty();
}

bool matchesLabel(const std::wstring& name, const std::string& label) {
  const std::wstring target = normalize(widen(label));
  if (target.empty()) return false;
  if (name == target || startsWith(name, target)) return true;
  return target.size() >= 2 && name.find(target) != std::wstring::npos &&
         name.size() <= target.size() + 160;
}

bool nameIn(const std::wstring& name, std::initializer_list<const wchar_t*> choices) {
  for (const wchar_t* choice : choices) {
    if (name == choice) return true;
  }
  return false;
}

bool getScrollItem(IUIAutomationElement* element, ComPtr<IUIAutomationScrollItemPattern>& pattern) {
  return SUCCEEDED(element->GetCurrentPatternAs(
      UIA_ScrollItemPatternId, IID_IUIAutomationScrollItemPattern,
      reinterpret_cast<void**>(pattern.put()))) &&
         pattern;
}

bool getInvoke(IUIAutomationElement* element, ComPtr<IUIAutomationInvokePattern>& pattern) {
  return SUCCEEDED(element->GetCurrentPatternAs(
      UIA_InvokePatternId, IID_IUIAutomationInvokePattern,
      reinterpret_cast<void**>(pattern.put()))) &&
         pattern;
}

bool getValue(IUIAutomationElement* element, ComPtr<IUIAutomationValuePattern>& pattern) {
  return SUCCEEDED(element->GetCurrentPatternAs(
      UIA_ValuePatternId, IID_IUIAutomationValuePattern,
      reinterpret_cast<void**>(pattern.put()))) &&
         pattern;
}

bool clickElement(IUIAutomationElement* element) {
  if (!element) return false;
  ComPtr<IUIAutomationScrollItemPattern> scroll;
  if (getScrollItem(element, scroll)) scroll->ScrollIntoView();

  ComPtr<IUIAutomationInvokePattern> invoke;
  if (getInvoke(element, invoke) && SUCCEEDED(invoke->Invoke())) return true;

  ComPtr<IUIAutomationSelectionItemPattern> selection;
  if (SUCCEEDED(element->GetCurrentPatternAs(
          UIA_SelectionItemPatternId, IID_IUIAutomationSelectionItemPattern,
          reinterpret_cast<void**>(selection.put()))) &&
      selection) {
    if (SUCCEEDED(selection->Select())) return true;
  }

  ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
  if (SUCCEEDED(element->GetCurrentPatternAs(
          UIA_LegacyIAccessiblePatternId, IID_IUIAutomationLegacyIAccessiblePattern,
          reinterpret_cast<void**>(legacy.put()))) &&
      legacy) {
    if (SUCCEEDED(legacy->DoDefaultAction())) return true;
  }
  return false;
}

bool setElementText(IUIAutomationElement* element, const std::wstring& text) {
  if (!element) return false;
  ComPtr<IUIAutomationValuePattern> value;
  if (getValue(element, value)) {
    BOOL readOnly = TRUE;
    value->get_CurrentIsReadOnly(&readOnly);
    if (!readOnly) {
      BSTR bstr = SysAllocString(text.c_str());
      const HRESULT hr = value->SetValue(bstr);
      SysFreeString(bstr);
      if (SUCCEEDED(hr)) return true;
    }
  }
  ComPtr<IUIAutomationLegacyIAccessiblePattern> legacy;
  if (SUCCEEDED(element->GetCurrentPatternAs(
          UIA_LegacyIAccessiblePatternId, IID_IUIAutomationLegacyIAccessiblePattern,
          reinterpret_cast<void**>(legacy.put()))) &&
      legacy) {
    BSTR bstr = SysAllocString(text.c_str());
    const HRESULT hr = legacy->SetValue(bstr);
    SysFreeString(bstr);
    if (SUCCEEDED(hr)) return true;
  }
  return false;
}

void sleepMs(int milliseconds) {
  std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

std::vector<UiElement> snapshot(IUIAutomation* automation, IUIAutomationElement* root) {
  std::vector<UiElement> elements;
  collectElements(automation, root, elements);
  return elements;
}

bool inQuestionArea(const UiElement& element, const RECT& window) {
  const long long width = static_cast<long long>(window.right) - window.left;
  const long long height = static_cast<long long>(window.bottom) - window.top;
  const int centerX = (element.rect.left + element.rect.right) / 2;
  const int centerY = (element.rect.top + element.rect.bottom) / 2;
  return centerX >= window.left + static_cast<int>(width * 0.28) &&
         centerY >= window.top + static_cast<int>(height * 0.35);
}

bool hasQuestion(const std::vector<UiElement>& elements, const PendingQuestion& question,
                 const RECT& window) {
  const std::wstring expected = normalize(widen(question.question));
  if (expected.empty()) return false;
  for (const UiElement& element : elements) {
    if (element.offscreen) continue;
    if (element.controlType != UIA_TextControlTypeId &&
        element.controlType != UIA_GroupControlTypeId) continue;
    if (element.name == expected ||
        (element.name.size() <= expected.size() + 80 &&
         element.name.find(expected) != std::wstring::npos)) return true;
  }
  return false;
}

const UiElement* findOption(const std::vector<UiElement>& elements,
                            const std::vector<std::string>& labels, const RECT& window) {
  for (const std::string& label : labels) {
    for (const UiElement& element : elements) {
      if (element.offscreen || !element.enabled) continue;
      if (!inQuestionArea(element, window)) continue;
      if (element.controlType != UIA_ButtonControlTypeId &&
          element.controlType != UIA_ListItemControlTypeId &&
          element.controlType != UIA_RadioButtonControlTypeId) {
        continue;
      }
      if (matchesLabel(element.name, label)) return &element;
    }
  }
  return nullptr;
}

const UiElement* findNamedButton(const std::vector<UiElement>& elements,
                                 std::initializer_list<const wchar_t*> names,
                                 const RECT& window) {
  for (const UiElement& element : elements) {
    if (element.offscreen || !element.enabled) continue;
    if (!inQuestionArea(element, window)) continue;
    if (element.controlType != UIA_ButtonControlTypeId) continue;
    if (nameIn(element.name, names)) return &element;
  }
  return nullptr;
}

const UiElement* waitForNamedButton(IUIAutomation* automation, IUIAutomationElement* root,
                                    std::initializer_list<const wchar_t*> names,
                                    int timeoutMs, std::vector<UiElement>& elements,
                                    const RECT& window) {
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    elements = snapshot(automation, root);
    if (const UiElement* found = findNamedButton(elements, names, window)) return found;
    sleepMs(120);
  }
  return nullptr;
}

const UiElement* findEditNear(const std::vector<UiElement>& elements, const RECT& panel) {
  const UiElement* best = nullptr;
  int bestDistance = INT_MAX;
  for (const UiElement& element : elements) {
    if (element.offscreen || !element.enabled) continue;
    if (element.controlType != UIA_EditControlTypeId) continue;
    const int centerX = (element.rect.left + element.rect.right) / 2;
    const int centerY = (element.rect.top + element.rect.bottom) / 2;
    if (centerX < panel.left || centerX > panel.right || centerY < panel.top ||
        centerY > panel.bottom) {
      continue;
    }
    const int distance = std::abs(centerY - (panel.top + panel.bottom) / 2);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = &element;
    }
  }
  return best;
}

RECT panelBounds(const std::vector<const UiElement*>& options) {
  RECT panel{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
  for (const UiElement* option : options) {
    if (!option) continue;
    panel.left = std::min(panel.left, option->rect.left);
    panel.top = std::min(panel.top, option->rect.top);
    panel.right = std::max(panel.right, option->rect.right);
    panel.bottom = std::max(panel.bottom, option->rect.bottom);
  }
  if (panel.left == INT_MAX) return RECT{0, 0, 0, 0};
  panel.top -= 320;
  panel.bottom += 140;
  panel.left -= 80;
  panel.right += 80;
  return panel;
}

bool waitForQuestion(IUIAutomation* automation, IUIAutomationElement* root,
                     const PendingQuestion& question, int timeoutMs,
                     std::vector<UiElement>& elements, const UiElement*& option,
                     const RECT& window) {
  std::vector<std::string> labels;
  for (const auto& choice : question.options) labels.push_back(choice.label);
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(timeoutMs);
  while (std::chrono::steady_clock::now() < deadline) {
    elements = snapshot(automation, root);
    option = findOption(elements, labels, window);
    if (hasQuestion(elements, question, window) &&
        (option || question.options.empty())) return true;
    sleepMs(120);
  }
  return false;
}

bool openThread(const std::string& threadId) {
  const std::wstring url = widen("codex://threads/" + threadId);
  HINSTANCE result =
      ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNOACTIVATE);
  return reinterpret_cast<INT_PTR>(result) > 32;
}

}  // namespace

bool codexUiSubmit(const PendingRequest& request, const std::vector<QuestionAnswer>& answers,
                   CodexUiResult& result) {
  result = {};
  if (request.questions.empty()) {
    result.message = L"没有可提交的问题";
    return false;
  }
  if (answers.size() != request.questions.size()) {
    result.message = L"回答数量与问题数量不一致";
    return false;
  }

  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool uninitialize = SUCCEEDED(com);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
    result.message = L"无法初始化 Windows UI Automation";
    return false;
  }

  ComPtr<IUIAutomation> automation;
  if (!initializeAutomation(automation)) {
    if (uninitialize) CoUninitialize();
    result.message = L"无法创建 Windows UI Automation";
    return false;
  }

  HWND mainWindow = findCodexWindow();
  if (!mainWindow) {
    if (uninitialize) CoUninitialize();
    result.message = L"未找到 Codex 桌面窗口";
    return false;
  }
  if (IsIconic(mainWindow)) ShowWindow(mainWindow, SW_RESTORE);

  HWND renderer = findRendererWindow(mainWindow);
  ComPtr<IUIAutomationElement> root;
  if (FAILED(automation->ElementFromHandle(renderer, root.put())) || !root) {
    if (uninitialize) CoUninitialize();
    result.message = L"无法读取 Codex 窗口内容";
    return false;
  }
  RECT rootRect{};
  root->get_CurrentBoundingRectangle(&rootRect);

  openThread(request.threadId);
  sleepMs(650);
  SetForegroundWindow(mainWindow);
  sleepMs(150);
  root.reset();
  renderer = findRendererWindow(mainWindow);
  if (!renderer || FAILED(automation->ElementFromHandle(renderer, root.put())) || !root) {
    if (uninitialize) CoUninitialize();
    result.message = L"无法切换到 Codex 目标会话";
    return false;
  }
  root->get_CurrentBoundingRectangle(&rootRect);

  std::vector<UiElement> elements;
  const UiElement* option = nullptr;
  if (!waitForQuestion(automation.get(), root.get(), request.questions.front(), 1600, elements, option,
                       rootRect)) {
    root.reset();
    renderer = findRendererWindow(findCodexWindow());
    if (!renderer ||
        FAILED(automation->ElementFromHandle(renderer, root.put())) || !root ||
        (root->get_CurrentBoundingRectangle(&rootRect),
         !waitForQuestion(automation.get(), root.get(), request.questions.front(), 5000, elements, option,
                          rootRect))) {
      if (uninitialize) CoUninitialize();
      result.message = L"未找到 Codex 询问面板，请打开会话确认";
      return false;
    }
  }

  bool sentFinal = false;
  for (size_t q = 0; q < request.questions.size(); ++q) {
    const PendingQuestion& question = request.questions[q];
    std::vector<std::string> labels;
    for (const auto& opt : question.options) labels.push_back(opt.label);
    option = nullptr;
    if (!waitForQuestion(automation.get(), root.get(), question, 5000, elements, option,
                         rootRect)) {
      if (uninitialize) CoUninitialize();
      result.message = L"Codex 当前问题与卡片不一致，请打开会话确认";
      return false;
    }

    const QuestionAnswer& answer = answers[q];
    bool selected = false;
    if (answer.option >= 0 &&
        static_cast<size_t>(answer.option) < question.options.size()) {
      const std::string& label = question.options[answer.option].label;
      for (const UiElement& element : elements) {
        if (element.offscreen || !element.enabled) continue;
        if (!inQuestionArea(element, rootRect)) continue;
        if ((element.controlType == UIA_ButtonControlTypeId ||
             element.controlType == UIA_ListItemControlTypeId ||
             element.controlType == UIA_RadioButtonControlTypeId) &&
            matchesLabel(element.name, label)) {
          selected = clickElement(element.element.get());
          break;
        }
      }
    } else if (question.isOther && !answer.custom.empty()) {
      std::vector<const UiElement*> optionElements;
      for (const UiElement& element : elements) {
        if (element.offscreen || !element.enabled) continue;
        if (!inQuestionArea(element, rootRect)) continue;
        if (element.controlType == UIA_ButtonControlTypeId ||
            element.controlType == UIA_ListItemControlTypeId ||
            element.controlType == UIA_RadioButtonControlTypeId) {
          for (const auto& opt : question.options) {
            if (matchesLabel(element.name, opt.label)) {
              optionElements.push_back(&element);
              break;
            }
          }
        }
      }
      const RECT panel = panelBounds(optionElements);
      const UiElement* edit = findEditNear(elements, panel);
      if (!edit) {
        const UiElement* other =
            findNamedButton(elements,
                            {L"其他", L"Other", L"自行回复", L"Or write your own response"},
                            rootRect);
        if (other && clickElement(other->element.get())) {
          sleepMs(250);
          elements = snapshot(automation.get(), root.get());
          edit = findEditNear(elements, panel);
        }
      }
      if (edit && setElementText(edit->element.get(), widen(answer.custom))) {
        selected = true;
      }
    }
    if (!selected) {
      if (uninitialize) CoUninitialize();
      result.message = L"无法操作 Codex 询问选项";
      return false;
    }

    const bool last = q + 1 >= request.questions.size();
    sleepMs(250);
    elements = snapshot(automation.get(), root.get());
    if (!last && hasQuestion(elements, request.questions[q + 1], rootRect)) continue;

    const UiElement* action =
        last ? waitForNamedButton(automation.get(), root.get(),
                                  {L"发送", L"Send", L"提交", L"Submit", L"完成"}, 2200,
                                  elements, rootRect)
             : waitForNamedButton(automation.get(), root.get(),
                                  {L"下一步", L"Next", L"继续", L"Continue"}, 2200,
                                  elements, rootRect);
    if (action && clickElement(action->element.get())) {
      if (last) sentFinal = true;
      sleepMs(300);
      continue;
    }
    if (last) {
      const UiElement* send =
          waitForNamedButton(automation.get(), root.get(),
                             {L"发送", L"Send", L"提交", L"Submit"}, 1800, elements,
                             rootRect);
      if (send && clickElement(send->element.get())) {
        sentFinal = true;
        continue;
      }
      if (uninitialize) CoUninitialize();
      result.message = L"未找到 Codex 的提交按钮";
      return false;
    } else {
      if (uninitialize) CoUninitialize();
      result.message = L"未找到 Codex 的下一题按钮";
      return false;
    }
  }

  if (!sentFinal) {
    if (uninitialize) CoUninitialize();
    result.message = L"未完成 Codex 询问提交";
    return false;
  }
  if (uninitialize) CoUninitialize();
  result.ok = true;
  result.message = L"已提交回答";
  return true;
}

std::string codexUiDump() {
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool uninitialize = SUCCEEDED(com);
  std::string output;
  ComPtr<IUIAutomation> automation;
  if (!initializeAutomation(automation)) {
    if (uninitialize) CoUninitialize();
    return "UIA initialization failed\n";
  }
  HWND mainWindow = findCodexWindow();
  if (!mainWindow) {
    if (uninitialize) CoUninitialize();
    return "ChatGPT window not found\n";
  }
  HWND renderer = findRendererWindow(mainWindow);
  ComPtr<IUIAutomationElement> root;
  if (FAILED(automation->ElementFromHandle(renderer, root.put())) || !root) {
    if (uninitialize) CoUninitialize();
    return "UIA root not found\n";
  }
  std::vector<UiElement> elements;
  collectElements(automation.get(), root.get(), elements);
  for (const UiElement& element : elements) {
    if (element.name.empty()) continue;
    if (element.controlType != UIA_ButtonControlTypeId &&
        element.controlType != UIA_EditControlTypeId &&
        element.controlType != UIA_TextControlTypeId) {
      continue;
    }
    char line[1024];
    std::snprintf(line, sizeof(line), "type=%d off=%d enabled=%d rect=%ld,%ld,%ld,%ld %s\n",
                  element.controlType, element.offscreen ? 1 : 0, element.enabled ? 1 : 0,
                  element.rect.left, element.rect.top, element.rect.right, element.rect.bottom,
                  narrow(element.name).c_str());
    output += line;
  }
  if (uninitialize) CoUninitialize();
  return output;
}

bool codexUiPlanAction(const PendingPlan& plan, const std::string& revision,
                       bool implement, CodexUiResult& result) {
  result = {};
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  const bool uninitialize = SUCCEEDED(com);
  if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
    result.message = L"无法初始化 UI Automation";
    return false;
  }
  ComPtr<IUIAutomation> automation;
  if (!initializeAutomation(automation) || !openThread(plan.threadId)) {
    if (uninitialize) CoUninitialize();
    result.message = L"无法打开计划所在会话";
    return false;
  }
  sleepMs(650);
  HWND mainWindow = findCodexWindow();
  HWND renderer = mainWindow ? findRendererWindow(mainWindow) : nullptr;
  ComPtr<IUIAutomationElement> root;
  if (!renderer || FAILED(automation->ElementFromHandle(renderer, root.put())) || !root) {
    if (uninitialize) CoUninitialize();
    result.message = L"无法读取 Codex 会话界面";
    return false;
  }
  std::vector<UiElement> elements = snapshot(automation.get(), root.get());
  if (implement) {
    const UiElement* action = nullptr;
    for (const UiElement& element : elements) {
      if (element.offscreen || !element.enabled ||
          element.controlType != UIA_ButtonControlTypeId) continue;
      if (nameIn(element.name, {L"实施计划", L"执行计划", L"Implement plan",
                                L"Implement this plan"})) {
        action = &element;
        break;
      }
    }
    if (!action || !clickElement(action->element.get())) {
      result.message = L"未找到 Codex 的实施入口，已打开原会话，请在那里点击实施计划";
      if (uninitialize) CoUninitialize();
      return false;
    }
    result.ok = true;
    result.message = L"已在 Codex 中启动实施计划";
  } else {
    if (revision.empty()) {
      result.message = L"请输入修改意见";
      if (uninitialize) CoUninitialize();
      return false;
    }
    bool planMode = false;
    const UiElement* composer = nullptr;
    for (const UiElement& element : elements) {
      if (element.offscreen || !element.enabled) continue;
      if (element.controlType == UIA_ButtonControlTypeId &&
          nameIn(element.name, {L"计划", L"Plan"})) planMode = true;
      if (element.controlType == UIA_EditControlTypeId &&
          element.rect.right - element.rect.left > 250 &&
          (!composer || element.rect.bottom > composer->rect.bottom)) composer = &element;
    }
    if (!planMode || !composer ||
        !setElementText(composer->element.get(), widen(revision))) {
      result.message = L"无法确认计划模式或填写修改意见，已打开原会话";
      if (uninitialize) CoUninitialize();
      return false;
    }
    sleepMs(150);
    elements = snapshot(automation.get(), root.get());
    const UiElement* send = nullptr;
    for (const UiElement& element : elements) {
      if (element.offscreen || !element.enabled ||
          element.controlType != UIA_ButtonControlTypeId) continue;
      if (nameIn(element.name, {L"发送", L"Send", L"提交"})) {
        send = &element;
        break;
      }
    }
    if (!send || !clickElement(send->element.get())) {
      result.message = L"修改意见已填入 Codex，请在原会话确认发送";
      if (uninitialize) CoUninitialize();
      return false;
    }
    result.ok = true;
    result.message = L"已发送修改意见";
  }
  if (uninitialize) CoUninitialize();
  return true;
}
