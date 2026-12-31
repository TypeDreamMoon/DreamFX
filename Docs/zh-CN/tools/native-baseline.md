---
title: 原生 Niagara 证据
description: 在将结果归因于单个资产之前，对照已发现的测试核验 UE 自动化日志和报告。
---

<a id="native-niagara-evidence"></a>

# 原生 Niagara 证据

<a id="audit-one-automation-run"></a>

## 审计一次自动化运行

从插件根目录使用 Python 3.9 或更高版本。保留一次 `Automation RunTests DreamFX` 调用产生的原始编辑器日志，或使用 `-ReportExportPath` 导出的 `index.json`。将进程退出代码保留为单独检查项。[ci.ps1](ci.md) 的控制台摘要省略了各个路径。

```powershell
python -B Tests/Tools/native_automation.py <RunDir>/Editor.log
python -B Tests/Tools/native_automation.py <RunDir>/index.json
python -B Tests/Tools/test_native_automation.py
```

一次使用一个输入。前两个命令将 JSON 写入 stdout。退出码 0 表示每个已发现的路径都有成功结果且计数一致。退出码 1 涵盖失败、跳过、不确定或不完整的运行，包括空发现列表。退出码 2 表示输入或数据结构错误。

日志需要包含发现数量、完整路径列表、每个完成记录之前的一个启动记录，以及最终结果之后匹配的队列排空记录。读取器既接受英文结果标记，也接受 UE 5.7 记录的中文成功和失败标记。未知状态保持为不确定。相同末段名称的替换、重复结果或拼接的运行都会使审计失败。导出的报告提供其自己的测试列表。审计会将各单个状态与汇总计数器进行比较。UE 5.8 将这些计数器中的跳过测试排除在外，因此请检查 `tests` 中是否存在任何跳过的路径。显式的跳过消息也可能将表面上的成功降级。对于未报告跳过就提前返回的测试，此处无法检测。在将其作为证据使用之前，请审查这些断言。

该审计仅检查自动化。请将[完整 CI 门禁](ci.md)、构建、交互式编辑器检查以及[视觉回归](visual-regression.md)的产物分开保存。将原始日志和报告保留在版本控制之外。

<a id="record-asset-evidence"></a>

## 记录资产证据

`Tests/Tools/native_samples.json` 定义了九个类别、输入配方、预期事实、单个资产名称以及精确的测试绑定。每个资产在每个适用的检查中计一次。将两个 S07 对照夹具与多处理程序用例区分开。合成源码测试并不能证明[大型 S05 类别](native-s05.md)可以正常工作。未绑定的单元格保持为 `not_run`。只有在验证测试会覆盖该输入和断言之后，才绑定该测试。当更改输入、断言或分母时，提升 `sampleVersion`。版本 4 在版本 3 的四项独立三次捕获图像检查基础上，新增了编译后的 S07 模拟阶段顺序测试。Null RHI 运行无法证明 GPU 阶段排列、视觉检查或依赖渲染器的粒子回读。Stateless 测试仍涵盖该主机上的重新加载。S05 使用 `kind: "outline"`，并配有一个包含完整[本地作业响应](native-s05.md)的证据目录。

在每个原始运行旁边保存一个 UTF-8 JSON 描述符。将示例元数据替换为受测检出、主机模板修订版或内容指纹、实际引擎构建、已启用插件以及观测到的[后端](../generation/engines.md)。使用特定于主机的目录，并独立保留每次失败尝试。

```json
{
  "sampleVersion": 4,
  "engine": "5.8.4",
  "build": "58902052",
  "distribution": "installed",
  "pluginCommit": "abcdef0",
  "host": "DreamFXTestHost",
  "hostRevision": "template-1",
  "backend": "reflection",
  "plugins": ["DreamFX", "Niagara", "SQLiteCore"],
  "platform": "Win64",
  "rhi": "NullRHI",
  "gpu": "none",
  "exitCode": 0,
  "evidence": "Editor.log"
}
```

