# 布局编辑器

完整解压编辑器 ZIP，双击 `ArknightsPetLayoutEditor.exe`。轻量版使用系统的 [WebView2 运行时](https://developer.microsoft.com/microsoft-edge/webview2/)，无须安装 Node.js。模型、预览脚本和界面均从本地加载。

在仓库根目录用 MinGW x64 单独构建轻量版，ZIP 会写入 `release/`。首次构建下载 WebView2 SDK。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native/package-release.ps1 -EditorOnly
native\build\layout-editor\ArknightsPetLayoutEditor.exe
```

运行 `ArknightsPetLayoutEditor.exe --smoke-test --test-save` 可在临时目录验证预览、自动保存和导出。用 Electron 直接调试源码时运行下方命令。

```powershell
tools\layout-editor\start.cmd
```

用途：按干员和状态微调小圆点、消息窗口、人物的位置，并导出 `layout.json` 给原生宠物读取。

- 左侧选好干员后，「状态」切换要编辑的状态；「预览动画」可以播放该形态下任意动画
- 画布拖动对象（圆点 / 消息窗口 / 人物），或在左侧直接输入数值
- 调整坐姿点击时，先选「基建·坐」，再在「动画衔接」里把目标选为 `Interact`。修改混合时长或目标 X/Y 偏移，点「预览衔接」查看效果
- 每个衔接方向独立保存。返回坐姿时可单独调整 `Interact → Sit`。目标偏移以世界坐标为单位，随混合渐变并保持到目标动画结束，角色反向时 X 自动镜像
- 「恢复默认」会恢复干员内置设置。黄色虚线标记共用基线，十字标记实际髋部位置，缺少髋骨时使用躯干中心。基建动作按平均位置对齐，战斗动作共用待机偏移。跨形态时模型直接切换，混合时长用于偏移渐变
- 「头部框（当前状态整个动画）」显示上/下/左/右四条边的最小、最大、平均值
- 数值修改和重置会自动保存，拖动在松开鼠标时保存。运行中的宠物会自动读取布局，衔接设置在下次触发对应动画时生效
- 「导出 layout.json」在编辑器 EXE 同级目录保存一份副本，源码模式下保存到仓库根目录

轻量版由 `win32.cpp` 创建窗口，`layout_io.h` 处理布局读写。Electron 开发模式由 `main.js` 提供相同功能。两种模式通过 `host.js` 共用 `index.html` 和 `editor.js`。
渲染层是两个叠放的 canvas：WebGL 画模型，2D 画坐标轴、头部框、圆点和消息窗口示意框。
