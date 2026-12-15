#include "operator.h"
#include "image.h"
#include "json.h"
#include <algorithm>
#include <filesystem>
#include <cmath>
#include <cctype>
namespace fs = std::filesystem;
LayoutTransition parseLayoutTransition(const mini::Json& json, LayoutTransition defaults) {
  auto number = [&](const char* key, float fallback) {
    const mini::Json* value = json.find(key);
    float result = value ? static_cast<float>(value->asNumber(fallback)) : fallback;
    return std::isfinite(result) ? result : fallback;
  };
  return {std::max(0.0f, number("mix", defaults.mix)), number("x", defaults.x),
          number("y", defaults.y)};
}

const char* stateName(int i) {
  static const char* names[] = {"stand", "sit", "lie", "default", "skill1", "skill2", "skill3"};
  return names[i];
}

static bool safePath(const std::string& path) {
  const auto p = fs::u8path(path);
  return !path.empty() && !p.has_root_path() && path.find(':') == std::string::npos &&
         std::find(p.begin(), p.end(), "..") == p.end();
}

static void strings(const mini::Json* value, std::vector<std::string>& out) {
  if (!value) return;
  out.clear();
  for (const auto& key : value->items)
    if (!key.asText().empty()) out.push_back(key.text);
}

bool loadOperatorManifest(const std::wstring& assetRoot, const std::string& id,
                          OperatorManifest& out) {
  out = OperatorManifest();
  if (id.empty() || id.size() > 120 ||
      id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-#") !=
          std::string::npos)
    return false;
  out.id = id;
  std::wstring directory = assetRoot + L"\\operators\\" + widen(id);
  std::string text;
  if (!readFileText(directory + L"\\pet.json", text)) return false;
  mini::Json root;
  if (!mini::parseJson(text, root)) return false;
  if (root.find("version") &&
      (root.find("version")->asNumber() < 1 || root.find("version")->asNumber() > 2))
    return false;
  if (root.find("id") && root.find("id")->asText() != id) return false;
  if (auto v = root.find("spineVersion");
      v && v->asText().rfind("3.8.", 0) != 0 && v->asText() != "3.8")
    return false;
  if (auto anchors = root.find("anchors")) {
    if (auto hip = anchors->find("hip")) out.hipBone = hip->asText("F_Hip");
    strings(anchors->find("body"), out.bodySlots);
    strings(anchors->find("head"), out.headSlots);
    strings(anchors->find("ear"), out.earSlots);
  }
  for (int i = 0; i < 7; ++i) {
    auto& a = out.behavior[i];
    std::string key = stateName(i);
    if (i < 3) {
      a.click = {"interact"};
      a.move = "move";
    } else {
      a.enterForm = {"start"};
      a.exitForm = {"die"};
      a.click = {"attack"};
      if (i > 3) {
        a.enter = {key + "Begin"};
        a.enterForm = a.enter;
        a.exit = {key + "End"};
        a.exitForm = {key + "Die"};
        a.click = {key + "Loop"};
        a.move = key + "Move";
      }
    }
    auto behavior = root.find("behavior");
    auto spec = behavior ? behavior->find(key.c_str()) : nullptr;
    if (!spec) continue;
    strings(spec->find("enter"), a.enter);
    strings(spec->find("exit"), a.exit);
    strings(spec->find("enterForm"), a.enterForm);
    strings(spec->find("exitForm"), a.exitForm);
    strings(spec->find("click"), a.click);
    strings(spec->find("lift"), a.lift);
    strings(spec->find("land"), a.land);
    if (auto move = spec->find("move")) a.move = move->asText();
    if (auto drag = spec->find("draggable")) a.draggable = drag->asBool(true);
  }
  out.directory = directory;
  out.name = root.find("name") ? root.find("name")->asText(id) : id;
  out.rootBone = root.find("rootBone") ? root.find("rootBone")->asText("F_All") : "F_All";
  if (auto clamp = root.find("rootClamp")) {
    out.limitRoot = true;
    out.rootClamp = static_cast<float>(clamp->asNumber(80));
  }
  if (auto h = root.find("referenceHeight")) out.referenceHeight = float(h->asNumber(520));
  if (auto w = root.find("referenceWidth")) out.referenceWidth = float(w->asNumber(600));
  if (auto transitions = root.find("transitions")) {
    for (const auto& entry : transitions->fields) {
      if (entry.second.type == mini::Json::Type::Object)
        out.transitions.emplace(entry.first, parseLayoutTransition(entry.second));
    }
  }
  if (const mini::Json* avatar = root.find("avatar")) {
    if (!safePath(avatar->asText())) return false;
    out.avatarPath = directory + L"\\" + widen(avatar->asText());
  }
  const mini::Json* models = root.find("models");
  const mini::Json* animations = root.find("animations");
  if (!models || !(out.referenceHeight > 0 && out.referenceWidth > 0 && out.rootClamp >= 0 &&
                   out.referenceWidth / out.referenceHeight >= 0.1 &&
                   out.referenceWidth / out.referenceHeight <= 4))
    return false;
  const char* names[2] = {"base", "battle"};
  for (int i = 0; i < 2; ++i) {
    const mini::Json* model = models->find(names[i]);
    if (!model) continue;
    const mini::Json* skel = model->find("skel");
    const mini::Json* atlas = model->find("atlas");
    if (!skel || !atlas || !safePath(skel->asText()) || !safePath(atlas->asText())) return false;
    out.skelPath[i] = directory + L"\\" + widen(skel->asText());
    out.atlasPath[i] = directory + L"\\" + widen(atlas->asText());
    const mini::Json* anims = animations ? animations->find(names[i]) : nullptr;
    if (!anims) continue;
    for (const auto& entry : anims->fields) {
      if (entry.second.type == mini::Json::Type::String) {
        out.animations[i][entry.first] = entry.second.text;
      }
    }
  }
  if (out.skelPath[0].empty() && out.skelPath[1].empty()) return false;
  out.valid = true;
  return true;
}

