---
title: 引擎与后端
description: 选择 Niagara 后端，理解各版本限制，并用相同的测试输入验证新引擎。
---

<a id="one-source-tree-for-both-ue-58-builds"></a>

## 一份源码树，支持两种 UE 5.8 构建

UE 5.8 仍是发布基线。在安装版引擎和源码版引擎上构建同一提交。构建规则会检查哪些 Niagara 调用可以链接。运行时，DreamFX 会检查对应类型并选择可用的图表后端。同时比较生成的 schema 与独立的资产事实。

使用 [能力报告](../tools/capabilities.md) 查看正在运行的编辑器，使用 [证据矩阵](../tools/native-baseline.md) 查看实际测试结果。为每个宿主分别记录提交、引擎变更列表和已启用插件。

<a id="three-outcomes-for-dfm"></a>

## `.dfm` 的三种结果

将 HLSL 写入 Niagara 自定义节点需要 `UNiagaraNodeCustomHlsl::SetCustomHlsl`，而围绕它构建图表还需要另外四个声明。MoonEngine 为全部五者都提供了导出宏；原版引擎则一个都不导出。

但*已导出*与*可达*并非一回事——公有数据成员无需导出宏，公有虚函数通过虚表分发，而作为 `UPROPERTY` 的私有字段可以按名称写入。因此：

| 后端 | 何时 | 行为 |
| --- | --- | --- |
| **direct** | 引擎导出这五个声明 | 调用它们；即 MoonEngine |
| **reflection** | 未导出，但其依赖的所有形态均通过检查 | 从公有接口重建每个操作 |
| **degraded** | 其依赖的某个形态已变动 | **拒绝生成**，并指明是哪一个 |

反射后端是**对照直接后端验证的**，而非假定等价：同一个 `.dfm` 以两种方式构建后读回的 schema 逐字节相同，且跨引擎均成立。

```bash
# force the reflection backend on an engine that does not need it —
# this is how the two paths are diffed on one machine
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Modules/ToonSpin.dfm -ForceReflectionBackend
```

> **注意：**
>
> **产品从来不是受限的部分。** 生成的模块是普通的 `UNiagaraScript`：任何引擎都能加载它、引用它、cook 它并运行它。*在能工作的地方生成，提交资产，所有人皆可使用。*

当两个后端都无法运行时：

| 情况 | 结果 |
| --- | --- |
| 资产已提交且与源码匹配 | 构建跳过，CI 保持通过 |
| 源码已修改但未重新生成 | [DFX5107](../diagnostics/DFX5xxx.md#dfx5107) |
| 完全没有资产 | [DFX5100](../diagnostics/DFX5xxx.md#dfx5100)，并指明未通过的检查 |

<a id="an-experimental-api-drift-must-surface"></a>

## 实验性 API：漂移必须显形

DreamFX 依赖引擎的 Niagara 外部编辑 API（`UNiagaraExternalEditUtilities`），引擎将其标记为 EXPERIMENTAL。**启动自检会显形漂移；它绝不静默吸收。**

这一选择的代价是，引擎升级可能需要改动 DreamFX。其收益是，它不会在无人察觉的情况下，通过一条看似正确实则不然的降级路径生成资产。

<a id="host-projects-must-align-their-content-plugins"></a>

## 宿主项目必须对齐其内容插件

模块探针需要一个基线。如果创作项目启用了诸如 `NiagaraFluids` 之类的内容插件，消费者也必须启用它；否则引用其模块的源码会以缺口或编译错误的形式显形。

**一整族无法解析的名称共享同一前缀，说明缺失的是挂载点，而非源码有误。** 这是环境要求，不是缺陷。

<a id="older-engines-56--57"></a>

## 较旧引擎（5.6 / 5.7）

UE 5.6 和 5.7 使用实验性的 `Compat/` 适配器。模块读取器遵循输入层级，包括由静态开关揭示的子项。渲染器合并 ID 和父版本由引擎管理。不要将它们放入生成的源码中。

Win64 安装版 5.6.1 和 5.7.4 的探测涵盖作用域读取、源码更改与撤销、Effect Type 引用的往返、私有图表、多个事件、重新排序以及独立父级/消费者重新加载。旧引擎拒绝原生支持资产创建、批量保存、Data Channel 对和轻量级写入。这些是针对性的编辑器检查。完整 CI 和目标平台打包需要独立运行。

使用版本匹配的包。共享测试项目可能包含在较旧注册表扫描时被拒绝的 5.8 资产。保留这些文件，记录受影响的路径，并用新名称验证临时样本。切勿在较旧编辑器中重新保存更高版本的包。如果 Intel NPU 初始化阻止 5.7 在隔离测试宿主上启动，某次本地运行使用了 `-DisablePlugins=NNEDenoiser,NNERuntimeORT`。此仅限进程的选项会在该次运行中排除两项可选功能。

<a id="ue-59-checks"></a>

## UE 5.9 检查

5.9.0 安装版构建在 D3D12 上测试了反射后端、GPU 着色器故障与恢复、消费者图表、事件传递以及类型化通道对。当新编辑器 API 在应用记录前检查启用开关的旧值时，条件平台和可扩展性记录保持只读。使用实时清单逐字段检查访问权限。混合轻量级创建器仍仅限于已识别的 5.8 模板。

对于 UE 5.3–5.5，在尝试构建之前运行 [离线安装清单](../tools/capabilities.md)。不声称对这些版本提供编辑器或运行时支持。

<a id="release-verification-snapshot"></a>

## 发布验证快照

1.0.0 门禁（2026-08-13，commit `4e23c55`）在两个引擎上：

| 门禁 | Moon（源码 5.8.1） | 原版（安装版 5.8.1） |
| --- | --- | --- |
| ci（lint→build→verify→corpus） | OK，55 已验证 / corpus 55 | corpus 55/55（单独运行） |
| decompile-all | 45/45 | 24/24 |
| build -All -Force | 55/0/0 | 30/0/0（连续两次） |
| mirror-diff | L1 45/45，L2 45/45 | L1 24/24，L2 24/24 |
| asset-diff | 6 same / 39 different（全部为已声明族） | — |
| L3 运行时等价 | 45 对：7 exact / 0 differ / 38 undecidable | — |
