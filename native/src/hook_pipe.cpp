#include "hook_pipe.h"

#include <aclapi.h>
#include <sddl.h>

#include <memory>

namespace hookpipe {
namespace {

using Handle = std::unique_ptr<void, decltype(&CloseHandle)>;
constexpr DWORD kIoTimeoutMs = 250;

struct Endpoint {
  std::wstring name, sid, readyName;
  DWORD session = 0;
  struct {
    TOKEN_USER user;
    BYTE storage[SECURITY_MAX_SID_SIZE];
  } tokenInfo;

  bool init() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    Handle closeToken(token, CloseHandle);
    DWORD bytes = 0;
    LPWSTR text = nullptr;
    if (!GetTokenInformation(token, TokenUser, &tokenInfo, sizeof(tokenInfo), &bytes) ||
        !ProcessIdToSessionId(GetCurrentProcessId(), &session) ||
        !ConvertSidToStringSidW(tokenInfo.user.User.Sid, &text))
      return false;
    sid = text;
    LocalFree(text);
    const auto key = L"ArknightsPet.Hooks." + sid + L"." + std::to_wstring(session);
    name = L"\\\\.\\pipe\\" + key;
    wchar_t suffix[65];
    DWORD len = GetEnvironmentVariableW(L"ARKNIGHTS_PET_TEST_PIPE", suffix, 65);
    if (len >= 65) return false;
    if (len > 0) {
      for (DWORD i = 0; i < len; ++i) {
        const wchar_t c = suffix[i];
        if (!(c >= L'a' && c <= L'z') && !(c >= L'A' && c <= L'Z') && !(c >= L'0' && c <= L'9'))
          return false;
      }
      name += std::wstring(L".test.") + suffix;
    } else {
      readyName = L"Local\\" + key + L".Ready";
    }
    return true;
  }

  // The name alone doesn't authenticate a server that got there first.
  bool ownsServer(HANDLE pipe) const {
    ULONG peer = 0;
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!GetNamedPipeServerSessionId(pipe, &peer) || session != peer ||
        GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr,
                        nullptr, nullptr, &descriptor) != ERROR_SUCCESS)
      return false;
    bool match = owner && EqualSid(owner, tokenInfo.user.User.Sid);
    LocalFree(descriptor);
    return match;
  }
};

bool waitPending(HANDLE pipe, OVERLAPPED& op, HANDLE stop, DWORD timeout, DWORD& bytes) {
  HANDLE events[] = {op.hEvent, stop};
  bool done = WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout) == WAIT_OBJECT_0;
  if (!done) CancelIoEx(pipe, &op);
  // The OVERLAPPED and the buffer must outlive cancellation as well as normal completion.
  return GetOverlappedResult(pipe, &op, &bytes, TRUE) && done;
}

bool startPet() {
  std::wstring path(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
  if (!length || length >= path.size()) return false;
  path.resize(length);
  const auto slash = path.rfind(L'\\');
  if (slash == std::wstring::npos) return false;
  const auto dir = path.substr(0, slash + 1);
  const auto exe = dir + L"ArknightsPet.exe";
  auto command = L"\"" + exe + L"\" --plugin";
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                      nullptr, dir.c_str(), &startup, &process))
    return false;
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  return true;
}

bool waitForPet(const Endpoint& endpoint, bool launch) {
  if (endpoint.readyName.empty()) return false;  // Isolated tests never launch a desktop app.
  // A short turn can finish while the first prompt is still starting the renderer.
  HANDLE event = launch ? CreateEventW(nullptr, TRUE, FALSE, endpoint.readyName.c_str())
                        : OpenEventW(SYNCHRONIZE, FALSE, endpoint.readyName.c_str());
  if (!event) return false;
  const bool first = launch && GetLastError() != ERROR_ALREADY_EXISTS;
  Handle ready(event, CloseHandle);
  return (!first || startPet()) && WaitForSingleObject(event, 1500) == WAIT_OBJECT_0;
}

