#include <windows.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <WebView2.h>

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "layout_io.h"

namespace {
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

constexpr wchar_t kTitle[] = L"Arknights Pet · 布局编辑器";
constexpr wchar_t kPage[] = L"https://editor.pet.example/tools/layout-editor/index.html";
constexpr wchar_t kRuntimeHelp[] = L"https://developer.microsoft.com/microsoft-edge/webview2/";
constexpr UINT kFinish = WM_APP + 1;
HWND window = nullptr;
ComPtr<ICoreWebView2Controller> controller;
editor::LayoutFiles files;
bool smoke = false, testSave = false;
int exitCode = 1;
std::wstring error;

// MinGW provides ComPtr but not WRL's Callback helper. WebView2 holds its own
// reference to each handler for the lifetime of the asynchronous operation.
template <class Interface, class A, class B>
class Handler final : public Interface {
 public:
  using Fn = HRESULT (*)(A, B);
  Handler(REFIID id, Fn fn) : id_(id), fn_(fn) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (id != IID_IUnknown && id != id_) return E_NOINTERFACE;
    *out = static_cast<Interface*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto count = InterlockedDecrement(&refs_);
    if (!count) delete this;
    return count;
  }
  HRESULT STDMETHODCALLTYPE Invoke(A a, B b) override { return fn_(a, b); }

 private:
  LONG refs_ = 1;
  IID id_;
  Fn fn_;
};

template <class Interface, class A, class B>
ComPtr<Interface> callback(REFIID id, HRESULT (*fn)(A, B)) {
  ComPtr<Interface> handler;
  handler.Attach(new Handler<Interface, A, B>(id, fn));
  return handler;
}

#define HANDLER(Type, Fn) callback<Type>(IID_##Type, Fn).Get()

HRESULT finish(std::wstring reason = {}) {
  error = std::move(reason);
  exitCode = error.empty() ? 0 : 1;
  PostMessageW(window, kFinish, 0, 0);
  return S_OK;
}

std::wstring startUrl() {
  std::wstring url(kPage);
  if (smoke) url += testSave ? L"?smoke=1&testSave=1" : L"?smoke=1";
  return url;
}

bool trustedPage(LPWSTR uri) {
  const std::wstring url = uri ? uri : L"";
  CoTaskMemFree(uri);
  // Only isolated test runs may load the page with write-test flags.
  return url == startUrl() ||
         (!smoke && url.rfind(std::wstring(kPage) + L"?id=", 0) == 0 &&
          url.find_first_of(L"&#") == std::wstring::npos);
}

HRESULT onNavigate(ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) {
  LPWSTR uri = nullptr;
  args->get_Uri(&uri);
  return args->put_Cancel(!trustedPage(uri));
}

HRESULT onNewWindow(ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) {
  return args->put_Handled(TRUE);
}

HRESULT onMessage(ICoreWebView2* view, ICoreWebView2WebMessageReceivedEventArgs* args) {
  LPWSTR source = nullptr;
  args->get_Source(&source);
  if (!trustedPage(source)) return S_OK;
  LPWSTR json = nullptr;
  if (FAILED(args->get_WebMessageAsJson(&json)) || !json) return S_OK;
  const auto input = narrow(json);
  CoTaskMemFree(json);
  mini::Json request;
  if (!mini::parseJson(input, request)) return S_OK;
  if (editor::field(request, "method") == "preview-ready") {
    if (smoke) return finish(widen(editor::field(request, "error")));
    return S_OK;
  }
  const auto id = request.find("id");
  if (!id || id->number < 1 || id->number > INT_MAX) return S_OK;
  std::string reply = "{\"id\":" + std::to_string(int(id->number));
  try {
    reply += ",\"result\":" + files.handle(request);
  } catch (const std::exception& e) {
    reply += ",\"error\":" + editor::quote(e.what());
  }
  return view->PostWebMessageAsJson(widen(reply + "}").c_str());
}

