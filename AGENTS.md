# AGENTS.md

给在本仓库工作的 AI/agent 的快速索引。人类贡献者请看 `CONTRIBUTING.md`。

## 这是什么

Windows 桌面宠物：把明日方舟干员的 Spine 模型渲染成透明置顶小窗，跟随 Codex 会话状态。
原生实现（MinGW C++ + D3D11 + DirectComposition + spine-cpp 3.8），不是 Electron。

## 先做这些

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Console
native\build\ArknightsPet.exe --snapshot "$env:TEMP\a.png" --form base --base stand
native\build\ArknightsPet.exe --selftest
```

构建约 1 分钟（含 SQLite）。exe 被运行时会锁文件，重建前先结束 `ArknightsPet` 进程。

## 代码入口

- `native/src/main.cpp`：WinMain、窗口、输入、托盘、菜单、帧循环、配置与 layout 读取
- `native/src/spine_player.{h,cpp}`：模型加载、相机、播放、裁剪、命中测试、头部/耳尖基准线
- `native/src/pet_state.h`：形态与技能状态机（纯逻辑，`--selftest` 可打印）
- `native/src/renderer.{h,cpp}`：D3D11 设备、批处理、DirectComposition 交换链、PNG 导出
- `native/plugin/`：本地 Codex 插件清单、Hooks 定义、转发器和安装脚本
- `native/src/hook_pipe.{h,cpp}`：同用户命名管道与按需启动
- `native/src/session.{h,cpp}`：合并插件推送、rollout 变更和只读 SQLite 回执
- `native/src/card_window.{h,cpp}`：消息窗口（GDI 画到 DIB + UpdateLayeredWindow）
- `native/src/codex_ui.{h,cpp}`：计划询问的 Windows UI Automation 提交桥
- `tools/layout-editor/`：布局编辑器（发布版 C++ / WebView2，开发模式可用 Electron，共用 Spine JS），导出 `layout.json`
- `tools/spine-preview/`：逐帧渲染对比工具

## 不变量（改之前先读）

1. 直通 alpha：纹理不预乘、着色器 `texel * color`、混合 `ONE/INV_SRC_ALPHA`。
2. 裁剪用自写凸多边形裁剪，不用 spine-cpp 3.8 的 `SkeletonClipping`（MinGW 下崩溃）。
3. 世界原点 `(0,0)` = 角色脚底中心；`layout.json` 用世界坐标。
4. 相机：`zoom = refH*1.08/H`，`camY = anchorY + zoom*H/2 - zoom*8*dpi`。
5. 60fps 靠 QPC 节拍，不要阻塞帧循环；隐藏时停帧。
6. 动画面向：`skeleton.scaleX = facing`，定位点 x 也要乘 `facing`。
7. 询问卡片固定 320×440 DIP，长选项只滚动不撑高；提交桥不得写回 rollout / SQLite。

## 验证习惯

- 视觉改动：`--snapshot` 出图后用看图工具对比 `native/screenshots/` 或官方预览
- 状态机改动：`--selftest` 对照 README 操作表
- 插件改动：`node scripts/test-hooks.mjs` 在独立管道、临时目录里验证，`--selftest-questions` 检查与文件事件的合并
- 模型异常：`--dump <状态>` 看槽位/附件/包围盒
- 布局改动：跑 `tools/layout-editor/start.cmd`，导出 `layout.json` 后重启宠物验证

## 不要做

- 不要提交 `native/build/`、`release/`、`*.zip`、`layout.json`、`node_modules/`
- 不要改 `public/assets/**` 的纹理尺寸（atlas 坐标依赖原始尺寸）
- 不要把主循环里的 60fps 改成事件驱动以外的写法（透明窗口需要持续合成）
