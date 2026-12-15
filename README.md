# ArknightsOperators4CodexPet

把《明日方舟》干员小人做成 Codex 桌面宠物。当前内置：**予愿安洁莉娜**。

原生 Windows 实现：**MinGW C++17 + Direct3D 11 + DirectComposition + 官方 spine-cpp 3.8**。
桌宠为单进程原生应用，可见时以 60 FPS 为目标，隐藏时停止渲染。仅独立编辑器和逐帧预览工具使用 Electron。

![内置干员的七种状态](native/screenshots/states.png)

**新版可以在托盘直接切换干员。** 将本地干员包放入 `assets/operators/<id>/`，从「干员 → 重新扫描」选择。各干员独立记忆形态、状态和布局。

> 历史版本：`v0.1.0` 是重构前的 Electron 实现（归档，pre-release）；`v1.0.0` 是原生首版；
> `v1.1.0` 加入 Codex 会话消息窗口，`v1.2.0` 加入布局编辑器与计划询问卡片。

## 特性

- Spine 3.8 骨骼动画，支持仅基建、仅战斗和双模型。后台准备新干员，成功后替换当前干员
- 内置干员有站、坐、躺三种基建姿势，以及默认和三个技能战斗状态
- `ClippingAttachment` 裁剪：眨眼时眼球被眼皮裁掉，武器遮罩同样生效
- DirectComposition 合成，逐像素透明，透明处点击穿透
- 所有动画共用世界原点。基建姿势按平均髋部位置对齐，战斗沿用待机偏移。播放时保留动作原始位移
- 会话提示点和终端风格消息窗口支持等待回答、失败、运行中和完成四类状态
- 计划询问卡片：等待回答的 `request_user_input` 优先弹出，支持完整选项、自行回复和滚轮浏览；计划完成后可输入修改意见或打开 Codex 的实施入口
- 托盘菜单、开机启动、单实例、配置持久化、Per-Monitor V2 DPI
- 独立布局编辑器：逐状态调整圆点 / 消息窗口 / 人物位置，带坐标轴与头部框

## 快速开始

**用发布包（推荐）**

