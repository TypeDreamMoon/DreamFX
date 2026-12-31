---
title: 构建、审查并恢复 Niagara 效果
description: 针对 UE 5.8 测试项目的三个练习，包含具体的归属、播放和恢复检查。
---

<a id="build-review-and-recover-a-niagara-effect"></a>

# 构建、审查并恢复 Niagara 效果

使用一个单独的 UE 5.8 项目，并重新构建 DreamFX 编辑器插件。在 PowerShell 7 中从项目目录运行命令。在每次命令行练习之前关闭该项目的编辑器。中间的练习在编辑器内运行。

<a id="build-astral-iris-from-source"></a>

## 从源码构建 Astral Iris

启用 DreamShader 2.2 以及 DreamFX 和 Niagara。预留示例的 `DreamFXCombat` 源码路径和资产路径。安装程序会检查冲突。重建现有安装时，保留该安装并省略 `-Install`。

```powershell
$ErrorActionPreference = 'Stop'
$Project = (Resolve-Path -LiteralPath 'Demo.uproject').Path
$Engine = '<UE 5.8 root>'
& pwsh -NoProfile -File Plugins/DreamFX/Tools/Build-DreamFXSet.ps1 -Project $Project -Engine $Engine -Install -Preview -FrameRate 30 -Width 960 -Height 540
$code = $LASTEXITCODE
if ($code) { throw "Set build failed with exit code $code" }
```

[示例库](../../../Examples/Combat/README.md) 包含四个效果。播放 3.1 秒的连击，并检查 1.87 秒附近的爆发。四个材质和八个共享发射器为这些系统提供支持。片段仍是源文件。

要在一次性安装上测试共享，请使用 [readScope](../tools/source-scopes.md) 读取位于 `/setting/RandomSeed` 的 `E_IrisMotes.dfe`。其消费者是 Seal 和 Combo。在项目副本中，将种子从 `72` 改为 `73`。在重新构建之前，这两个系统各自的 `verify` 应报告 [DFX7002](../diagnostics/DFX7xxx.md#dfx7002)。Cross 仍应通过验证。为消费者使用 `build <file.dfs> -Incremental`。再次验证它们，然后读取 Motes 发射器的资产设置。两个系统都应显示 `73`。若更改仅限于一个消费者，请在该系统中使用发射器覆盖。

<a id="preview-a-single-change-on-a-native-effect"></a>

## 在原生效果上预览单个更改

1. 在内容浏览器中，于 `/Game/` 中选择一个已保存的、未托管的 CPU Niagara 系统，该系统需启用 Gravity Force 模块、使用字面量 Gravity 向量并具有快速迭代参数。打开 **DreamFX ▸ 在 DreamFX Workbench 中预览**。
2. 打开 **审查 ▸ 资产大纲**。确定目标发射器和粒子更新模块。选择其 Gravity 输入。在 **字段** 中搜索 `Gravity`，然后返回 **细节**。
3. 仅更改 Z。例如，如果原始值为 `(0, 0, -530)`，可尝试 `(0, 0, -460)`。保持 **允许原生事务** 处于关闭状态。选择 **审查编辑**，确认值和目标，然后选择 **应用到副本**。
4. 在视口中检查新的轨迹。**重新加载** 会恢复原始内容。其已保存字节和脏标志应保持不变。缺失或已链接的输入、不明确的模块，或不受支持的渲染器状态，都值得在 Niagara 中检查。

有关单独的实时事务，请参见 [审查与选择性保存](../tools/workbench-review.md)。对于托管效果，请使用 **源码大纲**。源码编辑、内存中的事务和资产保存具有不同的回执。

<a id="diagnose-and-recover-a-gpu-failure"></a>

## 诊断并恢复 GPU 故障

使用一个 Windows D3D12 测试项目。以下脚本会预留新的输出，并将每个源码变体和日志保存在 `Saved/DreamFX/S03/<run>` 下。

```powershell
$ErrorActionPreference = 'Stop'
& pwsh -NoProfile -File Plugins/DreamFX/Tests/Tools/Test-GpuValidation.ps1 -Project $Project -Engine $Engine
$code = $LASTEXITCODE
if ($code) { throw "GPU checks failed with exit code $code" }
```

比较四个失败案例 `Bad1`、`Bad2`、`Changed` 和 `WarmOriginal`。第一个符号失败两次。替换会更改符号而不更改错误数量。重放第一个变体必须再次识别出第一个符号。在这些失败期间，最后一个成功包的哈希和写入时间保持不变。`Recovered` 需要当前的 compute ShaderMap。

应看到全部十一个已检查案例、最终的 `S03: OK` 以及退出码为零。[严格编译](../tools/strict-gpu-driver.md) 和 [帧比较](../tools/visual-regression.md) 覆盖不同的失败模式。普通项目重建期间出现的 [丢失拒绝](../tools/build-safety.md) 需要审查原始内容。在使用 [恢复](../tools/recovery.md) 之前，请保留两个版本。
