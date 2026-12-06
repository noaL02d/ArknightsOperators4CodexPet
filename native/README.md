# native · 原生桌宠

MinGW C++17 + Direct3D 11 + DirectComposition + spine-cpp 3.8 的 Windows 桌宠。
项目总览、操作说明、布局编辑器见仓库根目录的 [README](../README.md)；
开发约定和常见坑见 [CONTRIBUTING](../CONTRIBUTING.md)。

## 构建

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Console   # 保留日志
```

两种构建都生成 `build/ArknightsPet.exe` 与 `build/assets`。
普通构建同时生成 `../release/ArknightsPet-win64.zip`，`-Version` 可在包名中加入版本号。
加 `-WithEditor` 会额外生成独立的布局编辑器 ZIP，首次打包需要下载 Electron 运行时。
`-Console` 用于调试，跳过 ZIP 打包。
构建脚本会按源文件/头文件时间戳增量编译，切换 `-Console` 会重建全部对象。

## 源码

| 文件 | 职责 |
|---|---|
| `src/main.cpp` | WinMain、窗口与 DPI、输入/拖拽/缩放、托盘与菜单、帧循环、config/layout 读取 |
| `src/pet_state.h` | 形态/技能状态机，输出 `PetPlan`（纯逻辑，可 `--selftest`） |
| `src/spine_player.*` | 模型加载、动画状态、相机、裁剪、命中三角形、头部/耳尖基准 |
| `src/renderer.*` | D3D11 设备、批处理、交换链 + DirectComposition、PNG 导出 |
| `src/session.*` | `~/.codex/sessions` 增量 tail、`state_5.sqlite` 未读回执 |
| `src/card_window.*` | 消息窗口（GDI → DIB → UpdateLayeredWindow） |
| `src/codex_ui.*` | 计划询问的 UI Automation 定位与提交桥接 |
| `src/json.h` / `src/image.*` | 极简 JSON parser、PNG 读写（stb） |
| `vendor/spine-cpp/` | 官方 Spine 3.8 运行时 |
| `vendor/sqlite/` | SQLite amalgamation（只读） |

## 渲染要点

- 窗口：`WS_EX_NOREDIRECTIONBITMAP` + `CreateSwapChainForComposition` + `IDCompositionVisual`，
  预乘 alpha 由 DWM 合成，不做 GPU 回读。
- 贴图直通 alpha，着色器 `texel * vertexColor`，混合 `ONE/INV_SRC_ALPHA`（叠加槽 `ONE/ONE`）。
  这与 `public/vendor/spine-arknights.js` 一致，改成预乘会让眼睛高光和技能发光变暗。
- `ClippingAttachment` 用自写凸多边形裁剪（Sutherland–Hodgman）。spine-cpp 3.8 自带的
  `SkeletonClipping` 在 MinGW 下会崩在 `Triangulator::triangulate`。
- 帧循环用 QPC 定 60fps，`MsgWaitForMultipleObjectsEx` 等消息；窗口隐藏时完全停帧。

## 运行期文件

| 路径 | 内容 |
|---|---|
| `%APPDATA%\ArknightsOperators4CodexPet\config.json` | 形态、状态、缩放、位置、置顶、自启 |
| `%APPDATA%\ArknightsOperators4CodexPet\layout.json` | 布局编辑器导出的逐状态偏移（可删） |
| `~/.codex/session_index.jsonl`、`~/.codex/sessions/**` | 会话来源 |
| `~/.codex/state_5.sqlite` | `thread_read_receipts` 未读回执 |

## 调试

```powershell
build\ArknightsPet.exe --snapshot out.png --form battle --battle skill3 --scale 1.6 --frames 78
build\ArknightsPet.exe --selftest
build\ArknightsPet.exe --selftest-questions
build\ArknightsPet.exe --dump-codex-ui
build\ArknightsPet.exe --dump standIdle
```

`--snapshot` 走离屏渲染路径（不建窗口），`--selftest` 只跑状态机，`--dump` 输出槽位/附件/包围盒变化。
`--selftest-questions` 验证计划询问解析，`--dump-codex-ui` 输出当前 Codex 询问面板附近的无障碍元素。
