---
title: 布局与命名
description: DreamFX 源文件在 DreamSource 布局中的位置、从已弃用的 DFX/ 目录迁移、Root 与 Name 如何解析为资产路径、模块搜索路径，以及哪些内容应纳入版本控制。
---

<a id="source-roots"></a>

## 源码根

源码根是 DreamFX 从中读取 `.dfs` / `.dfe` / `.dfm` 文件的目录。项目有一个源码根，每个插件也可以有自己的源码根。自 [DreamSource 布局](#the-dreamsource-layout) 起，它们位于 `DreamSource/FX/` 下：

```text
DevTest/
  Config/
    DefaultDreamSource.ini          the project's source directory (Project Settings ▸ Dream Source ▸ FX)
  DreamSource/
    FX/                             the project's source root
      Effects/
        NS_Hello.dfs
      Emitters/
        E_MoonFlashCard.dfe
      Modules/
        ToonSpin.dfm
      Decompiled/
      DreamFX.code-workspace
      .dreamfx/
        index.db                    the module index; not in version control
  Intermediate/
    DreamSource/
      fx.db                         the bridge's last diagnostics
      FX/
        Bridge/                     Requests/, Responses/, status.json
  Plugins/
    MoonToon/
      DreamSource/
        FX/                         a plugin's source root
```

每个根都会被发现有、被文件监视器监视、并被 `build -All` 扫描收录。多启用一个插件就多一个根；无需注册任何东西。

仍将源文件保留在旧的 `DFX/` 目录中的项目或插件仍可正常工作：参见 [读取哪个目录](#which-directory-is-read)。

<a id="the-dreamsource-layout"></a>

## DreamSource 布局

每个带有文本源的 Dream 插件都会将其放在一个 `DreamSource/` 目录下，每种语言一个子目录，其生成的数据则放在 `Intermediate/DreamSource/` 下。对于 DreamFX 来说，这就是 `DreamSource/FX/`，它取代了项目根目录下的 `DFX/` 目录。

<a id="the-setting"></a>

### 该设置

*Project Settings ▸ Dream Source ▸ FX ▸ Source Directory*，存储在 `Config/DefaultDreamSource.ini` 中：

```ini
[/Script/DreamFXEditor.DreamFXSourceSettings]
SourceDirectory=(Path="DreamSource/FX")
```

| | |
| :-- | :-- |
| 默认值 | `DreamSource/FX` |
| 相对于 | 项目目录。空值或绝对路径会被忽略并使用默认值，因此每个检出以及 [VSCode 扩展](../tools/vscode.md) 都会解析到同一个目录 |
| 生效 | 在编辑器重启后：源监视器会在启动时针对该目录进行设置 |
| 插件 | 不可配置：插件的源文件始终位于 `<Plugin>/DreamSource/FX` 中 |

*Decompiled Output Directory*（*Project Settings ▸ Plugins ▸ DreamFX*，`Config/DefaultEditor.ini`）会跟随源目录：为空时（即其默认值）表示 `<source directory>/Decompiled`。旧的默认值 `DFX/Decompiled` 会按与空值相同的方式读取。其他任何值都会按原样使用，相对于项目目录。

<a id="which-directory-is-read"></a>

### 读取哪个目录

对于项目，`C` 是已配置的目录，`L` 是 `<Project>/DFX`：

| `C` 存在 | `L` 存在 | 读取 | 消息 |
| :-- | :-- | :-- | :-- |
| 是 | 否 | `C` | — |
| 是 | 是 | `C`；`L` 被**忽略** | Output Log 警告，以及一条编辑器通知：将 `L` 中仍保留的内容合并到 `C`，然后将其删除 |
| 否 | 是 | `L`，已弃用 | Output Log 警告，以及一条带有 **迁移** 按钮的编辑器通知（[见下文](#the-migration-notice)） |
| 否 | 否 | `C` | —；任何在那里写入第一个文件的操作（Adopt、*Open DreamFX Workspace*、`dfx index`）都会创建它 |

遗留的 `DFX/` 永远不会从该规则中移除：它会永久保持可用，而警告只是说明它已弃用。将 `C` 配置为 `DFX` 并不属于遗留情况：这正是所要求的行为。

该答案在编辑器会话期间固定不变。编辑器运行期间出现、消失或被移动的目录——包括迁移在内——会在下次启动时被重新识别。每次 commandlet 运行都是一个独立进程，并会重新解析它。

插件会在 `<Plugin>/DreamSource/FX` 存在时读取它，否则读取 `<Plugin>/DFX`。插件的 `DFX/` 也已弃用，但它只会收到 Output Log 警告：对于插件，没有通知，也没有迁移按钮。

这些警告在每个进程中以 `LogDreamFX: Warning` 的形式写入一次，无论是在编辑器中还是在每次 commandlet 运行中（包括 `dfx.ps1`）。

在移动前写入的 `from "DFX/Emitters/E_Flash"` 在移动后仍能解析：在针对每个源码根尝试该路径之前，会先去掉开头的 `DFX/` 或已配置的目录（`DreamSource/FX/`）。移动源文件绝不会编辑它们，并且 `Name=` / `Root=` 相对于根目录，因此每个生成的资产路径都保持不变。

<a id="old-and-new-paths"></a>

### 新旧路径

| 之前 | 现在 |
| :-- | :-- |
| `<Project>/DFX/` | `<Project>/DreamSource/FX/`（*Source Directory* 设置） |
| `<Plugin>/DFX/` | `<Plugin>/DreamSource/FX/` |
| `DFX/Decompiled/` | `<source directory>/Decompiled/`（*Decompiled Output Directory* 为空） |
| `DFX/DreamFX.code-workspace`, `DFX/.vscode/` | `<source directory>/DreamFX.code-workspace`, `<source directory>/.vscode/` |
| `DFX/.dfx-index.json`, `.dfx-index.json.inflight`, `.dfx-index.json.quarantine` | `<source directory>/.dreamfx/index.db` |
| `Saved/DreamFX/Bridge/` (`Requests/`, `Responses/`, `status.json`) | `Intermediate/DreamSource/FX/Bridge/`；协议保持不变 |
| `Saved/DreamFX/Bridge/diagnostics.json` | `Intermediate/DreamSource/fx.db`，表 `diagnostics` |
| `Saved/DreamFX/{Pull,BuildSafety,WriteBack,DynamicMesh}/`, `Saved/DreamFX/*.facts`, `Saved/DreamFX/l3-report.md` | 保持不变 |

`<source directory>` 是 [上面的规则](#which-directory-is-read) 所选择的目录，因此仍使用 `DFX/` 的项目会将其索引保留在 `DFX/.dreamfx/index.db` 中。这两个数据库在 [VSCode 与模块索引](../tools/vscode.md#the-module-index) 和 [编辑器集成](../tools/editor-integration.md#the-bridge) 中有所描述。

<a id="the-migration-notice"></a>

### 迁移通知

当项目的源文件仍位于 `DFX/` 中时，编辑器会在启动时显示一条带有三个按钮的通知：

| 按钮 | 效果 |
| :-- | :-- |
| **迁移** | 移动该文件夹，并在下文提供重启选项 |
| **不再显示** | 在这台机器上停止显示该通知：`bHideFXMigrationNotice=True` 位于 `[DreamSource]` 下，后者位于用户级 `EditorPerProjectUserSettings.ini` 中，而该文件位于 `Saved/Config/` 下。Output Log 仍会显示该警告 |
| **稍后** | 关闭该通知，直到下次启动 |

**迁移** 在已配置的目录已存在时会拒绝操作——它从不合并。否则，它会：

1. 将 `DFX/` 整体移动到已配置的目录：其中的 `.git`（将效果保存在自己的仓库中的项目）也会一并移动。当重命名被拒绝时，它会先复制，然后删除旧文件夹；无法删除的文件夹会留在原处并给出警告，之后会被忽略。
2. 将旧的 `.dfx-index.json`、`.inflight` 和 `.quarantine` 文件导入 `.dreamfx/index.db`，然后删除它们。如果失败，什么也不会丢失：文件会保留，下一次 `dfx index` 会导入它们。
3. 重写 `DreamFX.code-workspace` 中指向被移动文件夹之外的相对文件夹路径，使它们指向深一层后原本指向的位置；随之一同移动的内部文件夹保留其路径。
4. 删除 `Saved/DreamFX/Bridge/`。
5. 提供 **Restart Now** / **Later** 选项。在重启之前，编辑器会将新的源码、索引和工作区文件写入新位置，但保存时构建仍监视旧位置，因此请在继续编辑前先重启。

在按下它之前，关闭已打开 `DFX/` 中文件的 VSCode 窗口。该提示只出现在交互式编辑器中：在 commandlet、自动化运行、无人值守会话中或 `-NoDreamFXEditor` 下从不会出现，这些情况只会记录警告。当 `DreamSource/FX/` 和 `DFX/` 同时存在时，该提示没有 Migrate 按钮；它会要求你手动合并。

[VSCode 扩展](../tools/vscode.md#the-dreamsource-layout) 提供与命令 *DreamFX: Migrate to DreamSource* 相同的迁移操作。

<a id="migrating-by-hand"></a>

### 手动迁移

1. 关闭编辑器。
2. 移动文件夹：`DFX/` → `DreamSource/FX/`（或 *Source Directory* 指向的任何位置）。保持其完整，包括 `.git`。使用 git 时：`git mv DFX DreamSource/FX`。
3. 删除 `Saved/DreamFX/Bridge/`。
4. 启动编辑器。随文件夹一同移动的旧 `.dfx-index.json*` 文件会被导入 `.dreamfx/index.db`，并由下一次 `dfx.ps1 index`（或桥接的 `refreshIndex`）删除。`DreamFX.code-workspace` 会在下一次 *Open DreamFX Workspace* 时重写。

插件源码的迁移方式相同：`<Plugin>/DFX/` → `<Plugin>/DreamSource/FX/`。

<a id="root-and-name"></a>

## `Root` 与 `Name`

两个头部参数决定资产落在哪里：

```cpp
System(Name="Effects/NS_Spark", Root="Game")     // -> /Game/Effects/NS_Spark
Emitter(Name="Emitters/E_Card", Root="Plugin.MoonToon")  // -> /MoonToon/Emitters/E_Card
Module(Name="Modules/Moon/ToonSpin", Root="Plugin.DreamFX")
```

| `Root` | 挂载点 |
| --- | --- |
| `"Game"` 或 `""` | `/Game` |
| `"Plugin.<PluginName>"` | 该插件的内容根，例如 `/MoonToon` |

一个 `Root` 如果未指向任何已挂载的内容根，或者一个 `Name` 在最后一个斜杠之后没有任何内容，都是 [DFX3000](../diagnostics/DFX3xxx.md#dfx3000)。

> **注意：**
>
> **文件所在的位置并不等于资产去往的位置。** 目录只决定哪个源码根拥有该文件；资产路径来自 `Root` + `Name`。保持二者平行是约定（`DreamSource/FX/Effects/NS_Spark.dfs` 声明 `Name="Effects/NS_Spark"`），但语言本身并不要求如此——唯一要求的是下面的 `Decompiled/` 命名空间。

<a id="the-extension-has-to-match-the-declaration"></a>

## 扩展名必须与声明匹配

| 文件 | 可声明 |
| --- | --- |
| `.dfs` | `System` |
| `.dfe` | `Emitter` |
| `.dfm` | `Module` 或 `DynamicInput` |

不匹配就是 [DFX2021](../diagnostics/DFX2xxx.md#dfx2021)，并且消息会给出要重命名成的文件名。一个文件只能包含一个顶层对象；其后的任何内容都是 [DFX2022](../diagnostics/DFX2xxx.md#dfx2022)。

<a id="how-a-from-path-resolves"></a>

## `from` 路径如何解析

```cpp
Emitter Flash from "../Emitters/E_MoonFlashCard" { ... }
```

先相对于**引用文件**解析，然后依次对每个源码根解析。开头的 `DFX/` 或配置的源码目录（`DreamSource/FX/`）会先被去掉，因此按 [DreamSource 布局](#the-dreamsource-layout) 之前写法书写的路径仍可解析。扩展名可选。

<a id="module-search-paths"></a>

## 模块搜索路径

短模块名（`GravityForce`）在搜索路径上解析。引擎的三个默认路径始终在列表中：

```
/Niagara/Modules      /Niagara/DynamicInputs      /Niagara/Functions
```

你自己的模块文件夹通过系统 `Settings` 中的 `ModulePaths` **追加**（而非替换）：

```cpp
Settings = {
    ModulePaths = ["/Niagara/Modules", "/Game/FX/Modules"];
}
```

当短名称有歧义时，写一个更长的路径——像 `Spawn/Initialization/V2/InitializeParticle` 这样的部分路径就够了，很少需要完整资产路径。什么都没找到是 [DFX3001](../diagnostics/DFX3xxx.md#dfx3001)；找到了但没有这样的输入是 [DFX3003](../diagnostics/DFX3xxx.md#dfx3003)——这两种笔误会分别报告，因为否则它们读起来一模一样。

<a id="the-decompiled-output-directory"></a>

## 反编译输出目录

*Export .dfs* / *Export .dfe* 写入 **Decompiled Output Directory**：默认是项目源码目录（`DreamSource/FX/Decompiled`）内的 `Decompiled/`，可在 *Project Settings ▸ Plugins ▸ DreamFX* 中更改。

那里的文件是**一等源码**：会被监视、构建、lint、进 CI。有一条规则适用于它们，而不适用于其他任何文件——它们必须命名到 `Decompiled/` 命名空间中：

```
/Game/FX/NS_X  ──export──>  DreamSource/FX/Decompiled/Game/FX/NS_X.dfs
                            Name="Decompiled/FX/NS_X"
                            ──build──>  /Game/Decompiled/FX/NS_X
```

因此，导出内容**在结构上不可能触及原始资产**，无论怎么编辑。早于该安排的旧导出会被 [DFX8013](../diagnostics/DFX8xxx.md#dfx8013) 拒绝，而不是照常执行；重新导出即可替换它们。完整说明见 [Export vs Adopt](../generation/adopt.md)。

<a id="two-generated-files"></a>

## 两个生成文件

| 文件 | 由谁写入 | 用途 |
| --- | --- | --- |
| `DreamSource/FX/DreamFX.code-workspace` | *Open DreamFX Workspace* | 一个 VSCode 工作区，每个源码根对应一个文件夹。**每次完全重写，从不合并**——将个人设置保留在 `DreamSource/FX/.vscode/` 中 |
| `DreamSource/FX/.dreamfx/index.db` | `dfx.ps1 index` | 搜索路径上的每个模块和动态输入，及其栈、分类、描述和**输入签名**；编辑器扩展读取它以实现补全 |

两者都位于项目的源码目录中，无论 [该规则](#which-directory-is-read) 选中了哪一个。

索引是一个命令，而不是自动的东西：它会启动引擎，在本机实测中，571 个模块带输入探测耗时 8.1 秒（不带探测为 2.9 秒）。见 [VSCode and the module index](../tools/vscode.md)。

<a id="what-belongs-in-version-control"></a>

## 哪些内容应纳入版本控制

**每个 `.dfs`、`.dfe` 和 `.dfm`。** 它们就是源码。

生成的 `.uasset` 文件是团队决定，两种答案都可行：

- **不提交它们**——需要的人运行 `build -All`。树最干净，但每个人都必须能够生成。
- **提交它们**——检出后即可使用，并且 `ci.ps1` 中的 `verify` 会监视源码被编辑但未重建的情况。在无法生成 `.dfm` 图的引擎上工作的团队**必须**提交模块资产，否则使用者根本没有脚本（[DFX5100](../diagnostics/DFX5xxx.md#dfx5100) / [DFX5107](../diagnostics/DFX5xxx.md#dfx5107)）。

唯一应排除的目录是源码目录中的 `.dreamfx/`：`index.db` 记录引擎路径和已启用的插件列表，所以在下一台机器上就是错的。它会自行排除：DreamFX 在创建该文件夹时会向其中写入 `*` 的 `.gitignore`，因此无论源码位于 `DreamSource/FX/` 还是仍在 `DFX/`，其中的任何内容都不会显示为未跟踪。`Intermediate/` 和 `Saved/` 本就在版本控制之外。
