<a id="capture-a-niagara-system"></a>

# 捕获 Niagara 系统

`DreamFXCapture` 在隔离的 UE 预览世界中渲染现有的 Niagara 系统。它生成有序的 PNG 序列和 JSON 报告，用于检查、视频编码或视觉回归测试。请先使用与渲染时相同的项目和引擎构建资产。捕获不会保存包。请使用具有受支持的图形适配器和驱动程序的机器。冷着色器缓存会使首次运行比后续运行长得多。

<a id="preview-from-the-project-root"></a>

## 从项目根目录预览

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 preview /DreamFX/Samples/NS_ToonHitSpark `
    -Out Saved/DreamFX/Previews/Sparks -Frames 24 -Step 0.025 -Seed 42
```

使用 `-CaptureOnly` 可仅请求帧和清单。有关关键帧、HTML 报告和比较，参见[视觉回归](visual-regression.md)。

<a id="run-the-commandlet"></a>

## 运行 commandlet

在包含已构建 DreamFX 插件和示例的测试主机上，在 PowerShell 中运行以下命令。将 `<EngineDir>` 替换为引擎安装根目录。每次运行都使用新的输出目录。

```powershell
$ErrorActionPreference = 'Stop'
$editor = '<EngineDir>/Engine/Binaries/Win64/UnrealEditor-Cmd.exe'
$project = (Resolve-Path -LiteralPath 'DreamFXTestHost.uproject').Path
$out = Join-Path (Split-Path -Parent $project) 'Saved/DreamFX/Capture/Smoke'
& $editor $project -run=DreamFXCapture -AllowCommandletRendering -RenderOffscreen `
    -unattended -nosound -nop4 -nosplash -nopause `
    '-Asset=/DreamFX/Samples/NS_DreamFXGpuSmoke' "-OutDir=$out" `
    -Width=1280 -Height=720 -Frames=60 -Warmup=6 '-Step=0.033333333' -Distance=380 -Seed=42