1. 在 [GitHub Releases](https://github.com/noaL02d/ArknightsOperators4CodexPet/releases/latest) 的 Assets 下下载
   `ArknightsPet-<版本>-win64.zip`。
2. 解压到任意目录，保持 `assets` 与 `ArknightsPet.exe` 同级，双击运行。
3. 托盘图标右键 → 勾选「随 Windows 启动」。

**从源码构建**

需要 MinGW-w64（g++ 支持 C++17）和 windres：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1
```

普通构建生成 `native/build/ArknightsPet.exe` 和 `native/build/assets`，并打包为 `release/ArknightsPet-win64.zip`。
双击 `ArknightsPet.exe` 即可打开桌宠。加 `-Version 1.2.0` 可生成带版本号的 ZIP，`-WithEditor` 会额外生成编辑器 ZIP。
加 `-Console` 会保留控制台日志，并跳过打包。
维护者发布步骤见 [贡献指南](CONTRIBUTING.md#发布)。

## 操作

下表适用于内置干员。其他干员根据实际动作生成菜单和侧键循环顺序。

| 操作 | 基建形态 | 战斗形态 |
|---|---|---|
| 鼠标前侧键 | 切换形态 | 切换形态 |
| 鼠标后侧键 | 站 / 坐 / 躺 | 默认 / 技能一 / 技能二 / 技能三 |
| 左键单击 | 交互动画 | 攻击 / 技能循环 |
| 左键双击 | 播放单击动画并打开 Codex | 同左 |
| 左键拖动 | 走路并移动窗口 | 技能二 / 三可移动；默认 / 技能一无移动 |
| 拖拽中滚轮 | 缩放，鼠标下的角色位置保持不变 | 同左 |
| 拖拽中按中键 | 大小恢复 56% | 同左 |
| 点击小圆点 | 打开 / 关闭消息窗口 | 同左 |
| 计划询问出现 | 自动弹出固定尺寸询问卡片；点击选项或“自行回复”后提交 | 同左 |
| 询问卡片内滚轮 | 上下浏览完整问题和选项 | 同左 |
| 右键 | 打开菜单（形态、状态、大小、置顶、开机启动、退出） | 同左 |

提示点跟随角色头部，反向时镜像。颜色依次优先显示等待回答（琥珀）、失败（红）、运行（蓝）、完成（青绿）、空闲（灰）。多个待处理会话会显示数量。
新提问、完成、计划完成和失败会自动展开卡片，开始或继续执行只更新状态。卡片不会定时消失，点击 × 或提示点可以收起。同一事件不会因重复轮询再次弹窗。
窗口优先放在角色上方，空间不足时尝试两侧和下方。鼠标操作卡片或输入时暂停自动跟随。

点击卡片后可用方向键选择会话或切换题目，数字键选择选项，Page Up / Down 滚动，Esc 收起。在自定义输入框里按 Enter 换行，Ctrl+Enter 确认。计划入口仍需明确点击。

询问卡片保持 320 × 440 DIP，不随问题或选项长度改变；长内容在卡片内滚动。
选项与自定义回复通过 Windows UI Automation 驱动 Codex 自己的询问面板提交，
不会写回 rollout 或 SQLite；UI 自动化失败时会保留答案并提示打开 Codex。

## 布局编辑器

在同一 [GitHub Release](https://github.com/noaL02d/ArknightsOperators4CodexPet/releases/latest) 下载 `ArknightsPetLayoutEditor-<版本>-win64.zip`，解压后双击 `ArknightsPetLayoutEditor.exe`。编辑器自带运行时，与桌宠共用用户布局目录，可以解压到单独的位置。

在源码目录中开发编辑器时，可以用以下命令启动：

```powershell
tools\layout-editor\start.cmd
```

启动脚本优先使用项目里已安装的 Electron，找不到时会调用 `npx --yes electron@38`。

- 左侧先选干员，再选状态，可预览已映射动画、拖动时间轴；滚轮缩放画布
- 世界原点 = 骨架脚底中心，黄色虚线标记共用基线，十字标记髋部或躯干中心，红色 X 轴 / 绿色 Y 轴，50 单位网格
- 每帧画出**头部包围盒**（青色虚线）与**耳尖水平线**（黄色虚线）
- 「拖动对象」里选 圆点 / 消息窗口 / 人物 直接拖；也可以在右侧直接输入数值
- 「头部框（当前状态整个动画）」给出上/下/左/右四条边的最小、最大、平均值
- 「动画衔接」按起始和目标动画分别设置混合时长、目标 X/Y 偏移，并可预览。例如「基建·坐 → Interact」只调整坐姿触发的点击动画
- 调整自动保存到 `%APPDATA%\ArknightsOperators4CodexPet\operators\<id>\layout.json`。运行中的宠物会自动读取，衔接设置在下次触发对应动画时生效。「导出 layout.json」会在编辑器 EXE 同级目录保存一份副本，源码模式下保存到仓库根目录

点击「当前项自动定位」可取消某一项覆盖。桌宠读取布局后按状态覆盖 `dot`（圆点世界坐标）、`card`（消息窗口底边中点）、
`body`（人物整体偏移）；未覆盖的项目使用自动布局。角色反向时 x 自动镜像。

## 文件结构

```
native/                 原生程序（MinGW 构建）
  src/main.cpp            窗口、输入、菜单、托盘、帧循环与调度
  src/config.*            用户配置、旧布局迁移与热更新
  src/operator.*          干员发现、清单、动作识别和能力解析
  src/presentation.h      提醒去重与卡片位置选择
  src/spine_player.*      Spine 加载、状态机播放、相机、裁剪、命中测试
  src/pet_state.h         根据可用动作生成交互与切换步骤
  src/renderer.*          D3D11 + DirectComposition 交换链、批处理
  src/session.*           Codex 会话监视（tail rollout + SQLite 回执）
  src/card_window.*       消息窗口（GDI 逐像素 alpha 分层窗口）
  src/codex_ui.*          计划询问的 Windows UI Automation 提交桥
  src/json.h / image.*    极简 JSON、PNG 读写（stb）
  vendor/spine-cpp/       官方 Spine 3.8 运行时（142 个源文件）
  vendor/sqlite/          SQLite amalgamation（只读查回执）
  vendor/stb_*.h          stb_image / stb_image_write
  build.ps1               构建脚本（g++ + windres）
public/
  assets/operators/<id>/  干员资源（pet.json + Spine 模型 + 头像）
  vendor/                 spine-arknights.js（参考运行时）与许可证
tools/
  layout-editor/          布局编辑器（Electron + 官方运行时）
  spine-preview/          逐帧渲染对比工具（Electron + 官方运行时）
scripts/operator-template.mjs   从本地资源生成或校验干员配置
scripts/test-native.ps1         独立临时目录中的验证脚本
```

## 开发与验证

```powershell
# 构建（-Console 保留日志）
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1

# 离屏渲染单帧
native\build\ArknightsPet.exe --snapshot out.png --form battle --battle skill3 --scale 1.6 --frames 78

# 打印全部状态转移对应的动画序列
native\build\ArknightsPet.exe --selftest

# 验证 request_user_input 解析
native\build\ArknightsPet.exe --selftest-questions

# 输出 Codex 询问面板附近的无障碍树，排查 UI 改版
native\build\ArknightsPet.exe --dump-codex-ui

# 打印某动画的槽位 / 附件 / 包围盒变化
native\build\ArknightsPet.exe --dump standIdle
```

[架构与干员接入说明](ARCHITECTURE.md) 包含动作映射、配置格式和降级规则。详细的开发约定、坐标系统和常见坑见 [CONTRIBUTING.md](CONTRIBUTING.md)；
给 AI/agent 的快速索引见 [AGENTS.md](AGENTS.md)。

## 性能与回归测试

以下命令在仓库根目录的 PowerShell 中运行。先执行控制台构建，测试需要 Node.js。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Console
powershell -NoProfile -ExecutionPolicy Bypass -File scripts/test-native.ps1 -Stress
native\build\ArknightsPet.exe --benchmark 900 --scale 0.56
native\build\ArknightsPet.exe --benchmark-window 660 --scale 0.56
native\build\ArknightsPet.exe --snapshot native\build\question.png --card question
native\build\ArknightsPet.exe --snapshot native\build\move.png --form battle --battle skill2 --action drag --frames 6 --left --dot
```

`--benchmark` 统计离屏渲染与回读耗时。`--benchmark-window` 在不显示测试窗口的情况下走真实 DirectComposition 交换链，以 60 FPS 的节拍统计帧提交耗时，不含会话轮询。比较结果时保持机器、窗口像素大小、形态和缩放一致。

## 新增干员

将有权使用的 Spine 3.8 文件放到 `public/assets/operators/<id>/spine/build` 和/或 `spine/front`。每个目录提供同名的 .skel 和 .atlas，以及 atlas 引用的原始贴图。

```powershell
node scripts/operator-template.mjs --id my_operator --name "我的干员"
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Console
native\build\ArknightsPet.exe --list-operators
native\build\ArknightsPet.exe --validate-operator my_operator
native\build\ArknightsPet.exe --operator my_operator
```

生成器读取实际动画名称，列出未映射项。已有清单只做校验。普通用户可将准备好的整个干员目录直接放入程序旁的 `assets/operators`，无需重新编译。

## 已知约束

- 仅支持 Windows（Win32 / D3D11 / DirectComposition / 托盘）。
- 模型必须与 spine-cpp 3.8 兼容（方舟资产为 3.8.99）。
- 未实现 Spine 两色染色（tint black），与官方的 `spine-arknights.js` 保持一致。
- 启动时恢复最近 12 个索引会话及最近 24 小时有写入的会话。运行期间递归监听旧目录中的会话变化。
- 计划询问提交依赖 Codex 桌面窗口的无障碍树；Codex UI 改版后可能需要更新匹配规则。

## 声明

《明日方舟》角色、模型、图片版权属于上海鹰角网络科技有限公司及其关联公司。
本项目是非商业粉丝工具，仅用于学习与桌宠展示。
Spine 运行时版权与许可见 `public/vendor/SPINE-RUNTIMES-LICENSE.txt`。
