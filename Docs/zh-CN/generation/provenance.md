---
title: 溯源与 verify
description: 生成资产上的戳记包含什么、verify 报告的漂移，以及四条 lint 规则。
---

<a id="the-stamp"></a>

## 那枚戳

DreamFX 生成的每个资产都带有一份溯源记录：

| 字段 | 用来回答 |
| --- | --- |
| 源路径 | 这个资产来自哪个 `.dfs` |
| 源哈希 | 那份源自此之后是否变过 |
| 生成器版本 | 是哪一版 DreamFX 构建的 |
| 模块版本 GUID | 它调用的那些模块自此之后是否变过 |

这枚戳有三个直接用途：**跳过未变更的源**（构建）、**发现失同步**（verify），以及**识别出某个资产是生成的** —— 内容浏览器菜单正是据此知道该提供“打开源文件”而不是“导出”。

<a id="where-the-source-is-recorded"></a>

## 源文件的记录位置

标记是资产上的包元数据，因此会随资产一起保存并提交。它不包含绝对路径：生成资产会被提交，且常常提交到其他仓库，而构建某资产的那台机器上的路径会把该机器的盘符和用户名一并带过去。源文件记录为一个根以及该根内的路径：

| 键 | 保存内容 |
| --- | --- |
| `DreamFX.SourceRoot` | `Game` 表示项目的 FX 源目录（`DreamSource/FX/`，迁移前为 `DFX/`），`Plugin.<Name>` 表示插件的 FX 源目录（`Root=` 使用的拼写），`Project` 表示位于所有源目录之外但在项目目录内的源文件，位于项目外的源文件则留空 |
| `DreamFX.SourcePath` | 该根内的路径，例如 `FX/NS_DreamCityFallingLeaves.dfs`；根为空时仅记录文件名 |
| `DreamFX.SourceHash` | 源哈希，包含它读取的 `.dfe` 文件及父级 |
| `DreamFX.GeneratorVersion` | 生成器版本 |
| `DreamFX.ModuleDependencies`, `DreamFX.ModuleVersions` | 所使用的模块，以及每个模块的版本 |
| `DreamFX.PlanDigest` | [增量构建](../tools/incremental-builds.md)基线（仅系统） |

命令需要时才会查找该文件——Open Source、Rebuild from Source、Verify、Write Back to Source，以及生成资产横幅上的链接：会在这台机器的各个根中查找根（`Project` 是项目目录），再把路径拼接到该根上。同一棵树检出到其他任何位置时仍是同一位置，因此在一台机器上构建的资产在另一台机器上仍是最新的，并能在那里打开其源文件。根按名称记录，而不是按文件夹记录，因此将源文件从 `DFX/` 移到 `DreamSource/FX/` 后，所有戳记仍保持最新。

在不改变源文件文本的情况下移动或重命名源文件会改变其位置，因此下一次普通构建会重新生成资产并重写标记。Verify 不比较位置。

位于项目外的源文件，其位置在其他地方没有意义，因此只记录其文件名。此类资产会照常构建和验证，但编辑器命令无法找到其源文件。请将源文件放在源目录下。

<a id="stamps-written-by-older-dreamfx-versions"></a>

### 旧版 DreamFX 写入的标记

旧版本还会存储 `DreamFX.SourceFullPath`，即构建该资产的机器上的绝对路径。系统仍会读取它：当根和路径无法指向某个文件时，命令会回退到它。仍携带它的标记会被视为已过期，因此每个此类资产的下一次 `build` 会重新生成该资产一次，并在保存时不带该键。`verify` 既不会报告它，也不会重写它。要一次性清理整棵树，请运行 `dfx.ps1 build -All` 并提交重新构建的资产。

这些旧版本通过查找该键来判断资产是否为生成资产。在其中一个旧版本中打开时，由本版本构建的资产会显示 *Export .dfs* 而不是 *Open Source*；其构建仍会将其识别为最新。

<a id="what-verify-catches"></a>

## `verify` 抓什么

```bash
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 verify -All
```

它什么都不写 —— 不写资产，也不写戳记 —— 只做比较。`.dfe` 文件会被跳过：它们不生成资产，因此没有什么可比的。

| 码 | 意思 |
| --- | --- |
| [DFX7001](../diagnostics/DFX7xxx.md#dfx7001) | 资产没有 DreamFX 戳记：它从来不是由这份源生成的，或者是手工制作的 |
| [DFX7002](../diagnostics/DFX7xxx.md#dfx7002) | 资产**已过期**：它是由这份源的另一个修订版本生成的 |
| [DFX7003](../diagnostics/DFX7xxx.md#dfx7003) | 资产由较旧版本的 DreamFX 生成（一个警告；建议重建） |
| [DFX7004](../diagnostics/DFX7xxx.md#dfx7004) | 资产不存在：这份源从未被构建过 |
| [DFX7005](../diagnostics/DFX7xxx.md#dfx7005) | 模块版本漂移（在 `-StrictVersions` 下为错误） |

> **注意：**
>
> **`verify` 是四步 CI 中唯一能抓到这种情况的一步**：有人编辑了一个 `.dfs`，没有重建，就把两者都提交了。单跑 `build` 永远不会因此失败，因为构建会修复它。只有把戳记与源进行比较，才能显示已提交的资产与已提交的文本互相矛盾。

`-StrictVersions` 把 R7 模块版本不匹配从警告提升为错误。发布门禁需要如此：用与文本所描述的不同模块构建出来的资产不得发布。

<a id="the-four-lint-rules"></a>

## 四条 lint 规则

Lint 只读源，不碰资产，所以它是最快失败的一步：

| 码 | 抓什么 |
| --- | --- |
| [DFX7101](../diagnostics/DFX7xxx.md#dfx7101) | GPU 发射器没有 `FixedBounds`。GPU 发射器无法计算自己的边界 |
| [DFX7102](../diagnostics/DFX7xxx.md#dfx7102) | 基于速率的生成（`SpawnRate` / `SpawnPerUnit` / `SpawnPerFrame`）没有上限 |
| [DFX7103](../diagnostics/DFX7xxx.md#dfx7103) | 随机性没有 `Determinism = true`，于是每次运行看起来都不一样 |
| [DFX7104](../diagnostics/DFX7xxx.md#dfx7104) | 渲染器既没有 Material，也没有 DreamFX 为其类型所知的默认值 —— 它不会绘制 |

> **注意：**
>
> DFX7102 不把 `SpawnParticlesInGrid` 当作基于速率的生成：它和 `SpawnBurst` 一样是每循环一次的爆发（X·Y·Z），上限由循环决定。Lint 规则必须贴合语义，不然它就会变成噪音。

<a id="the-same-thing-from-the-editor"></a>

## 编辑器侧的同一件事

*Tools ▸ DreamFX ▸ Verify DFX* 跑的是同一趟，并报告一条 toast：

| toast | 条件 |
| --- | --- |
| `DreamFX: {N} source(s) verified, all assets in step.` | 干净 |
| `DreamFX: {Drifted} of {N} source(s) out of step ({Failed} failed). See the Output Log.` | 有漂移或失败 |

<a id="what-happens-if-you-hand-edit-a-generated-asset"></a>

## 手改了生成的资产会怎样

下一次显式的完整重建会把它清除，且不会询问。当它的源和计划已是最新时，普通保存可能会跳过该包。这不是缺陷 —— 这是该模型的定义：**文本是唯一真相。**

生成资产在编辑器里显示一条警告横幅，上面有一个指向其源文件的链接。在那里改。