void resize() {
  if (!controller) return;
  RECT bounds{};
  GetClientRect(window, &bounds);
  controller->put_Bounds(bounds);
}

HRESULT onController(HRESULT result, ICoreWebView2Controller* created) {
  if (FAILED(result) || !created) return finish(L"无法创建 WebView2 窗口。");
  controller = created;
  ComPtr<ICoreWebView2> view;
  ComPtr<ICoreWebView2_3> v3;
  if (FAILED(created->get_CoreWebView2(&view)) ||
      FAILED(view->QueryInterface(IID_ICoreWebView2_3, reinterpret_cast<void**>(v3.GetAddressOf()))))
    return finish(L"请更新 Microsoft Edge WebView2 运行时。");

  if (FAILED(v3->SetVirtualHostNameToFolderMapping(
          L"editor.pet.example", files.resources.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY)))
    return finish(L"无法加载编辑器资源，请完整解压 ZIP。");
  ComPtr<ICoreWebView2Settings> settings;
  if (SUCCEEDED(view->get_Settings(&settings))) {
    settings->put_AreHostObjectsAllowed(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
  }
  EventRegistrationToken token{};
  if (FAILED(view->add_NavigationStarting(
          HANDLER(ICoreWebView2NavigationStartingEventHandler, onNavigate), &token)) ||
      FAILED(view->add_NewWindowRequested(
          HANDLER(ICoreWebView2NewWindowRequestedEventHandler, onNewWindow), &token)) ||
      FAILED(view->add_WebMessageReceived(
          HANDLER(ICoreWebView2WebMessageReceivedEventHandler, onMessage), &token)))
    return finish(L"无法初始化布局编辑器。");

  resize();
  created->put_IsVisible(TRUE);
  if (FAILED(view->Navigate(startUrl().c_str()))) return finish(L"无法打开编辑器页面。");
  return S_OK;
}

HRESULT onEnvironment(HRESULT result, ICoreWebView2Environment* env) {
  if (FAILED(result) || !env ||
      FAILED(env->CreateCoreWebView2Controller(
          window, HANDLER(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, onController))))
    return finish(L"无法启动 WebView2，请检查运行时和本地缓存目录。");
  return S_OK;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    case WM_SIZE:
      if (controller) controller->put_IsVisible(wp != SIZE_MINIMIZED);
      resize();
      return 0;
    case WM_MOVE:
      if (controller) controller->NotifyParentWindowPositionChanged();
      return 0;
    case WM_SETFOCUS:
      if (controller) controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
      return 0;
    case WM_GETMINMAXINFO: {
      auto* info = reinterpret_cast<MINMAXINFO*>(lp);
      const auto dpi = GetDpiForWindow(hwnd);
      info->ptMinTrackSize = {MulDiv(800, dpi, 96), MulDiv(520, dpi, 96)};
      return 0;
    }
    case WM_DPICHANGED: {
      const auto& r = *reinterpret_cast<RECT*>(lp);
      SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      return 0;
    }
    case WM_TIMER:
      if (smoke && wp == 1) finish(L"等待编辑器预览超时。");
      return 0;
    case WM_CLOSE:
      exitCode = 0;
      [[fallthrough]];
    case kFinish:
      if (controller) controller->Close();
      controller.Reset();
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

int fail(const std::wstring& text, bool runtimeMissing = false) {
  if (smoke) {
    fprintf(stderr, "%s\n", narrow(text).c_str());
  } else if (runtimeMissing) {
    if (MessageBoxW(nullptr, text.c_str(), kTitle, MB_YESNO | MB_ICONWARNING) == IDYES)
      ShellExecuteW(nullptr, L"open", kRuntimeHelp, nullptr, nullptr, SW_SHOWNORMAL);
  } else {
    MessageBoxW(nullptr, text.c_str(), kTitle, MB_OK | MB_ICONERROR);
  }
  return 1;
}

int run(HINSTANCE instance) {
  wchar_t module[32768];
  if (!GetModuleFileNameW(nullptr, module, 32768)) return 1;
  const auto dir = fs::path(module).parent_path();
  files.resources = dir / "resources" / "app";
  if (!fs::is_regular_file(files.resources / "tools/layout-editor/index.html"))
    return fail(L"缺少编辑器页面。请先完整解压 ZIP，再打开编辑器。");

  const auto appData = _wgetenv(L"APPDATA");
  const auto local = _wgetenv(L"LOCALAPPDATA");
  if (!appData || !local) return fail(L"找不到用户配置目录。");
  fs::path scratch;
  if (smoke) scratch = fs::temp_directory_path() /
                       (L"ArknightsPet-Editor-Test-" + std::to_wstring(GetCurrentProcessId()));
  files.profile = (smoke ? scratch : fs::path(appData)) / "ArknightsOperators4CodexPet";
  files.exportFile = (smoke ? scratch : dir) / "layout.json";
  const auto cache = (smoke ? scratch : fs::path(local)) / "ArknightsOperators4CodexPet" /
                     "LayoutEditor" / "WebView2";
  fs::create_directories(cache);

  auto loader = LoadLibraryExW((dir / "WebView2Loader.dll").c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!loader) return fail(L"缺少 WebView2Loader.dll 或版本不匹配，请重新解压编辑器。");
  const auto version = reinterpret_cast<decltype(&GetAvailableCoreWebView2BrowserVersionString)>(
      GetProcAddress(loader, "GetAvailableCoreWebView2BrowserVersionString"));
  const auto create = reinterpret_cast<decltype(&CreateCoreWebView2EnvironmentWithOptions)>(
      GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions"));
  if (!version || !create) return fail(L"WebView2 加载器无效，请重新解压编辑器。");
  LPWSTR installed = nullptr;
  const HRESULT available = version(nullptr, &installed);
  CoTaskMemFree(installed);
  if (FAILED(available))
    return fail(L"需要 Microsoft Edge WebView2 运行时。要打开微软官方下载页吗？", true);

  WNDCLASSW wc{};
  wc.lpfnWndProc = windowProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
  wc.lpszClassName = L"ArknightsPetLayoutEditor";
  if (!RegisterClassW(&wc)) return fail(L"无法注册编辑器窗口。");
  RECT work{};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  const auto dpi = GetDpiForSystem();
  const int width = std::min<int>(work.right - work.left, MulDiv(1280, dpi, 96));
  const int height = std::min<int>(work.bottom - work.top, MulDiv(820, dpi, 96));
  window = CreateWindowExW(0, wc.lpszClassName, kTitle, WS_OVERLAPPEDWINDOW,
                           (work.left + work.right - width) / 2, (work.top + work.bottom - height) / 2,
                           width, height, nullptr, nullptr, instance, nullptr);
  if (!window) return fail(L"无法创建编辑器窗口。");
  if (smoke)
    SetTimer(window, 1, 20000, nullptr);
  else
    ShowWindow(window, SW_SHOWNORMAL);
  if (FAILED(create(nullptr, cache.c_str(), nullptr,
                    HANDLER(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, onEnvironment))))
    finish(L"无法创建 WebView2 环境。");
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (!error.empty()) return fail(error);
  if (smoke && !exitCode) printf("Editor preview: PASS\n");
  return exitCode;
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  for (int i = 1; i < argc; ++i) {
    if (!wcscmp(argv[i], L"--smoke-test")) smoke = true;
    if (!wcscmp(argv[i], L"--test-save")) testSave = true;
  }
  if (argv) LocalFree(argv);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
  int code = 1;
  try {
    code = run(instance);
  } catch (const std::exception& e) {
    code = fail(widen(e.what()));
  }
  CoUninitialize();
  return code;
}
