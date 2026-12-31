<a id="rendering-previews-and-checking-visual-changes"></a>

# 渲染预览并检查视觉变化

`preview` 启动一个执行渲染的 UE 进程，并读取已保存的 Niagara 系统。编辑器中未保存的状态不会进入测试。`visual-diff` 在不使用 UE 的情况下比较两个现有的捕获目录。两者都通过 `Plugins/DreamFX/.skill/dfx.ps1` 在带有匹配 DreamFX 编辑器二进制的项目中工作。

该 commandlet 需要真实的 RHI。生成报告需使用 Python 3.10+ 及 Pillow 和 NumPy，可通过 `-Python <executable>` 选择指定。原始捕获不需要这两个库。任何驱动都不会安装软件。

<a id="build-and-preview-one-source"></a>

## 构建并预览单个源

在关闭项目编辑器的情况下，向单个系统构建传入 `-Preview`。构建器会在保存成功后报告解析得到的输出包。第二个进程会渲染该确切的包，即使构建器发现它已是最新。被拒绝的构建不会将旧资产当作新结果展示。`-All`、`-NoSave`、`-CleanNew` 以及对有损重建的批准与此模式不兼容。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Sparks.dfs -Force -Preview -Frames 30 -Seed 42
```

<a id="inspect-a-first-effect"></a>

## 检查首个效果

```powershell
$dfx = 'Plugins/DreamFX/.skill/dfx.ps1'
& $dfx preview /DreamFX/Samples/NS_ToonHitSpark -Frames 24 -Step 0.025 -Seed 42
```

输出默认位于 `Saved/DreamFX/Previews` 下的新目录。显式指定的 `-Out` 必须指向一个**新**目录。有关帧时序和 GPU 行为，请参见 [capture](capture.md)。`-Frames`、`-Step`、`-Stride`、`-Warmup`、`-Width`、`-Height`、`-Center 'X,Y,Z'`、`-Distance`、`-Pitch`、`-Yaw`、`-FOV`、`-Background RRGGBB` 和 `-Seed` 会透传给渲染器。`-CaptureOnly` 会在生成 PNG 和 `capture.json` 之后停止。对于普通预览，请在本地打开 `review/index.html`。时间轴、方向键和播放控件可用于浏览图像。`review/keyframes.jpg` 会按略微重叠的间隔选取一个姿势（默认六个，可通过 `-Tiles` 配置）。评分使用前景像素相对于背景的对比度总和，并降低与前一次选取接近的帧的权重。这有助于区分短暂的冲击与大面积、暗淡的余辉。该图集仅作导航之用。比较会使用**每一张**捕获的 PNG。请将帧和 review 文件夹放在一起保留。

<a id="export-a-movie"></a>

## 导出影片

向预览、带 `-Preview` 的系统构建或离线比较添加 `-Video`。带有 libx264 的 FFmpeg 必须在 PATH 中。报告将包含按捕获时间步生成的无声 `preview.mp4`，并带有打开它的按钮。MP4 用于播放。分析使用从 PNG 解码出的未压缩 RGB 采样。`-CaptureOnly` 会跳过报告和视频。

<a id="compare-an-original-and-its-mirror"></a>

## 比较原始版本与其镜像

```powershell
& $dfx preview /Game/Decompiled/FX/NS_Spark -ReferenceAsset /Game/FX/NS_Spark -Seed 42 -Frames 30
```

此操作会在一个新目录下捕获参考、参考的第二次重放以及候选。请检查 `review/report.json` 中的测量数据。查看器会从第一个被标记的帧或可见度最大的姿势开始。选择 *Difference* 可查看最大绝对通道差值，放大了 5 倍。

<a id="compare-builds-over-time"></a>

## 随时间比较构建

保留已知良好构建的基准图像。将其与生成的资产分开存放，并使用相同的引擎、GPU、RHI、相机、时序和种子。要对现有的一对进行评分，请使用包含 `capture.json` 的实际捕获文件夹运行以下命令。

```powershell
& $dfx visual-diff Saved/Candidate -Baseline Saved/Original -Control Saved/OriginalReplay -Out Saved/Review
```

`-Control` 是基线的独立第二次录制。`-Baseline` 和 `-Control` 也都可以传给 `preview`，以仅捕获候选。CI 步骤应同时检查报告和进程退出码。不存在隐式的基线更新。

| 退出码 | 判定 | 解释 |
| --- | --- | --- |
| 0 | preview | 渲染出了可见的序列 |
| 0 | exact | 所有采样的 RGB 值均一致 |
| 0 | within-tolerance | 每一帧都通过了配置的阈值 |
| 1 | regression | 至少有一帧未通过某项阈值 |
| 3 | inconclusive | 参考未能通过其自身重放，或结果不同需要重放 |
| 非零但无有效判定 | failed | 检查引擎日志、清单、设置和帧集 |

<a id="stationary-frames-and-incompatible-views"></a>

## 静止帧与不兼容的视图

当多帧参考或对照中的每个 RGB 采样随时间完全相同时，比较结果是无法判定的。冻结的候选帧与运动且可重复的参考帧相比属于回归。报告会列出每个静止序列、首次阈值失败以及通道差异最大的帧。独立预览仍可显示静态姿势。单帧无法确定运动。

实时 CPU 检查使用编辑器场景捕获。离屏命令小程序使用常规透视视图，以便能够处理 GPU 模拟。比较会拒绝混合的视图类型。不含 `view` 字段的较旧清单来自离屏路径。

<a id="metric-definitions"></a>

## 指标定义

RGB 值在保存的 8 位 PNG 中测量，使用空场景记录的颜色。如果任一通道与该背景的差异超过 `-Noise`（默认 6），则该像素属于轮廓。误差域包含两个轮廓的并集，以及最大通道差值超过同一噪声阈值的所有像素。这使小效果在较大的暗色背景前仍可测量。每一帧都必须满足全部三个条件。

- 域内的平均绝对通道误差至多为 `-MaxMAE`（默认 2/255）。
- 域内超过噪声阈值的比例至多为 `-MaxChanged`（默认 0.02）。
- 轮廓交集除以并集至少为 `-MinOverlap`（默认 0.97）。两个空轮廓视为一致。完全空白的运行会被拒绝。

这些是评审用的默认值。色彩空间、时间采样、图形驱动、背景以及读取世界时间的资产都可能改变可见性。报告包含边界、质心、前景亮度以及首个和最后一个**采样到的**可见时间。通过的结果仅限于所观察的相机和帧。对于存储的数据，包括此处没有可见效果的更改，请使用 [asset comparison](asset-comparison-and-export.md)。

在插件目录中运行 `python -B Tests/Tools/test_visual.py`，用于离线回归测试夹具。
