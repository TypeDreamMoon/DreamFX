<a id="strict-gpu-builds"></a>

# 严格 GPU 构建

关闭项目，重新构建编辑器模块，并使用 Windows D3D12 工作进程。在项目目录中，运行随附的示例。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build Plugins/DreamFX/DreamSource/FX/Samples/NS_DreamFXGpuSmoke.dfs -StrictGpu
```

驱动脚本使用一个绝对 `-File` 以及 `-StrictGpu`、`-AllowCommandletRendering`、`-RenderOffscreen` 和 `-d3d12` 启动 `DreamFXStrictGpuBuild`。它要求匹配的 commandlet 完成结果以及一份最终的 `DreamFXValidation` 报告，确认严格 D3D12 成功且 ShaderMap 通过。陈旧的插件无法回退到普通构建。缺少证据、后端不可用或没有启用的 GPU 发射器都会导致检查失败。普通构建保留其 Null RHI 路径。

只有 `-Force`、`-NoSave`、`-Raw`、`-Project` 和 `-Engine` 可与该开关一起使用。使用 `-NoSave` 进行内存中检查。`-Force` 仅绕过新鲜度检查。停在[DFX8018](build-safety.md)，并在采取任何进一步操作之前检查受影响的值。单独检查[渲染帧](visual-regression.md)。

<a id="ci"></a>

## CI

在隔离的测试主机上运行标准门禁以及额外的 GPU 故障与恢复测试。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/ci.ps1 -StrictGpu -Project <project.uproject> -Engine <engine-root>
```

该作业会将显式指定的项目和引擎传递给 `Tests/Tools/Test-GpuValidation.ps1`。它要求在报告 `ci: OK` 之前退出码为零且出现 `S03: OK` 行。GPU 作业会写入包，因此 `-SkipBuild` 和 `-CleanNew` 不兼容。省略 `-StrictGpu` 以保留常规无头门禁。

驱动脚本会在启动前检查正在运行的 Unreal 进程。它会拒绝同一项目或无法识别其项目的进程。使用常规的 `.uproject` 描述符。通过目录联接访问的项目目录按其解析后的路径进行比较。为整个运行保留该主机。`Tests/Tools/Test-DriverModes.ps1` 在不使用 Unreal 的情况下检查参数路由和模拟判定结果。