对于源码构建，使用 `source`，包括在引擎报告该值时使用构建 `"0"`。引擎版本、构建和强制 RHI 在原始日志中存在时会进行核对。其他元数据由操作员声明。为每个引擎、后端、RHI 和提交分别保留记录。对于渲染 RHI，请报告设备。如果可选的 S03 脚本可用，请使用 `"kind": "gpu"`，并附上其完整的 D3D12 记录和退出代码。审计要求全部十一个用例签名按顺序出现，并有一条最终的 `S03: OK` 行。在两组被拒绝的写入期间，包哈希和写入时间必须保持不变。此运行涵盖编译、转换、着色器映射和恢复。使用渲染帧比较来评估外观。

<a id="verify-a-rendered-sample"></a>

### 验证渲染样本

对于 `S03.smoke`、`S04.mesh`、`S04.combo` 或 `S08.mixed`，使用包含原始 `reference`、`replay` 和 `current` 捕获的目录。每个捕获都需要自己的 `capture.json` 和 PNG。记录两个不同的资产路径和计划帧数。组合用例还要求已启用插件中包含 DreamShader。例如，用这些值替换上方描述符中的相应字段。

```json
{
  "kind": "visual",
  "sample": "S08.mixed",
  "referenceAsset": "/Game/DreamFXStateless/NS_First",
  "candidateAsset": "/Game/DreamFXStateless/NS_Second",
  "frameCount": 48,
  "rhi": "D3D12",
  "gpu": "<exact graphics device from the capture>",
  "evidence": "MixedFrames"
}
```

运行 `python -B Tests/Tools/native_baseline.py run.json --require S08.mixed/visual`。此模式使用 Pillow 和 NumPy，按照固定的[视觉回归默认值](visual-regression.md)重新读取原始像素。更改 HTML 判定结果或提高本地预览容差都不能改变结果。冻结或不一致的基线会阻止通过。匹配的图像只能证明渲染样本，与重新加载和粒子测试无关。

<a id="retain-observations"></a>

### 保留观察结果

可选数组用于保留本地观察结果。例如，在调查不完整捕获时，将这些字段添加到描述符中。该工具仅接受负面观察结果。手动备注不能将单元格变为绿色。

```json
{
  "gaps": [
    {"cell": "S04.combo/visual", "status": "inconclusive", "reason": "Reference replays differ"}
  ],
  "measurements": [
    {"operation": "S05.child outline", "mode": "cold", "textBytes": 8200,
     "ueCalls": 1, "elapsedMs": 5.5, "packages": [], "sourceRanges": []}
  ]
}
```

分别记录完整构建和增量构建、读取和编辑的 `cold` 和 `warm` 观察结果。记录涉及的包和确切的变更文件范围。对于缺失项，按优先级从高到低使用 `fail`、`inconclusive`、`unsupported`、`skipped` 或 `not_run`。保留同一资产的所有原因。缺少必需插件会产生 `unsupported`。将原始失败样本、日志以及任何关联帧保留在描述符旁边。

```powershell
python -B Tests/Tools/native_baseline.py installed/run.json source/run.json
python -B Tests/Tools/native_baseline.py installed/run.json --require S01.reference/reload --require S01.reference/reExport
python -B -m unittest discover -s Tests/Tools -p "test_native_*.py"
```

JSON 输出包含清单，然后包含每次运行自身的证据、资产矩阵以及按能力划分的分母。在解释结果之前检查 `runs[].evidence.faults`。发现列表损坏或进程退出代码非零会使正面证据失效。只要有任何单元格处于待定或失败状态，默认命令就返回 1。只有当所有指定单元格在提供的每次运行中都通过，并且底层运行也通过时，定向门禁才返回 0。无效输入返回 2。不要将定向通过视为完整的兼容性声明。头文件可用性、打包、实时编辑、冷重建、运行时行为和渲染帧各自都需要自己的证据。
