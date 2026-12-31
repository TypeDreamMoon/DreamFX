<a id="authoring-a-material-and-an-effect-together"></a>

# 同时制作材质和效果

DreamFX 可以构建一组命名的 DreamShader 材质，随后构建使用这些材质的 Niagara 系统。此集成是可选的。DreamFX 编辑器模块不依赖 DreamShader。

首先准备一个已关闭的 UE 5.8 测试项目，其中包含已构建的 **DreamShader 和 DreamFX 项目插件**及其源驱动。集合驱动程序要求使用标准项目根目录 `DreamSource/Shader` 和 `DreamSource/FX`。旧版项目在有意迁移之前，应保持其当前布局。

<a id="try-the-astral-iris-set"></a>

## 尝试 Astral Iris 集合

在项目目录中，使用第一条命令进行只读预检，使用第二条命令安装源代码、检查它们、编译四个材质，并渲染三个单独的系统及其组合序列。

```powershell
$set = 'Plugins/DreamFX/Tools/Build-DreamFXSet.ps1'
& $set -Project ./MyGame.uproject -Install -PlanOnly
& $set -Project ./MyGame.uproject -Install -Preview
```

安装会拒绝已存在的源代码和目标包。所有路径都会在首次复制之前检查。安装后请在**项目**源代码中修正所有错误，然后不带 `-Install` 运行。每个步骤都会在遇到第一个驱动错误时停止。之前已完成的步骤会被保留。生成的材质需要留在磁盘上，以便 Niagara 在下一个进程中解析它们。

```powershell
& $set -Project ./MyGame.uproject -CheckOnly
& $set -Project ./MyGame.uproject -Preview -Video -Width 1920 -Height 1080 -FrameRate 60
```

常规运行只构建所命名的集合。它会用项目源代码覆盖其生成的包。请先保留有意的资产编辑。驱动程序绝不会授权有损的 Niagara 保存。`-CheckOnly` 会运行着色器前端检查和 FX lint。真正的着色器和渲染失败需要构建和预览才能发现。报告位于 `Saved/DreamFX/Sets` 下的新目录或指定的 `-Out` 目录中。打开其中的 `index.html` 以一起查看这些系统。`-Video` 需要 FFmpeg，并会添加一个循环播放的 H.264 播放器。捕获集也可以用插件文件夹中的 `Tools/Visual/New-DreamFXGallery.ps1 -Set <manifest> -Captures <directory>` 单独建立索引。预览依赖请参见[视觉回归](visual-regression.md)。

<a id="use-another-set"></a>

## 使用其他集合

`-Set` 选择一个受信任的 JSON 文件。其同级 `DreamSource` 目录在安装时提供文件。版本 1 接受相对于 Game 挂载点的文件夹、有序的材质列表、可选的 `emitters` 以及有序的系统列表。发射器是系统旁边共享的 `.dfe` 源文件。它们会单独检查，且不会生成单独的资产。每个文件只保留一个导出的材质，并让资产名称与文件名保持一致。这种刻意精简的格式不会影响项目的其他部分。

```json
{
  "version": 1,
  "folder": "VFX/Blade",
  "materials": ["M_Stroke"],
  "systems": [{"name": "NS_Slash", "frames": 30, "distance": 600}]
}
```

在此示例中，着色器为 `DreamSource/Shader/VFX/Blade/M_Stroke.dss`，导出 `void M_Stroke(inout material m)`。FX 文件为 `DreamSource/FX/VFX/Blade/NS_Slash.dfs`，其标头为 `System(Name="VFX/Blade/NS_Slash", Root="Game")`，并引用材质 `/Game/VFX/Blade/M_Stroke`。系统的 `frames` 字段以 30 Hz 帧为单位指定持续时间。`-FrameRate` 会更改模拟和捕获频率，同时使此持续时间保持到最接近的帧。相机距离以厘米为单位。可选的 `title`、按系统的 `label` 和 `poster`（时间以秒为单位）控制图库。当测试主机使用不同的引擎关联时，可使用 `-Engine` 选择引擎根目录。
