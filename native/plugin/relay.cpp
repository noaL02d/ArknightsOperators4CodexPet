#include "hook_pipe.h"
#include "json.h"

#include <cstdio>
#include <string_view>

namespace {

using mini::Json;

std::string field(const Json& root, const char* key) {
  const auto* value = root.find(key);
  return value ? value->asText() : std::string{};
}

std::string quote(std::string_view text) {
  std::string out = "\"";
  for (unsigned char c : text) {
    if (c < ' ') {
      const char* hex = "0123456789abcdef";
      out += "\\u00";
      out += hex[c >> 4];
      out += hex[c & 15];
    } else {
      if (c == '"' || c == '\\') out += '\\';
      out += c;
    }
  }
  return out + '"';
}

// Only the fields rendered by the question card cross the pipe.
std::string questions(const Json& value) {
  if (value.type == Json::Type::String) return quote(value.text);
  if (value.type == Json::Type::Bool) return value.boolean ? "true" : "false";
  if (value.type == Json::Type::Array) {
    std::string out = "[";
    for (const auto& item : value.items) {
      if (out.size() > 1) out += ',';
      out += questions(item);
    }
    return out + ']';
  }
  std::string out = "{";
  for (auto key : {"questions", "id", "header", "title", "question", "isOther", "is_other",
                   "options", "label", "description"}) {
    if (auto child = value.find(key)) {
      if (out.size() > 1) out += ',';
      out += quote(key) + ':' + questions(*child);
    }
  }
  return out + '}';
}

std::string excerpt(std::string text) {
  if (text.size() <= 768) return text;
  size_t end = 768;
  while (end && (text[end] & 0xc0) == 0x80) --end;
  return text.substr(0, end) + "...";
}

void forward(const Json& root, bool launch) {
  const auto event = field(root, "hook_event_name");
  if (event == "Stop") std::puts("{}");
  if (!field(root, "agent_id").empty()) return;
  const auto session = field(root, "session_id");
  const auto turn = field(root, "turn_id");
  if (session.size() != 36 || (event != "SessionEnd" && (turn.empty() || turn.size() > 128)))
    return;

  auto cwd = field(root, "cwd");
  const auto base = cwd.substr(cwd.find_last_of("\\/") + 1);
  std::string out = "{\"event\":" + quote(event) + ",\"session_id\":" + quote(session) +
                    ",\"turn_id\":" + quote(turn) + ",\"project\":" + quote(excerpt(base));
  const auto* input = root.find("tool_input");
  const auto tool = field(root, "tool_name");
  if (event == "PreToolUse" || event == "PostToolUse") {
    const auto call = field(root, "tool_use_id");
    if (call.empty() || call.size() > 256) return;
    out += ",\"call_id\":" + quote(call) + ",\"name\":" + quote(tool);
    if (event == "PreToolUse" && input && tool == "send_message_to_user_async") {
      out += ",\"detail\":" + quote(excerpt(field(*input, "message")));
    } else if (tool == "request_user_input" || tool == "request_user_input_async") {
      if (event == "PreToolUse" && input) {
        out += ",\"arguments\":" + questions(*input);
      } else if (event == "PostToolUse" && tool == "request_user_input_async") {
        auto response = root.find("tool_response");
        Json parsed;
        if (response && response->type == Json::Type::String &&
            mini::parseJson(response->text, parsed))
          response = &parsed;
        const auto* accepted = response ? response->find("accepted") : nullptr;
        if (accepted && accepted->asBool()) return;  // Still waiting for the user's reply.
      }
    } else {
      return;
    }
  } else if (event == "PermissionRequest") {
    auto reason = input ? field(*input, "description") : std::string{};
    out += ",\"detail\":" + quote(excerpt(reason.empty() ? tool : reason));
  } else if (event == "Stop") {
    const auto message = field(root, "last_assistant_message");
    out += ",\"detail\":" + quote(excerpt(message));
    const auto start = message.find("<proposed_plan>");
    const auto end = message.find("</proposed_plan>");
    if (start != std::string::npos && end != std::string::npos && end > start + 15 &&
        end - start <= 32768)
      out += ",\"plan\":" + quote(message.substr(start + 15, end - start - 15));
  } else if (event != "UserPromptSubmit" && event != "Interrupt" && event != "SessionEnd" &&
             event != "PreModelRequest") {
    return;
  }
  out += '}';
  if (launch && event == "UserPromptSubmit")
    hookpipe::sendOrLaunch(out);
  else
    hookpipe::send(out);
}

}  // namespace

int main(int argc, char** argv) {
  // An optional shared App Server client can wake the existing watcher. Never
  // launch the pet or accept a caller-supplied read decision through this path.
  if (argc == 2 && std::string_view(argv[1]) == "--receipts-changed")
    return hookpipe::send(R"({"event":"ReadStateChanged"})") ? 0 : 1;
  // Drain stdin even if the payload exceeds our limit. A hook never decides an approval,
  // blocks a turn, or writes diagnostics containing prompts or tool results.
  constexpr size_t limit = 4 << 20;
  std::string input;
  char buffer[8192];
  DWORD count;
  while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), buffer, sizeof(buffer), &count, nullptr) && count)
    if (input.size() <= limit) input.append(buffer, count);
  Json root;
  if (input.size() <= limit && mini::parseJson(input, root))
    forward(root, argc == 2 && std::string_view(argv[1]) == "--launch");
  return 0;
}
