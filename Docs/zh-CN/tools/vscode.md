---
title: VSCode 与模块索引
description: workspace 文件包含什么、VSCode 如何被发现、跳转链接的规则、扩展在 DreamSource 布局中读取什么，以及模块索引为什么要探测输入签名。
---

<a id="open-dreamfx-workspace"></a>

## Open DreamFX Workspace

*Tools ▸ DreamFX ▸ Open DreamFX Workspace (VSCode)* 会重写项目源目录中的 `DreamFX.code-workspace`（`DreamSource/FX/`，参见[DreamSource 布局](../getting-started/project-layout.md#the-dreamsource-layout)），然后依次通过 VSCode → 系统默认编辑器 → 记事本启动它。

```json
{
  "folders": [
    { "name": "DreamFX Source", "path": "." },
    { "name": "Plugin: DreamFX", "path": "../../Plugins/DreamFX/DreamSource/FX" }
  ],
  "settings": {
    "files.associations": { "*.dfs": "dreamfxlang", "*.dfe": "dreamfxlang", "*.dfm": "dreamfxlang" }
  },
  "extensions": {
    "recommendations": ["typedreammoon.dreamfxlang-language-support"]
  }
}
```

> **警告：**
>
> **该文件每次都会被完全重写，从不合并。** 手动添加的 `launch` 或 `tasks` 块会丢失。每用户的配置应放在 `DreamSource/FX/.vscode/` 中。

项目根始终排在第一位，且始终为 `"."` —— workspace 文件就位于其中，而稳定的文件夹标识能让 VSCode 的逐文件夹状态在重写后依然保持关联。位于其他驱动器上的插件根在 Windows 上没有相对路径形式，因此会使用绝对路径。

`dreamfxlang` 是 [DreamFXLang 扩展](https://github.com/TypeDreamMoon/dreamfx-language-support)注册的语言 id。无论该扩展是否安装，这条关联都会被写入 —— 没有它 VSCode 会回退到纯文本，这无害 —— 而推荐项是 VSCode 只显示一次、被忽略后便不再显示的提示。

| 提示 | 条件 |
| --- | --- |
| `DreamFX failed to create workspace: {Error}` | 文件无法写入 |
| `Opened DreamFX workspace in VSCode: {Path}` | VSCode 已启动 |
| `Opened DreamFX workspace: {Path}` | 系统默认编辑器已启动 |
| `Opened DreamFX workspace in Notepad: {Path}` | 记事本已启动 |
| `DreamFX could not open workspace: {Path}` | 所有启动器都失败 |

<a id="how-vscode-is-discovered"></a>

## VSCode 如何被发现

仅限 Windows，从最具体到最一般。磁盘上存在的第一个候选者胜出。

| # | 位置 |
| :-- | :-- |
| 1–2 | `%LOCALAPPDATA%\Programs\Microsoft VS Code\{Code.exe, bin\code.cmd}` |
| 3–4 | `%LOCALAPPDATA%\Programs\Microsoft VS Code Insiders\{Code - Insiders.exe, bin\code-insiders.cmd}` |
| 5–6 | `%ProgramFiles%\Microsoft VS Code\{Code.exe, bin\code.cmd}` |
| 7–8 | `%ProgramFiles(x86)%\Microsoft VS Code\{Code.exe, bin\code.cmd}` |
| 9 | 每一个 `PATH` 条目，检查 `code.cmd`、`code.exe`、`Code.exe`、`code-insiders.cmd`、`Code - Insiders.exe` |

打开一个 **workspace** 会遵守 *Open Workspace In New Window*。打开一个**文件**时始终传递 `--reuse-window -g <path>:<line>:<col>` —— 每次诊断跳转都开一个新窗口将无法使用。

<a id="the-dreamsource-layout"></a>

## DreamSource 布局

从 0.8.0 版起，DreamFXLang 扩展遵循与插件相同的[布局](../getting-started/project-layout.md#the-dreamsource-layout)，该版本需要 VS Code 1.147 或更高版本：它使用该版本自带的 `node:sqlite` 读取数据库。

| 内容 | 扩展查找的位置 |
| :-- | :-- |
| 项目的源文件 | `Config/DefaultDreamSource.ini` 中的 `SourceDirectory`，默认为 `DreamSource/FX`；当那里只有旧版 `DFX/` 时则使用它 |
| 插件的源文件 | `<Plugin>/DreamSource/FX`，否则 `<Plugin>/DFX` |
| 模块索引 | `<source directory>/.dreamfx/index.db`；当数据库缺失或其中没有模块时使用旧的 `.dfx-index.json` |
| 编辑器的最近诊断 | `Intermediate/DreamSource/fx.db`；来自旧版插件的旧 `Saved/DreamFX/Bridge/diagnostics.json` |
| [桥接](editor-integration.md#the-bridge) | 当编辑器已在那里写入 `status.json` 时为 `Intermediate/DreamSource/FX/Bridge/`，否则为 `Saved/DreamFX/Bridge/` |

命令 **DreamFX: Migrate to DreamSource**（`dreamfx.migrateToDreamSource`）会以编辑器的[迁移按钮](../getting-started/project-layout.md#the-migration-notice)相同的方式移动 `DFX/`。当编辑器打开着该项目时它会拒绝执行，并保留旧索引文件，由插件在下一次 `dfx index` 时导入。

<a id="the-module-index"></a>

## 模块索引

```bash
pwsh -File Plugins/DreamFX/.skill/dfx.ps1 index
```

在项目的源目录中写入 `.dreamfx/index.db` —— `DreamSource/FX/.dreamfx/index.db`，或者当项目仍使用 `DFX/` 时为 `DFX/.dreamfx/index.db`：搜索路径暴露的每一个模块和动态输入，以及其声明的栈、分类、描述和**输入签名**。编辑器扩展读取它用于补全和悬停 —— 它无法询问引擎，因为每一次 `dfx` 调用都会启动引擎，而在有人打字时发生的任何事都不能花费数十秒。

这两部分的成本差异很大：

| 部分 | 成本 | 来源 |
| --- | --- | --- |
| 栈和元数据 | 免费 | 资产的 usage 位掩码 —— 与引擎自带堆栈 UI 过滤所用的列表相同 |
| 输入签名 | 昂贵 | **探测得出**，因为资产级 schema 完全忽略了内联编辑条件和静态开关 |

本机实测：571 个模块，不探测 2.9 秒，带探测 8.1 秒。一个不含枚举形输入的补全列表比没有补全更糟，因此这个成本值得付出。

| 标志 | |
| --- | --- |
| `-Out <path>` | 在那里写入 JSON 文件而不是数据库，并在其旁边放置 `.inflight` / `.quarantine` 文件 |
| `-NoInputs` | 跳过探测。速度快，足以回答“存在什么” |
| `-Retry` | 清除隔离名单并重试每一个模块 —— 用于引擎升级之后 |

编辑器的[桥接](editor-integration.md#the-bridge)操作 `refreshIndex` 会从运行中的编辑器写入同一个数据库，但不探测输入：探测可能使编辑器崩溃，因此这一半仍是 `dfx index` 的工作。

> **警告：**
>
> **某些模块图无法遍历。** `/Niagara/Modules/Masks/ConeMask` 会使引擎自身的遍历无界递归，而栈溢出会结束进程。因此遍历是可续的：即将被探测的模块会先被记录，而下一次运行开始时仍被记录的模块会被隔离。`dfx.ps1` 会重复运行直到遍历完成。被隔离的模块会保留其名称、路径和栈；只缺少其输入 —— **并且它会说明这一点。**

索引会记录引擎路径和已启用插件列表，因为正是这些会让它失效：不同的引擎意味着不同的模块集，而启用一个内容插件会增加一整族。目前还没有任何机制比较它们 —— 那需要一个实时编辑器来比对 —— 因此重建是一条命令，而不是靠猜测。

<a id="what-is-in-indexdb"></a>

### `index.db` 中包含什么

一个 SQLite 数据库，使用 `synchronous=FULL` 写入，以便在可能终止进程的探测之前，正在探测的模块记录已经落盘。

| 表 | 内容 |
| :-- | :-- |
| `meta(key, value)` | `schema`（`1`）、`producer`（`DreamFX@<version>`）、`revision`、`modules_revision`、`modules_updated_utc`，以及 JSON 文件原有的头部：`version`、`generated_utc`、`project`、`inputs_probed`、`engine`、`plugins`、`search_paths` |
| `modules(ord, path, name, kind, json)` | 每行一个模块（`kind = 'module'`）或动态输入（`'dynamicInput'`），按 JSON 数组的顺序排列；`json` 就是该数组项 |
| `probe_journal` | 至多一行：当前正在探测的模块 |
| `quarantine(package, quarantined_utc)` | 探测导致运行结束的模块 |

一次完成的运行会在一个事务中替换 `modules` 和头部；隔离记录则保留。

**数据库永远不会被丢弃。** 每一条隔离记录都是以一次引擎崩溃为代价的。当其 `schema` 不是此构建所写入的那个时，`dfx index` 会拒绝打开它，并要求你更新 DreamFX 插件；该文件保持原样。

**旧文件会被导入。** 仍保留着 `.dfx-index.json`、`.dfx-index.json.inflight` 或 `.dfx-index.json.quarantine`（来自 DreamSource 布局之前）的源目录，会在下一次 `dfx index`（或 `refreshIndex`，或编辑器的[迁移](../getting-started/project-layout.md#the-migration-notice)）时将它们读入 `index.db`，然后删除。隔离记录和任何处于进行中的内容总会被合并进来；模块仅在数据库尚无模块时才合并。

<a id="committing-it"></a>

## 提交

不要提交 `.dreamfx/`：`index.db` 带有本机的引擎路径。该文件夹中有一个针对 `*` 的 `.gitignore`，因此 git 会自动忽略它。参见[布局与命名](../getting-started/project-layout.md#what-belongs-in-version-control)。