if ($LASTEXITCODE -ne 0) { throw "Capture failed with exit code $LASTEXITCODE" }
```

从 PowerShell 调用可执行文件时，请为类似 `'-Step=0.025'` 的十进制参数保留引号。

对于程序化网格，请更改输出目录并使用 `-Asset=/DreamFX/Samples/NS_DreamFXDynamicMesh -Center=0,0,260 -Distance=2800`。对于短 CPU 爆发，请使用 `-Asset=/DreamFX/Samples/NS_ToonHitSpark -Center=0,0,35 -Distance=400 -Warmup=0 -Frames=12`。爆发可能在请求的范围结束之前就结束。允许出现单个空白帧。

<a id="options"></a>

## 选项

| 参数 | 默认值 | 含义 |
| --- | --- | --- |
| `-Asset` | 必填 | Niagara 包或完整对象路径，例如 `/Game/Effects/NS_Hit.NS_Hit`。 |
| `-OutDir` | 必填 | 绝对路径或相对于项目的路径。已存在的 `capture.json` 或 `frame_*.png` 会阻止重用。 |
| `-Frames` | 30 | 保存的帧数，范围为 1 到 10000。 |
| `-Step` | 1/30 | 每个世界 tick 的秒数，范围为 0.0001 到 1。 |
| `-Warmup` | 0 | 在首次记录的步进之前额外执行的完整 tick 数，范围为 0 到 99999。 |
| `-Stride` | 1 | 每第 N 个 tick 保存一次，范围为 1 到 10000。每次调用最多 100000 个 tick。 |
| `-Width`, `-Height` | 640, 360 | 像素，每边 16–8192，总计最多 16777216 像素。 |
| `-Center` | `0,0,0` | 相机目标位置，以 Unreal 厘米为单位，格式为逗号分隔的 X,Y,Z。系统保持在原点。 |
| `-Distance` | 600 | 相机到目标的距离，以厘米为单位，范围为 1 到 100000000。 |
| `-Yaw`, `-Pitch` | 180, −10 | 视角方向，以度为单位。偏航角范围为 −360 到 360，俯仰角范围为 −90 到 90。 |
| `-FOV` | 45 | 水平视场角，以度为单位，范围为 1 到 175。 |
| `-Background` | `101018` | 六位十六进制 sRGB 数字。报告会给出渲染后的背景采样值。 |
| `-Seed` | 未设置 | 可选的 int32 非负组件种子偏移量。详见下文。 |

相机沿其旋转后的局部 +X 轴方向观察。在偏航角为 180、俯仰角为 0 时，它位于目标的 +X 侧。预览使用与相机对齐的方向性主光和辅光，禁用后处理和抗锯齿，并写入不透明的 RGB。依赖场景几何体、玩家状态、后处理效果、音频或其他关卡内容的系统可能与游戏中的表现不同。

捕获会在**每个**固定世界步进渲染常规视图，包括被跳过的帧，以便 GPU 模拟阶段接收到渲染调度。帧 `i` 从索引 0 开始，并报告经过的预览时间 `(Warmup + 1 + i * Stride) * Step`。实时视频的播放帧率为 `1 / (Step * Stride)`。资产预热、固定 tick 以及模块特定的时序仍然适用。

提供的种子在内存中启用系统确定性，并将该偏移量加到资产自身的种子上。它会保持发射器脚本及其编译后的随机性模式不变。清单标志 `deterministic` 表示系统和已启用的标准发射器声明了确定性模式。值为 false 时会警告重复运行可能不同。即使值为 true，GPU 调度、外部数据、材质和驱动程序也可能引入差异。请匹配相机、时间、分辨率、种子、RHI 和 GPU，并在确定容差前重复基线运行。

<a id="reading-the-result"></a>

## 读取结果

成功的命令以 0 退出，从 `frame_0000.png` 开始写入，并在 `capture.json` 中记录有序文件。请同时检查进程退出状态和当前清单。输出路径不可用、已有捕获，或在 commandlet 启动前失败，都可能不会留下新报告。

* 版本 1 报告包含 `ok`、`error`、`asset`、`width`、`height`、`step`、`warmup`、`stride`、`center`、`distance`、`yaw`、`pitch`、`fov`、`background`、`backgroundRgb`、`seed`（省略时为 null）、`deterministic`、`rhi`、`gpu`、`hasGpuEmitters`、`startupErrors`、`ignoredAtlasErrors` 和 `frames`。出错时可能只有部分元数据和部分帧。
* 每帧记录 `index`、以秒为单位的 `time`、相对于报告的 `file`、`blank` 和 `changedPixels`。渲染器首先使用同一相机捕获空场景。当任一 RGB 通道与该参考像素的差异超过两个 8 位色阶时，该像素即计入。`backgroundRgb` 对该空图像的中心进行采样。
* `startupErrors` 统计命令开始前已经记录的错误。启动时或捕获期间的错误会使命令失败。唯一的例外是，当项目将对应槽位显式设置为 `None` 时，旧版 MoonToon 漫反射或镜面反射渐变图集缺失所产生的诊断。源码引擎可能在启动时或测试主机首次绘制时记录这两个错误。两者都会保留在 UE 日志中，且 `ignoredAtlasErrors` 会统计排除项。依赖这些已禁用旧版渐变的材质可能采样到白色。捕获期间关于加载失败、材质编译或默认材质替换的常见警告也会使命令失败。这些检查无法检测所有视觉回退。
* 如果每一帧均为空白、RHI 不可用、资产无法运行，或回读或写入失败，命令也会失败。对于全空白序列，请检查各个图像以及资产的时序、边界、渲染器和缩放。确保存在 `-AllowCommandletRendering` 并移除 `-NullRHI`。检查项目日志中的着色器编译和 Niagara 诊断。

<a id="regression-checks"></a>

## 回归检查

`DreamFX.Capture.Settings` 随标准自动化套件运行。单独的图形测试需要已构建的测试主机、其生成的示例以及真实的 RHI。在主机根目录下，按上述方式设置 `$editor` 和 `$project` 后，运行

```powershell
pwsh -NoProfile -File Plugins/DreamFX/Tests/Tools/Test-Capture.ps1 -Project $project -Editor $editor
```

它检查时序、有序名称和 PNG 尺寸，渲染两次带种子的 CPU 爆发，测试 GPU 精灵和程序化网格，并检查镜头外爆发和空 RHI 的失败情况。在 Windows 上，它还会对风扇的顶点颜色进行采样，以捕捉移动的黑色回退材质。它会将图像和日志保留在 `Saved/DreamFXAutomation/Capture/` 下以供查看。
