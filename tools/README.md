# tools

两个工具都用官方 `public/vendor/spine-arknights.js` 渲染，方便对照桌宠、调试动画和调整布局。
[轻量版布局编辑器](layout-editor/README.md) 使用 C++ 和系统 WebView2。下方的源码启动脚本使用 Node.js 18+ 和 Electron。

## layout-editor · 布局编辑器

```powershell
tools\layout-editor\start.cmd
```

- 按所选干员显示可用状态，可预览任意动画并拖动时间轴
- 原点 = 骨架脚底中心，X 轴红 / Y 轴绿，50 单位网格
- 动态头部包围盒（青色虚线）、耳尖水平线（黄色虚线）
- 拖拽或直接输入：圆点 / 消息窗口 / 人物偏移
- 当前状态整个动画的头部框四边（上/下/左/右）最小、最大、平均值
- 自动保存到 `%APPDATA%\ArknightsOperators4CodexPet\operators\<id>\layout.json`，导出副本到 EXE 同级目录（源码模式为仓库根目录）

`layout.json` 结构：

```json
{
  "version": 2,
  "operatorId": "char_1015_aglna2",
  "states": {
    "standIdle": {
      "dot":  { "x": 68.9, "y": 408.2 },
      "card": { "x": -3.3, "y": 455.1 },
      "body": { "x": 0, "y": 0 }
    }
  }
}
```

坐标是世界坐标（原点为角色骨架 `(0,0)`），宠物端会按当前状态应用，并按朝向镜像 x。

## spine-preview · 逐帧对比

```powershell
tools\spine-preview\start.cmd Relax 2.6 out.png base 1.6
```

参数：`<动画名> <时间秒> <输出png> [form=base|battle] [scale=1.6] [宽] [高] [only正则] [hide正则] [干员ID]`。

用官方运行时渲染指定帧，方便和原生 `--snapshot` 输出逐像素对比；
`only`/`hide` 可以只保留/隐藏名字匹配的槽位（例如排查眨眼裁剪时用 `C_Eye`）。
