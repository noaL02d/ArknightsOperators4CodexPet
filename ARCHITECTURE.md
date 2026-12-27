# 桌宠架构与干员接入

## 从本地模型开始

准备兼容 Spine 3.8 的二进制模型，保留贴图原始尺寸和 atlas 引用的文件名。以下目录相对于源码根目录。只提供其中一种形态也可以。

```text
public/assets/operators/my_operator/
  avatar.png                    可选
  spine/build/model.skel        基建
  spine/build/model.atlas
  spine/build/model.png
  spine/front/model.skel        战斗
  spine/front/model.atlas
  spine/front/model.png
```

先构建控制台程序，再生成清单。生成器按目录寻找同名 skel 与 atlas，借助原生运行时列出动画。它只会创建缺失的清单。若首次校验失败，目录中会留下待补充的模板。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/build.ps1 -Console
node scripts/operator-template.mjs --id my_operator --name "我的干员"
native\build\ArknightsPet.exe --assets public\assets --validate-operator my_operator
native\build\ArknightsPet.exe --assets public\assets --operator my_operator --snapshot native\build\test.png --dot
```

验证输出中，`state` 表示可用状态，`mapped` 表示已绑定动画，`unmapped` 表示可手动分配的剩余动画。编辑器读取源码的 `public/assets`，桌宠默认优先读取可执行文件旁的 `assets`。修改源码资源后需要重新构建或显式指定 `--assets`。发布版可以直接添加本地包后从托盘重新扫描。

## 干员清单

最小清单只需指定一套模型。目录名和 `id` 一致，支持英文字母、数字、下划线、连字符和井号。模型路径相对于干员目录，多页图集的贴图路径相对于 atlas。推荐使用可信来源的资源，校验器只能发现部分格式错误。

```json
{
  "version": 2,
  "id": "my_operator",
  "name": "我的干员",
  "spineVersion": "3.8",
  "referenceHeight": 640,
  "referenceWidth": 650,
  "models": {
    "base": { "skel": "spine/build/model.skel", "atlas": "spine/build/model.atlas" }
  },
  "animations": {
    "base": { "standIdle": "Relax", "interact": "Interact" }
  },
  "behavior": {
    "stand": { "click": ["interact"], "move": "move", "draggable": true }
  }
}
```

`animations` 的左侧是动作键，右侧是骨骼中的实际名称。显式映射优先，未指定时按下表自动识别，匹配忽略大小写。将某个键设为空字符串可以禁用自动匹配。

| 形态 | 状态键 | 待机动作键 | 自动识别 |
|---|---|---|---|
| base | stand | standIdle | Relax 或 Idle |
| base | sit | sitIdle | Sit |
| base | lie | lieIdle | Sleep |
| battle | default | idle | Idle |
| battle | skill1 至 skill3 | skillNIdle 或 skillNLoop | Skill_N_Idle 或 Skill_N_Loop |

只显示存在待机或循环动画的状态。角色至少要有一个可用状态。没有移动动画时默认保持待机姿势拖动，`draggable: false` 可禁用拖动。其他缺失的可选步骤自动跳过。缺少声明的骨骼、图集或贴图会导致该包加载失败。

`behavior` 以状态键为索引，每个步骤使用动作键。支持以下字段。

| 字段 | 含义 |
|---|---|
| enterForm / exitForm | 切入或离开形态时依次播放 |
| enter / exit | 同形态内进入或离开状态时依次播放 |
| click | 单击候选动画，每次选择一个 |
| lift / move / land | 拖动前序、移动循环、松手后序。move 为字符串，其他为数组 |
| draggable | 该状态是否允许移动窗口 |

特殊行为可参考 [内置干员清单](public/assets/operators/char_1015_aglna2/pet.json)。同状态行为以循环结束，一次性动作完成后回到当前待机。跨模型在下一帧切换，避免在 Spine 回调内部销毁正在派发事件的对象。

## 定位与布局

所有形态和动画共用同一套世界坐标。脚底中心为世界原点 `(0, 0)`，X 向右、Y 向上。相机固定。髋部基准点为 `(0, referenceHeight × 0.36)`，下方留出坐姿垂腿空间。编辑器用黄色虚线标出这条水平线。它不依赖系统任务栏或其他窗口。

加载模型时，按每秒 12 个样本均匀采样一个动画周期，样本数限制在 4 到 40 之间。用基准点减去 `anchors.hip` 指定骨骼（默认 `F_Hip`）的平均位置，得到固定偏移。找不到髋骨时依次尝试躯干、头部和全身的包围盒中心。`anchors.body`、`anchors.head` 和 `anchors.ear` 支持精确槽位名称数组。默认匹配 Body、Head 和 Ear，躯干排除 Bag。

- 基建动作各自采样，同一动画的多个别名复用结果。坐、站、躺在同一基线上保留各自原有的起伏。
- 战斗的身体偏移由第一个可用待机决定，默认优先 Idle。全部战斗动作使用这一个偏移，保留技能和入场的相对位移。
- 同模型切换时按 Spine 混合进度在两个偏移之间线性过渡。跨模型直接应用目标模型的预计算偏移。切换结束后，循环播放不再调整位置。镜像、手动布局变更仍会更新偏移。
- 每个待机姿势独立采样整个周期的头部范围和耳尖高度。提示点放在头部最右侧向外 14 DIP、最高点向上 4 DIP，消息卡片水平对齐头部范围中心，高度取头部和耳尖的最高点。没有头部数据时使用躯干范围。`PetPlan.idleKey` 在点击、抬起、移动和落地时保留所选姿势，动画帧不改变这两个位置。编辑器的实时边界仅供对照。
- 默认保留完整根骨轨迹。旧包显式配置 `rootClamp` 时仍对 `rootBone` 做限幅，采样和播放使用相同规则。大幅离场动作可能暂时超出可视区域。

布局文件位于 `%APPDATA%\ArknightsOperators4CodexPet\operators\<id>\layout.json`。`states` 以待机动作键索引。`body` 为相对于自动定位的世界坐标偏移，`dot` 和 `card` 为绝对世界坐标，卡片底边中心位于锚点上方 12 DIP。卡片是独立浮窗，按屏幕坐标定位，允许超出桌宠窗口及显示器工作区，不自动换边。缺省项使用自动布局，反向时 X 镜像。`transitions` 使用 `base/sitIdle>base/interact` 形式的有向键，`mix` 为秒，`x`、`y` 为目标偏移。优先使用用户覆盖，其次用干员预设，默认混合 0.16 秒。

旧版全局布局按 operatorId 匹配，无 ID 的旧布局归到原内置干员。读取后保留原件和 .bak，并复制到对应干员目录。全局 config.json 保存干员、位置、比例和窗口设置，首次写入时备份旧配置。每位干员的 state.json 保存上次动作状态。

## 运行路径

1. `operator` 发现并解析干员。`SpinePlayer` 读取图集和骨骼，再由 `resolveClips` 生成有效动作。桌宠和编辑器的自动映射规则分别位于 `native/src/operator.cpp` 和 `tools/layout-editor/resolve-animations.js`，修改后同步运行两端测试。
2. `PetStateMachine` 只处理可用动作和状态。菜单、侧键和鼠标交互都生成 `PetPlan`。后台线程准备新干员，窗口线程在准备完成后切换。仅设备资源创建在后台执行，D3D 即时上下文属于窗口线程。
3. `Renderer` 将顶点和索引合并到同一动态缓冲，每批映射一次，追加写入，填满后从头换页，按绘制顺序切换纹理与混合。保留直通 Alpha、凸多边形裁剪和非阻塞 Present。命中缓存使用每个附件的包围盒和索引。
4. `SessionWatcher` 等待命名管道和目录变更通知。`SessionMonitor` 合并推送和文件增量，生成会话快照。SQLite 仅读取回执。`NotificationController` 按会话、轮次或工具调用去重。
5. `CardWindow` 缓存字体、遮罩和背景。询问草稿按会话及调用 ID 保存。用户提交时通过独立的 UI Automation 桥操作 Codex，匹配失败时可从卡片打开原会话。测试不会向真实对话提交内容。

## Codex 事件

构建脚本把 `native/plugin` 中的市场条目、插件清单和钩子配置放到 `native/build` 与桌宠 ZIP。Codex 安装时把插件目录复制到自己的缓存，所以插件内附桌宠程序、资源和许可证。转发器按自身路径查找桌宠，启动时不继承钩子的标准流。它不依赖仓库、Node.js、后台服务器或固定盘符。

1. Codex 把 JSON 写入 `ArknightsPetHook.exe` 的标准输入。`UserPromptSubmit` 允许在管道不存在时启动同目录的 `ArknightsPet.exe --plugin`。并发请求通过命名事件共享启动结果。其余钩子只向已有实例投递。
2. 转发器提取会话和轮次 ID、项目目录名、问题和选项、主动消息、审批原因或回复摘要。它丢弃提示词、通用工具参数和工具输出。输入上限 4 MiB，单条管道消息上限 256 KiB，摘要按 UTF-8 边界限制在约 768 字节。`Stop` 可附带 `<proposed_plan>` 正文。离线或格式异常时静默退出。
3. 管道名包含用户 SID 和登录会话号，服务端只允许本机当前用户，客户端核对所有者和登录会话。监听线程把消息放入有限队列，再唤醒会话线程。会话线程先发布推送快照，后处理文件增量。窗口线程只接收 `kSessionsChanged` 并刷新提示点和卡片。
4. `PreToolUse` 只匹配提问和主动消息，`PostToolUse` 只匹配提问。异步 `accepted` 仅表示 Codex 已接收问题。匹配的答复、完成或中断才能清除它。`PermissionRequest` 只显示提醒，`PreModelRequest` 在继续请求模型时解除提醒。`SessionEnd` 清理该会话。
5. 插件和文件各自保存最近一轮状态。匹配的文件记录可补充异步答复、计划正文和失败信息。相同完成事件先后到达时，按轮次去重。

| 启动方式 | 会话来源 | 退出方式 |
|---|---|---|
| 插件自动启动 | 推送优先，只为有推送的会话读取本机文件增量、索引和已读回执 | 最后一个已接入的会话结束，或从托盘退出 |
| 手动加 `--hooks-only` | 只接收本机管道消息，关闭 Codex 文件读取和进程检查 | 从托盘退出 |
| 手动无参数 | 启动时恢复近期会话，随后监听推送和文件变更 | 从托盘退出，保留独立版的进程可见性检查 |

根目录只处理索引、回执数据库及其 WAL 等相关变更，`sessions` 子树独立递归监听。目录通知溢出或文件移除时可重新同步。没有事件时线程阻塞等待，已有大文件按 1 MiB 分块读取，不安排定时重读。渲染节拍和用户布局热更新独立工作。

### 已读回执

`Stop` 到达后立即显示完成项。后台线程只读查询 `thread_read_receipts`。Windows 可能在事务提交前通知 WAL 写入，首次变更会安排一次 60 毫秒后的查询，期间的写入合并处理。`last_published_turn` 匹配当前轮次且 `first_unread_turn` 为空时，即使漏过中间的未读状态，也移除相应完成项和计划。旧版数据库缺少轮次列时沿用先看到未读、再看到已读的方式。

可选脚本 `Watch-CodexReadState.ps1` 通过 Unix 域套接字连接同一个 App Server，启用 `experimentalApi`。连接成功或收到 `thread/readState/changed` 时，只用 `ArknightsPetHook.exe --receipts-changed` 唤醒已有实例。已读通知不含最后完成的轮次 ID，因此仍用本地回执核对，避免乱序通知误清新一轮。脚本不会执行 `thread/readState/update`，也不转发会话内容。没有共享套接字时，默认文件通知路径仍然有效。

## 验证

单独执行 `node scripts/test-hooks.mjs` 可检查生成的插件清单及端到端推送。测试使用随机管道后缀、空的 `CODEX_HOME` 和临时 `APPDATA`，直接通过转发器模拟钩子输入，不依赖真实对话、信任记录或 Codex 登录。`--selftest-questions` 还验证推送早于索引、旧轮次回放、计划和已读回执。

从仓库根目录执行 `scripts/test-native.ps1 -Stress`。脚本在忽略的构建目录生成单模型和双模型样例，检查状态机、坐标、模拟通知、异步询问、历史目录变更和 100 次加载后的纹理数量。测试复用内置干员的模型，覆盖配置组合，不能代替另一套独立骨骼的验收。

轻量版编辑器通过 `ArknightsPetLayoutEditor.exe --smoke-test` 隐藏运行，依次加载状态并试播衔接。加 `--test-save` 会在临时目录验证自动保存、导出和回读。Electron 开发模式可用 `node_modules\electron\dist\electron.exe tools/layout-editor/main.js --smoke-test` 验证预览。

用 `--snapshot out.png --form base --base sit --action click --frames 180 --trace-placement` 可逐帧检查共用基准、实际髋骨、圆点和卡片锚点（屏幕像素），以及模型固定偏移（世界单位）。`--benchmark-update 30000` 单独测量动画更新，不含绘制和 GPU 提交。

窗口基准统计提交帧的 CPU 墙钟耗时，包括驱动调用，不代表屏幕实际呈现的 GPU 帧时间。对照测试应分别记录 P50、P95、进程单核占用和私有内存，同时注明缩放和 DPI。

从根目录运行以下命令可以对比默认和放大两种尺寸。测试前退出正在运行的桌宠。窗口测试使用隐藏的合成窗口，跳过实时会话监视。离屏测试每帧都要把像素读回 CPU，适用于检测截图路径性能。

~~~powershell
native\build\ArknightsPet.exe --benchmark-window 660 --scale 0.56
native\build\ArknightsPet.exe --benchmark-window 660 --scale 1.60
native\build\ArknightsPet.exe --benchmark 900 --form base --base stand --scale 0.56
native\build\ArknightsPet.exe --benchmark 900 --form base --base stand --scale 1.60
~~~
