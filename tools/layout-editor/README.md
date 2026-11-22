# 布局编辑器

```powershell
tools\layout-editor\start.cmd
```

用途：按状态微调小圆点、消息窗口、人物的位置，并导出 `layout.json` 给原生宠物读取。

- 左侧「状态」切换要编辑的状态；「预览动画」可以播放该形态下任意动画
- 画布拖动对象（圆点 / 消息窗口 / 人物），或在右侧直接输入数值
- 「头部框（当前状态整个动画）」显示上/下/左/右四条边的最小、最大、平均值
- 导出后重启宠物生效；删除 `%APPDATA%\ArknightsOperators4CodexPet\layout.json` 恢复默认

实现：`main.js` 负责窗口与保存，`index.html` + `editor.js` 负责渲染与交互。
渲染层是两个叠放的 canvas：WebGL 画模型，2D 画坐标轴、头部框、圆点和消息窗口示意框。
