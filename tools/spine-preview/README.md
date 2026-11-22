# spine-preview

用官方 `spine-arknights.js` 渲染指定动画的某一帧，输出 PNG。

```powershell
tools\spine-preview\start.cmd Relax 2.6 out.png base 1.6
```

参数：`<动画名> <时间秒> <输出png> [form=base|battle] [scale] [宽] [高] [only正则] [hide正则]`

- `only` / `hide`：按槽位名正则过滤，例如 `C_Eye`、`Eyeball|EyeW`
- 画面尺寸默认 610×602 CSS × 1.5 DPR，和宠物窗口 scale=1.6 时一致

排查渲染差异时，用同样参数跑原生 `ArknightsPet.exe --snapshot` 后对比。
