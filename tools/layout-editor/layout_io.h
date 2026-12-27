#pragma once

#include <windows.h>

#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>

#include "image.h"
#include "json.h"

namespace editor {
namespace fs = std::filesystem;

inline std::string quote(const std::string& value) {
  std::string json = "\"";
  for (char ch : value) {
    if (ch == '\\' || ch == '"') json += '\\';
    json += static_cast<unsigned char>(ch) < 32 ? ' ' : ch;
  }
  return json + '"';
}

inline std::string field(const mini::Json& obj, const char* key) {
  const auto value = obj.find(key);
  return value ? value->asText() : std::string{};
}

// The page can select a discovered operator, never a filesystem path.
class LayoutFiles {
 public:
  fs::path resources;
  fs::path profile;
  fs::path exportFile;

  std::string handle(const mini::Json& request) {
    const auto method = field(request, "method");
    if (method == "catalog") return catalog();

    const auto id = field(request, "operatorId");
    if (!operators_.count(id)) throw std::runtime_error("无效的干员 ID");
    const auto target = profile / "operators" / id / "layout.json";
    if (method == "load-layout") {
      for (const auto& path : {target, profile / "layout.json", exportFile}) {
        if (!fs::exists(path)) continue;
        std::string text;
        mini::Json data;
        if (!readFileText(path.native(), text) || !mini::parseJson(text, data) ||
            data.type != mini::Json::Type::Object)
          throw std::runtime_error("无法读取布局文件 " + path.u8string());
        const auto owner = data.find("operatorId");
        if ((owner ? owner->asText() : "char_1015_aglna2") == id) return text;
      }
      return "{}";
    }
    if (method != "save-layout") throw std::runtime_error("未知的编辑器请求");
    const auto text = field(request, "text");
    mini::Json data;
    if (!mini::parseJson(text, data) || field(data, "operatorId") != id ||
        !data.find("states") || data.find("states")->type != mini::Json::Type::Object)
      throw std::runtime_error("无效的布局数据");
    write(target, text);
    if (auto copy = request.find("exportCopy"); copy && copy->asBool()) {
      write(exportFile, text);
      return quote(exportFile.u8string());
    }
    return quote(target.u8string());
  }

 private:
  std::set<std::string> operators_;

  std::string catalog() {
    operators_.clear();
    const auto root = resources / "public" / "assets" / "operators";
    std::set<std::string> ids;
    for (const auto& entry : fs::directory_iterator(root)) {
      const auto id = entry.path().filename().u8string();
      if (entry.is_directory() && id.size() <= 120 &&
          id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-#")
              == std::string::npos)
        ids.insert(id);
    }
    std::string json = "[";
    for (const auto& id : ids) {
      std::string text;
      mini::Json data;
      if (!readFileText((root / id / "pet.json").native(), text) || !mini::parseJson(text, data) ||
          !data.find("models") || (data.find("id") && field(data, "id") != id))
        continue;
      if (!operators_.empty()) json += ',';
      json += "{\"id\":" + quote(id) + ",\"manifest\":" + text + "}";
      operators_.insert(id);
    }
    return json + "]";
  }

  static void write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    const auto tmp = path.native() + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
      throw std::runtime_error("无法创建临时文件，请检查目录写入权限");
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), DWORD(text.size()), &written, nullptr) &&
                    written == text.size();
    CloseHandle(file);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      DeleteFileW(tmp.c_str());
      throw std::runtime_error("无法保存 " + path.u8string());
    }
  }
};
}  // namespace editor
