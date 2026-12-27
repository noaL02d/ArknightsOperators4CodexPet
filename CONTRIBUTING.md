# 贡献指南

## 环境

- Windows 10/11 x64
- MinGW-w64（g++ ≥ 13，需要 C++17；`windres` 用于嵌入清单）
- 可选：Node.js 18+（编辑器的 Electron 开发模式、逐帧预览、资源下载和脚本测试）
- 用 Node.js 22.13+ 执行 `node scripts/test-receipts.mjs` 可验证 SQLite WAL 通知、快速已读及旧回执隔离。`scripts/test-native.ps1` 在支持 `node:sqlite` 时自动执行此测试。

## 构建与验证

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1          # 发布构建
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Console # 带控制台日志
```

常用的非交互验证手段：

| 命令 | 作用 |
|---|---|
| `ArknightsPet.exe --snapshot out.png --form battle --battle skill3 --frames 78` | 离屏渲染任意状态/帧到 PNG |
| `ArknightsPet.exe --selftest` | 打印所有状态转移的动画序列，和策划表对照 |
| `ArknightsPet.exe --dump standIdle` | 打印某动画的槽位、附件、包围盒随时间变化 |
| `npx electron@38 tools/spine-preview/main.js Relax 2.6 out.png base` | 用官方 JS 运行时渲染同一帧做对比 |

提交前至少做一次 `--snapshot`（基建+战斗各一张）确认模型没坏，并跑一次 `--selftest`。

## 代码地图

| 想改什么 | 去哪里 |
|---|---|
| 窗口 / 输入 / 托盘 / 菜单 / 帧循环 | `native/src/main.cpp` |
| 动画状态机（哪个状态播哪个动画） | `native/src/pet_state.h` |
| 模型加载、相机、裁剪、命中测试 | `native/src/spine_player.*` |
| D3D11 / DirectComposition 呈现 | `native/src/renderer.*` |
| 会话监视、已读判定 | `native/src/session.*` |
| Codex 插件、钩子与原生转发器 | `native/plugin/` |
| 本机推送与按需启动 | `native/src/hook_pipe.*` |
| 消息窗口绘制 | `native/src/card_window.*` |

## 必须遵守的约定

1. **贴图不要预乘**。纹理按直通 alpha 上传，片元着色器输出 `texel * vertexColor`，
   混合用 `ONE / ONE_MINUS_SRC_ALPHA`（叠加槽 `ONE / ONE`），与官方 `spine-arknights.js` 一致。
   改成预乘会让眼睛高光和技能发光变暗。
2. **裁剪自己实现**。`ClippingAttachment` 用凸多边形 Sutherland–Hodgman 裁剪；
   spine-cpp 3.8 自带的 `SkeletonClipping::Triangulator` 在 MinGW 下会崩（同一份数据官方 JS 正常）。
3. **相机公式**：`zoom = referenceHeight * 1.08 / 像素高`，
   `cameraY = anchorY + zoom*H/2 - zoom*(8*dpi)`，改渲染时要保证 `spine_player` 与 `main` 里的
   命中/定位用的是同一套。
4. **坐标原点**是角色骨架的 `(0,0)`（脚底中心）。头部框 = 槽位名含 `Head` 的附件包围盒，
   耳尖线 = 含 `Ear` 的包围盒最高点。布局编辑器导出的就是这套世界坐标。
5. **60fps 节拍**：`QueryPerformanceCounter` + `MsgWaitForMultipleObjectsEx`，
   不要在帧循环里加阻塞调用；窗口隐藏时要停帧。
6. **状态机行为对齐 v0.1.0**：改 `pet_state.h` 后跑 `--selftest`，对照 README 的操作表。

## 提交流程

1. 建分支：`git switch -c codex/<简述>`
2. 改代码 + 本地验证（见上）
3. 提交信息用中文简述动作与影响，例如：
   `消息窗口：水平对齐角色头部中心，垂直紧贴头顶`
4. 推送并发 PR；涉及资源体积（PNG/模型）时说明来源与尺寸。

## 发布

用计划打标签的干净检出执行以下命令，将示例版本替换为本次版本。需要登录 GitHub CLI，并拥有发布权限。

```powershell
$version = '1.2.0'
$tag = "v$version"
$pet = "release/ArknightsPet-$version-win64.zip"
$editor = "release/ArknightsPetLayoutEditor-$version-win64.zip"

powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Clean -Version $version -WithEditor
# 构建成功后，分别解压两个 ZIP 并验证主程序。
git tag -a $tag -m $tag
git push origin "refs/tags/$tag"
gh release create $tag $pet $editor --verify-tag --title $tag --generate-notes
```

桌宠 ZIP 包含独立程序、本地插件市场、安装脚本和插件。独立程序和插件各自携带 `pet.json` 声明的干员素材和 Spine 许可证。发布前用 `node scripts/test-hooks.mjs` 验证，并检查解压目录下的 `Install-CodexPlugin.cmd`。更新插件时同步检查 `native/plugin/plugin.json` 的插件版本。
编辑器首次打包从 NuGet 下载固定版本的 WebView2 SDK，后续构建复用经过 SHA-256 校验的缓存。编辑器使用系统的 WebView2 运行时。只打包编辑器时运行 `powershell -NoProfile -ExecutionPolicy Bypass -File native/package-release.ps1 -EditorOnly -Version $version`。
Git 保存源码和构建脚本，两个 ZIP 通过同一 GitHub Release 的 Assets 分发。

## 资源与版权

- 新增干员请用 `scripts/fetch-asset.mjs` 从 PRTS 拉取，不要手工改纹理尺寸；
- 不要提交 `native/build/`、`release/`、`*.zip`、`layout.json` 这类本地产物；
- 角色素材版权归鹰角网络，仅限非商业学习用途。
