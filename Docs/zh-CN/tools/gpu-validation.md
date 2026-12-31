<a id="niagara-gpu-compile-validation"></a>

# Niagara GPU 编译验证

使用一台具备图形能力的 Windows 主机，并准备 Unreal Engine 5.8 和一个空闲项目。选择一个包含已启用 GPU 发射器的系统源。从项目根目录运行构建。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build Plugins/DreamFX/DreamSource/FX/Samples/NS_DreamFXGpuSmoke.dfs -StrictGpu -Force
```

严格的 commandlet 入口点是 `-run=DreamFXStrictGpuBuild -StrictGpu`。它要求为当前活动的图形目标提供最新的计算着色器。仅含 CPU 的系统或仅含已禁用 GPU 发射器的系统会以 `NotApplicable` 使此请求失败。对于已启用的 GPU 发射器，NullRHI 主机会返回 `Unavailable`。普通无头构建在该环境中仍可验证 CPU 代码和 GPU 转换。

严格编译失败时，生成器会在记录成功标记或保存系统包之前停止。`-Force` 仅绕过新鲜度检查。[重建安全检查](build-safety.md) 仍然适用。一份编译报告只描述一次尝试。生成器在解决渲染器绑定后可以再次编译。请检查最后一份报告**和** commandlet 结果，因为后续验证或保存仍可能失败。

<a id="reading-the-result"></a>

## 读取结果

以 `DreamFXValidation` 开头的 `LogDreamFX` 行携带紧凑 JSON。适配器通过 `FCompileStateInfo::Validation.ToJson()` 暴露同一对象。

| 字段 | 含义 |
| --- | --- |
| `system`, `rhi`, `target` | 系统对象路径、RHI 名称和着色器格式。没有渲染 RHI 时，目标为空。 |
| `strictGpu`, `succeeded` | 本次编译尝试所请求的策略和结果。 |
| `cpuVm` | 对照实时图的 CPU 脚本状态、VM 字节码和已安装编译 ID。 |
| `gpuTranslation` | 每个合并计算脚本上的当前 GPU 脚本 ID 和转换后的 HLSL。粒子存根不需要 CPU 字节码。 |
| `shaderMap` | 覆盖活动排列并与脚本和目标匹配的已完成、有效且完整的计算映射。 |
| `gpuScripts` | 每个发射器的脚本路径、HLSL 字符数、目标平台、排列数、检查项、原始错误和警告。Niagara 可能将错误拼写为 `err0r`。 |
| `gpuScripts[].idMismatches` | 与已安装的 VM 相比，哪些目标、着色器资源或映射 ID 比较失败。 |
| `gpuScripts[].initialIdMismatches` | 如果 Niagara 针对稳定后的参数重新编译了受影响的脚本，则为第一轮差异。最终映射检查仍是强制性的。 |
| `gpuScripts[].diagnosticRetry` | 当严格检查具有有效转换、映射失败且没有编译器文本时，可以要求 Niagara 在单独的资源上编译同一 HLSL。`RecoveredErrors` 标识额外诊断。重试永远不能将原始失败变为成功。 |
| `disabledGpuEmitters` | 有意从 GPU 检查中排除的句柄。 |
| `executableErrors` | 缺失、过期或失败的脚本，附带所有者与可用消息。 |
| `newShaderErrors` | 在提供了可比较的编辑前快照时存在。比较所有者、脚本和确切消息，并保留重复计数。即使错误未发生变化，也仍会使严格检查失败。 |
| `materials`, `unreadyMaterials` | 在游戏线程上采样的已创作 GPU 渲染器材质的就绪状态。待处理材质可能在成功的计算编译后仍然存在。运行时材质绑定需要实时捕获。 |
| `frame` | 在本编译报告中始终为 `NotRun`。对于渲染帧和运动，请使用 [视觉回归](visual-regression.md)。 |

Niagara 的异步编译器可能在应用快速迭代参数之前请求映射，然后在应用这些参数之后计算已安装的脚本 ID。当完整且无错误的映射具有不同的 ID，但着色器资源与已安装的 VM 匹配时，DreamFX 会为受影响的脚本再请求一次编译。它会保留第一次比较并再次运行完整检查。针对失败映射的单独诊断重试只能提供错误文本。

`Passed` 和 `Failed` 是观察结果。`NotRun`、`NotApplicable`、`Unavailable`、`Pending` 和 `TimedOut` 保留无法确定通过的原因。严格等待默认在游戏线程上轮询未完成的工作，最长 120 秒。这是每次等待的协作式预算。单个引擎回调可能超过该预算。不会终止任何着色器工作线程。

<a id="running-the-s03-regression"></a>

## 运行 S03 回归测试

使用专用的 [测试主机](../../../Tools/TestHost/README.md)，其中已构建当前插件。脚本会在 `/Game/DreamFXAutomation/S03_<id>` 下写入新的隔离包，并将每次尝试的源文件和日志保留在 `Saved/DreamFX/S03/<id>` 下。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/Tests/Tools/Test-GpuValidation.ps1 -Project ./DreamFXTestHost.uproject -Engine <EngineRoot>
```

该脚本在 D3D12 上构建 GPU 冒烟示例的副本。它检查不带 `-Force` 的未更改构建，向粒子速度输入两次注入一个未知的 HLSL 函数，然后将其替换为另一个无效函数，并检查诊断数量和符号。它在同一脚本路径下使用热缓存重新访问第一个输入，并拒绝来自另一个输入的诊断。每个无效函数都必须在着色器层失败，同时 VM 和转换通过。每次拒绝都必须使最后一次成功包的哈希和写入时间保持不变。修复后的构建必须再次通过。单独的用例涵盖严格和普通 NullRHI、仅 CPU 以及已禁用的 GPU 发射器。只有在所有检查完成后，脚本才以 `S03: OK` 结束。

`DreamFX.Regression.Compile.GpuValidation` 补充这些独立流程。它处理临时 Niagara 系统，在同一着色器资源上替换诊断，演练已耗尽的等待预算，移除并恢复转换数据，并禁用发射器。注入的诊断用于测试报告和比较。只有 D3D12 脚本会演练实际失败的 GPU 编译器作业。