bool deliver(const std::string& utf8, bool launch) {
  Endpoint endpoint;
  if (utf8.empty() || utf8.size() > kMaxMessage || !endpoint.init()) return false;
  ULONGLONG deadline = GetTickCount64() + kIoTimeoutMs;
  bool waited = false;
  constexpr DWORD flags = FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS;
  HANDLE raw;
  while (true) {
    raw = CreateFileW(endpoint.name.c_str(), FILE_WRITE_DATA | READ_CONTROL, 0, nullptr,
                      OPEN_EXISTING, flags, nullptr);
    if (raw != INVALID_HANDLE_VALUE) break;
    const DWORD error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND && !waited && waitForPet(endpoint, launch)) {
      waited = true;
      deadline = GetTickCount64() + kIoTimeoutMs;
      continue;
    }
    if (error != ERROR_PIPE_BUSY) return false;
    launch = false;
    const auto now = GetTickCount64();
    if (now >= deadline || !WaitNamedPipeW(endpoint.name.c_str(), DWORD(deadline - now)))
      return false;
  }
  Handle pipe(raw, CloseHandle);
  if (!endpoint.ownsServer(raw)) return false;
  Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
  if (!event) return false;
  OVERLAPPED op{};
  op.hEvent = event.get();
  DWORD bytes = 0;
  if (!WriteFile(raw, utf8.data(), DWORD(utf8.size()), &bytes, &op) &&
      (GetLastError() != ERROR_IO_PENDING || !waitPending(raw, op, nullptr, kIoTimeoutMs, bytes)))
    return false;
  return bytes == utf8.size();
}

}  // namespace

bool send(const std::string& utf8) { return deliver(utf8, false); }

bool sendOrLaunch(const std::string& utf8) { return deliver(utf8, true); }

void listen(HANDLE stopEvent, const std::function<void(const std::string&)>& onMessage,
            const std::function<void()>& onReady) {
  Endpoint endpoint;
  if (!stopEvent || !endpoint.init()) return;
  Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr), CloseHandle);
  if (!event) return;
  SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, FALSE};
  const auto acl = L"O:" + endpoint.sid + L"D:P(A;;GA;;;" + endpoint.sid + L")";
  if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
          acl.c_str(), SDDL_REVISION_1, &security.lpSecurityDescriptor, nullptr))
    return;
  constexpr DWORD access = PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE;
  constexpr DWORD mode = PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS;
  HANDLE raw = CreateNamedPipeW(endpoint.name.c_str(), access, mode, 1, 0, kMaxMessage,
                                kIoTimeoutMs, &security);
  LocalFree(security.lpSecurityDescriptor);
  if (raw == INVALID_HANDLE_VALUE) return;
  Handle pipe(raw, CloseHandle);
  std::string buffer(kMaxMessage, '\0');
  Handle ready(endpoint.readyName.empty()
                   ? nullptr
                   : CreateEventW(nullptr, TRUE, FALSE, endpoint.readyName.c_str()),
               CloseHandle);
  if (ready) SetEvent(ready.get());
  if (onReady) onReady();
  while (WaitForSingleObject(stopEvent, 0) == WAIT_TIMEOUT) {
    OVERLAPPED op{};
    op.hEvent = event.get();
    DWORD bytes = 0;
    if (!ConnectNamedPipe(raw, &op)) {
      const DWORD error = GetLastError();
      if (error == ERROR_IO_PENDING) {
        if (!waitPending(raw, op, stopEvent, INFINITE, bytes)) break;
      } else if (error != ERROR_PIPE_CONNECTED && error != ERROR_NO_DATA) {
        break;
      }
    }
    ULONG peer = 0;
    op = {};
    op.hEvent = event.get();
    bool ok = GetNamedPipeClientSessionId(raw, &peer) && peer == endpoint.session &&
              (ReadFile(raw, buffer.data(), kMaxMessage, &bytes, &op) ||
               (GetLastError() == ERROR_IO_PENDING &&
                waitPending(raw, op, stopEvent, kIoTimeoutMs, bytes)));
    DisconnectNamedPipe(raw);
    if (ok && bytes) onMessage(buffer.substr(0, bytes));
  }
}

}  // namespace hookpipe
