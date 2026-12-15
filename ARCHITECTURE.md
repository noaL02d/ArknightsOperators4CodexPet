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
- 战斗只采样第一个可用待机，默认优先 Idle。全部战斗动作使用这一个偏移，保留技能和入场的相对位移。
- 同模型切换时按 Spine 混合进度在两个偏移之间线性过渡。跨模型直接应用目标模型的预计算偏移。切换结束后，循环播放不再调整位置。镜像、手动布局变更仍会更新偏移。
- 提示点和卡片复用渲染阶段的头部与耳部边界，位置独立于相机。默认保留完整根骨轨迹。旧包显式配置 `rootClamp` 时仍对 `rootBone` 做限幅，采样和播放使用相同规则。大幅离场动作可能暂时超出可视区域。

布局文件位于 `%APPDATA%\ArknightsOperators4CodexPet\operators\<id>\layout.json`。`states` 以待机动作键索引。`body` 为相对于自动定位的世界坐标偏移，`dot` 和 `card` 为绝对世界坐标，卡片在锚点上方再留 12 DIP 安全边距。缺省项使用自动布局，反向时 X 镜像。`transitions` 使用 `base/sitIdle>base/interact` 形式的有向键，`mix` 为秒，`x`、`y` 为目标偏移。优先使用用户覆盖，其次用干员预设，默认混合 0.16 秒。

旧版全局布局按 operatorId 匹配，无 ID 的旧布局归到原内置干员。读取后保留原件和 .bak，并复制到对应干员目录。全局 config.json 保存干员、位置、比例和窗口设置，首次写入时备份旧配置。每位干员的 state.json 保存上次动作状态。

## 运行路径

1. `operator` 发现并解析干员。`SpinePlayer` 读取图集和骨骼，再由 `resolveClips` 生成有效动作。桌宠和编辑器的自动映射规则分别位于 `native/src/operator.cpp` 和 `tools/operators.cjs`，修改后同步运行两端测试。
2. `PetStateMachine` 只处理可用动作和状态。菜单、侧键和鼠标交互都生成 `PetPlan`。后台线程准备新干员，窗口线程在准备完成后切换。仅设备资源创建在后台执行，D3D 即时上下文属于窗口线程。
3. `Renderer` 将顶点和索引合并到同一动态缓冲，每批映射一次，追加写入，填满后从头换页，按绘制顺序切换纹理与混合。保留直通 Alpha、凸多边形裁剪和非阻塞 Present。命中缓存使用每个附件的包围盒和索引。
4. `SessionWatcher` 使用目录变更通知、增量读取和周期补扫。`SessionMonitor` 生成会话快照，SQLite 仅读取回执。`NotificationController` 区分状态变化与回执更新。异步提问收到 accepted 后仍保留，直到匹配回答、任务完成或取消。
5. `CardWindow` 缓存字体、遮罩和背景。询问草稿按会话及调用 ID 保存。用户提交时通过独立的 UI Automation 桥操作 Codex，匹配失败时可从卡片打开原会话。测试不会向真实对话提交内容。

## 验证

从仓库根目录执行 `scripts/test-native.ps1 -Stress`。脚本在忽略的构建目录生成单模型和双模型样例，检查状态机、坐标、模拟通知、异步询问、历史目录变更和 100 次加载后的纹理数量。测试复用内置干员的模型，覆盖配置组合，不能代替另一套独立骨骼的验收。

编辑器可通过 `node_modules\electron\dist\electron.exe tools/layout-editor/main.js --smoke-test` 隐藏运行，依次加载状态并试播一次衔接。发布包中的编辑器直接加 `--smoke-test` 即可。

用 `--snapshot out.png --form base --base sit --action click --frames 180 --trace-placement` 可逐帧检查共用基准和实际髋骨位置（屏幕像素），以及模型固定偏移（世界单位）。`--benchmark-update 30000` 单独测量动画更新，不含绘制和 GPU 提交。

窗口基准统计提交帧的 CPU 墙钟耗时，包括驱动调用，不代表屏幕实际呈现的 GPU 帧时间。对照测试应分别记录 P50、P95、进程单核占用和私有内存，同时注明缩放和 DPI。

从根目录运行以下命令可以对比默认和放大两种尺寸。测试前退出正在运行的桌宠。窗口测试使用隐藏的合成窗口，跳过实时会话监视。离屏测试每帧都要把像素读回 CPU，适用于检测截图路径性能。

~~~powershell
native\build\ArknightsPet.exe --benchmark-window 660 --scale 0.56
native\build\ArknightsPet.exe --benchmark-window 660 --scale 1.60
native\build\ArknightsPet.exe --benchmark 900 --form base --base stand --scale 0.56
native\build\ArknightsPet.exe --benchmark 900 --form base --base stand --scale 1.60
~~~
