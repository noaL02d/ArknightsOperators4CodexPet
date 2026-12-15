#pragma once
#include "operator.h"
#include <windows.h>
#include <optional>
struct Config {
  std::string operatorId;
  Form form = Form::Base;
  BaseState baseState = BaseState::Stand;
  BattleState battleState = BattleState::Default;
  float scale = 0.56f;
  int x = INT_MIN;
  int y = INT_MIN;
  bool alwaysOnTop = true;
  bool autostart = true;
};

std::wstring configDirectory();
std::wstring findAssetRoot();
std::wstring profileDir(const std::string& id);
void loadConfig(Config& config, const std::wstring& path, bool stateOnly = false);
void persistConfig(const Config& config, const std::wstring& path);

class LayoutStore {
 public:
  std::optional<PetLayout> read(const OperatorManifest& manifest, bool force = false);

 private:
  std::wstring appliedPath, userPath, legacy, local;
  std::string operatorId;
  WIN32_FILE_ATTRIBUTE_DATA applied{};
};
