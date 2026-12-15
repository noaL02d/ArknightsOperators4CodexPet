#include "config.h"
#include "image.h"
#include "json.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
std::wstring moduleDirectory() {
  wchar_t buffer[MAX_PATH * 4];
  DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH * 4);
  std::wstring path(buffer, length);
  size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(0, slash);
}

std::wstring environmentPath(const wchar_t* name) {
  wchar_t buffer[MAX_PATH * 4];
  DWORD length = GetEnvironmentVariableW(name, buffer, MAX_PATH * 4);
  return length ? std::wstring(buffer, length) : std::wstring();
}

std::wstring findAssetRoot() {
  std::wstring base = moduleDirectory();
  std::vector<std::wstring> candidates = {
      base + L"\\assets",
      base + L"\\..\\public\\assets",
      base + L"\\..\\..\\public\\assets",
  };
  wchar_t cwd[MAX_PATH * 4];
  DWORD length = GetCurrentDirectoryW(MAX_PATH * 4, cwd);
  if (length) candidates.push_back(std::wstring(cwd, length) + L"\\public\\assets");
  for (const std::wstring& candidate : candidates) {
    wchar_t full[MAX_PATH * 4];
    DWORD size = GetFullPathNameW(candidate.c_str(), MAX_PATH * 4, full, nullptr);
    if (!size || size >= MAX_PATH * 4) continue;
    std::wstring resolved(full, size);
    if (!scanOperators(resolved).empty()) return resolved;
  }
  return base + L"\\assets";
}

