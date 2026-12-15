#pragma once
#include "pet_state.h"
namespace mini {
struct Json;
}
struct LayoutTransition {
  float mix = 0.16f;
  float x = 0.0f;
  float y = 0.0f;
};

struct OperatorManifest {
  std::string id;
  std::string name;
  std::wstring directory;
  std::wstring skelPath[2];
  std::wstring atlasPath[2];
  std::map<std::string, std::string> animations[2];
  std::map<std::string, LayoutTransition> transitions;
  std::string rootBone = "F_All";
  float rootClamp = 0;
  bool limitRoot = false;
  std::string hipBone = "F_Hip";
  float referenceHeight = 520.0f;
  float referenceWidth = 600.0f;
  std::wstring avatarPath;
  std::vector<std::string> unmapped[2];
  std::array<Behavior, 7> behavior;
  std::vector<std::string> bodySlots, headSlots, earSlots;
  Capabilities caps;
  bool valid = false;
};

struct LayoutState {
  bool hasDot = false;
  bool hasCard = false;
  float dotX = 0.0f;
  float dotY = 0.0f;
  float cardX = 0.0f;
  float cardY = 0.0f;
  float bodyX = 0.0f;
  float bodyY = 0.0f;
};

struct PetLayout {
  std::map<std::string, LayoutState> states;
  std::map<std::string, LayoutTransition> transitions;
};

bool loadOperatorManifest(const std::wstring& assetRoot, const std::string& id,
                          OperatorManifest& out);
LayoutTransition parseLayoutTransition(const mini::Json& json, LayoutTransition defaults = {});

struct OperatorInfo {
  std::string id, name;
};
std::vector<OperatorInfo> scanOperators(const std::wstring& root);
bool resolveClips(OperatorManifest& manifest, int model, const std::vector<std::string>& clips);
const char* stateName(int index);