std::vector<OperatorInfo> scanOperators(const std::wstring& root) {
  std::vector<OperatorInfo> result;
  std::error_code ec;
  for (fs::directory_iterator it(fs::path(root) / "operators", ec), end; !ec && it != end;
       it.increment(ec)) {
    OperatorManifest manifest;
    if (it->is_directory(ec) &&
        loadOperatorManifest(root, it->path().filename().u8string(), manifest))
      result.push_back({manifest.id, manifest.name});
  }
  std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
  return result;
}

bool resolveClips(OperatorManifest& m, int model, const std::vector<std::string>& clips) {
  auto& names = m.animations[model];
  auto lower = [](std::string key) {
    for (char& c : key) c = char(std::tolower(static_cast<unsigned char>(c)));
    return key;
  };
  std::map<std::string, std::string> actual;
  for (const auto& c : clips) actual[lower(c)] = c;
  auto guess = [&](const std::string& key, const std::string& clip) {
    auto it = actual.find(lower(clip));
    if (it != actual.end()) names.emplace(key, it->second);
  };
  if (!model) {
    guess("standIdle", "Relax");
    guess("standIdle", "Idle");
    guess("sitIdle", "Sit");
    guess("lieIdle", "Sleep");
    guess("interact", "Interact");
    guess("move", "Move");
  } else {
    for (const char* key : {"idle", "attack", "start", "die"}) guess(key, key);
    for (int i = 1; i <= 3; ++i)
      for (const char* part : {"Idle", "Loop", "Begin", "End", "Die", "Move"})
        guess("skill" + std::to_string(i) + part, "Skill_" + std::to_string(i) + "_" + part);
  }
  for (auto it = names.begin(); it != names.end();) {
    auto clip = actual.find(lower(it->second));
    if (clip == actual.end())
      it = names.erase(it);
    else {
      it->second = clip->second;
      ++it;
    }
  }
  const char* keys[] = {"standIdle",  "sitIdle",    "lieIdle",   "idle",
                        "skill1Idle", "skill2Idle", "skill3Idle"};
  for (int i = model ? 3 : 0; i < (model ? 7 : 3); ++i) {
    std::string key = keys[i];
    if (i > 3 && !names.count(key)) key = std::string(stateName(i)) + "Loop";
    if (!names.count(key)) continue;
    m.caps.idle[i] = key;
    auto& a = m.caps.actions[i] = m.behavior[i];
    for (auto* sequence :
         {&a.enter, &a.exit, &a.enterForm, &a.exitForm, &a.click, &a.lift, &a.land})
      sequence->erase(std::remove_if(sequence->begin(), sequence->end(),
                                     [&](const auto& n) { return !names.count(n); }),
                      sequence->end());
    if (!names.count(a.move)) a.move.clear();
  }
  return m.caps.first(Form(model)) >= 0;
}