std::wstring configDirectory() {
  std::wstring appData = environmentPath(L"APPDATA");
  if (appData.empty()) appData = moduleDirectory();
  std::wstring dir = appData + L"\\ArknightsOperators4CodexPet";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

static PetLayout parseLayout(const mini::Json& root, const OperatorManifest& manifest) {
  PetLayout layout;
  const mini::Json* transitions = root.find("transitions");
  if (transitions && transitions->type == mini::Json::Type::Object) {
    for (const auto& entry : transitions->fields) {
      if (entry.second.type != mini::Json::Type::Object) continue;
      const auto preset = manifest.transitions.find(entry.first);
      const auto defaults =
          preset == manifest.transitions.end() ? LayoutTransition{} : preset->second;
      layout.transitions.emplace(entry.first, parseLayoutTransition(entry.second, defaults));
    }
  }
  const mini::Json* states = root.find("states");
  if (!states || states->type != mini::Json::Type::Object) return layout;
  auto readPoint = [](const mini::Json* point, float& x, float& y) {
    if (!point || point->type != mini::Json::Type::Object) return false;
    const mini::Json* px = point->find("x");
    const mini::Json* py = point->find("y");
    if (!px || !py) return false;
    x = static_cast<float>(px->asNumber(0));
    y = static_cast<float>(py->asNumber(0));
    return std::isfinite(x) && std::isfinite(y);
  };
  for (const auto& entry : states->fields) {
    if (entry.second.type != mini::Json::Type::Object) continue;
    LayoutState state;
    state.hasDot = readPoint(entry.second.find("dot"), state.dotX, state.dotY);
    state.hasCard = readPoint(entry.second.find("card"), state.cardX, state.cardY);
    if (!readPoint(entry.second.find("body"), state.bodyX, state.bodyY))
      state.bodyX = state.bodyY = 0;
    layout.states[entry.first] = state;
  }
  return layout;
}

std::wstring profileDir(const std::string& id) {
  const auto root = configDirectory() + L"\\operators";
  CreateDirectoryW(root.c_str(), nullptr);
  const auto dir = root + L"\\" + widen(id);
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}

std::optional<PetLayout> LayoutStore::read(const OperatorManifest& manifest, bool force) {
  if (force || operatorId != manifest.id) {
    operatorId = manifest.id;
    appliedPath.clear();
    userPath = profileDir(operatorId) + L"\\layout.json";
    legacy = configDirectory() + L"\\layout.json";
    local = moduleDirectory() + L"\\layout.json";
  }
  for (auto* path : {&userPath, &legacy, &local}) {
    WIN32_FILE_ATTRIBUTE_DATA current{};
    if (!GetFileAttributesExW(path->c_str(), GetFileExInfoStandard, &current)) continue;
    if (*path == appliedPath &&
        CompareFileTime(&current.ftLastWriteTime, &applied.ftLastWriteTime) == 0 &&
        current.nFileSizeLow == applied.nFileSizeLow)
      return {};
    std::string text;
    mini::Json root;
    if (!readFileText(*path, text) || !mini::parseJson(text, root) ||
        root.type != mini::Json::Type::Object)
      return {};
    auto owner = root.find("operatorId");
    if ((owner ? owner->asText() : "char_1015_aglna2") != operatorId) continue;
    if (*path == legacy) {
      CopyFileW(legacy.c_str(), (legacy + L".bak").c_str(), TRUE);
      CopyFileW(legacy.c_str(), userPath.c_str(), TRUE);
    }
    appliedPath = *path;
    applied = current;
    return parseLayout(root, manifest);
  }
  if (appliedPath.empty()) return {};
  appliedPath.clear();
  return PetLayout{};
}

void loadConfig(Config& config, const std::wstring& path, bool stateOnly) {
  std::string text;
  if (!readFileText(path, text)) return;
  mini::Json root;
  if (!mini::parseJson(text, root)) return;
  if (const mini::Json* form = root.find("form")) {
    config.form = form->asText("base") == "battle" ? Form::Battle : Form::Base;
  }
  if (const mini::Json* base = root.find("baseState")) {
    std::string value = base->asText("stand");
    config.baseState =
        value == "sit" ? BaseState::Sit : (value == "lie" ? BaseState::Lie : BaseState::Stand);
  }
  if (const mini::Json* battle = root.find("battleState")) {
    std::string value = battle->asText("default");
    config.battleState = value == "skill1"   ? BattleState::Skill1
                         : value == "skill2" ? BattleState::Skill2
                         : value == "skill3" ? BattleState::Skill3
                                             : BattleState::Default;
  }
  if (stateOnly) return;
  if (auto id = root.find("operatorId")) config.operatorId = id->asText();
  if (const mini::Json* scale = root.find("scale")) {
    const double value = scale->asNumber(0.56f);
    if (std::isfinite(value)) config.scale = static_cast<float>(std::clamp(value, 0.4, 2.0));
  }
  auto readPosition = [](const mini::Json* field) {
    const double value = field ? field->asNumber(INT_MIN) : INT_MIN;
    return value >= INT_MIN && value <= INT_MAX ? static_cast<int>(value) : INT_MIN;
  };
  config.x = readPosition(root.find("x"));
  config.y = readPosition(root.find("y"));
  if (const mini::Json* top = root.find("alwaysOnTop")) config.alwaysOnTop = top->asBool(true);
  if (const mini::Json* autostart = root.find("autostart"))
    config.autostart = autostart->asBool(true);
}

void persistConfig(const Config& config, const std::wstring& configPath) {
  const char* form = config.form == Form::Battle ? "battle" : "base";
  const char* baseState = config.baseState == BaseState::Sit
                              ? "sit"
                              : (config.baseState == BaseState::Lie ? "lie" : "stand");
  const char* battleState =
      config.battleState == BattleState::Skill1
          ? "skill1"
          : (config.battleState == BattleState::Skill2
                 ? "skill2"
                 : (config.battleState == BattleState::Skill3 ? "skill3" : "default"));
  char buffer[512];
  snprintf(buffer, sizeof(buffer),
           "{\n  \"version\": 2,\n  \"operatorId\": \"%s\",\n  \"form\": \"%s\",\n  \"baseState\": "
           "\"%s\",\n  \"battleState\": \"%s\",\n"
           "  \"scale\": %.3f,\n  \"x\": %d,\n  \"y\": %d,\n  \"alwaysOnTop\": %s,\n"
           "  \"autostart\": %s\n}\n",
           config.operatorId.c_str(), form, baseState, battleState, config.scale, config.x,
           config.y, config.alwaysOnTop ? "true" : "false", config.autostart ? "true" : "false");
  auto save = [&](const std::wstring& path) {
    const auto temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    const bool ok = WriteFile(file, buffer, DWORD(strlen(buffer)), &written, nullptr) &&
                    written == strlen(buffer);
    CloseHandle(file);
    if (ok) MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
  };
  CopyFileW(configPath.c_str(), (configPath + L".bak").c_str(), TRUE);
  save(configPath);
  save(profileDir(config.operatorId) + L"\\state.json");
}
