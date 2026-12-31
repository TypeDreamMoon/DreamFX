---
title: 引擎与 Niagara 能力报告
description: 在不接触任何资产的情况下，检查选定的 DreamFX 后端、Niagara 反射结构、已挂载内容与图形上下文。
---

<a id="read-the-running-editor"></a>

## 读取运行中的编辑器

将 `{"action":"capabilities"}` 发送到原生操作处理程序。该操作不需要资产路径。请在游戏线程上调用它，且不要处于保存或垃圾回收期间。它会查找已注册类型，并调用与模块生成相同的图后端选择器。反射选择器会在瞬态包中构造临时图和节点，以检查动态添加引脚。它不会生成资产、加载用户包、打开编辑器或保存任何内容。

成功响应表示清单已运行。请分别读取这些版本 1 字段。

| 字段 | 证据 |
| --- | --- |
| `capabilityVersion`, `engineVersion`, `changelist`, `installedEngine`, `project`, `pluginVersion` | 运行进程与 DreamFX 描述符。源码引擎可能报告变更列表为零。请单独记录所测试的 Git 提交。 |
| `backend.edit` | 编译后的适配器路径，`external` 或 `compat`。`externalClassRegistered` 是对引擎类的单独运行时查找。 |
| `backend.callShapes` | 所选 API 接受的 C++ 调用表达式，包括默认参数。探测不会调用任何修改器。`fastEditCompiled` 是整个可选批量 API 的构建决策。 |
| `backend.graph` | `direct`、`reflection` 或 `degraded`。对于降级后端，检查 `graphReason`。即使设置了 `directGraphCompiled`，使用 `-DreamFXForceReflectionBackend` 启动的进程仍可使用反射。 |
| `reflection` | 针对系统、图、事件、Stateless 发射器、参数集合和数据通道的命名字段检查。每项显示所有者路径、字段、预期类型和实际类型，以及状态。 |
| `enabledPlugins`, `contentPlugins` | 排序后的已启用名称。内容条目单独记录描述符版本、挂载点以及该挂载是否已注册。仅凭插件已启用无法确定所引用的资产存在。 |
| `platform`, `commandlet`, `rhi`, `gpu`, `nullRhi`, `renderContext` | 实际进程环境。图形上下文仅表示渲染先决条件。Null RHI 或缺少 RHI 无法满足这些条件。 |
| `validation` | 每个阶段都从 `notRun` 开始。编辑、冷重建、编译、GPU 着色器映射、渲染、自动化、打包和目标运行时使用各自的运行结果。 |

字段可以是 `match`、`ownerUnavailable`、`fieldMissing` 或 `shapeMismatch`。不可用的所有者可能属于尚未注册其类型的模块。匹配会检查反射结构，包括容器元素类型。无论是匹配还是 `editFlag` 都不授予编辑权限。请保留常规审查和 [重建保护](build-safety.md) 不变。

在测试宿主中运行 `DreamFX.Native.Capabilities`，以检查拒绝与恢复、包状态、所选后端、插件数量、关键字段结构和验证标签。请在两个 [引擎后端](../generation/engines.md) 上以及用于捕获的实际图形宿主上重复执行。

<a id="inspect-local-engine-installations-offline"></a>

## 离线检查本地引擎安装

在 DreamFX 检出目录中，使用一个或多个显式安装根目录运行 Python 3 标准库工具。安装目录及其 `Engine` 目录都是有效输入。使用 `--dumpbin` 并提供受信任 MSVC 可执行文件的绝对路径，还可检查 Win64 NiagaraEditor DLL 导出。仅进行源码和模块清单检查时，省略该选项。

```powershell
python -B Tools/Inspect-DreamFXEngines.py '<UE5.8>' '<SourceEngine>' '<UE5.9>' --dumpbin '<MSVC>/bin/Hostx64/x64/dumpbin.exe'
python -B Tests/Tools/test_engine_inventory.py
```

该命令按输入顺序向标准输出打印一个 JSON 文档。它读取本地文件，不会启动 Unreal、构建宿主或更改引擎。可用时，`pluginCheckout` 表示此检出目录的 Git HEAD。它无法确定现有 DLL 由哪个修订版本生成，也无法确定是否存在本地编辑。请保留所测试的确切检出目录的构建和测试日志。根标签是目录名称。请使用输入顺序区分两个同名的根目录。

* `layout: present` 表示找到了所检查的文件和 Win64 模块元数据。该工具从 `Build.version` 读取版本号，检查选定的 Niagara 和编辑器依赖项，并比较引擎与 Niagara 的 `UnrealEditor.modules` ID。仅凭缺少安装标记无法确定完整的源码构建。
* `source` 报告声明模式，包括私有 MapGet 和 MapSet 节点以及新旧 Data Channel 资产头文件。内部 Stateless 头文件仅是一个位置。编译器条件、模块可见性和构建覆盖需要实际构建。
* `editorExports` 报告选定的修饰函数名和重载标记。没有 `--dumpbin` 时，它保持为 `notRun`。检查失败会报告为 `unavailable`。匹配的导出仍需要正确的导入库、ABI 和链接测试。
* 退出码 0 表示每个请求的布局都满足检查。退出码 1 保留所有行，并在 `issues` 下标识不完整的布局或失败的检查。无效参数返回 2。每个离线行都会让 `validation` 保持为 `notRun`。

<a id="local-layout-observations"></a>

### 本地布局观察

以下为包含 Win64 导出检查的离线观察。版本范围即清单范围。没有任何一行计入自动化或发布覆盖范围。

| 根目录或记录的版本 | 布局发现 |
| --- | --- |
| 5.3 和 5.4 目录标签 | 缺少版本文件、编辑器和所需源码。版本未确认。 |
| 5.5.4 | 缺少 DataHierarchyEditor 规则、头文件和模块。仅靠外部编辑回退无法提供这些内容。 |
| 5.6.1 和 5.7.4 | 兼容性候选。Data Channel 资产声明在这些安装之间从 NiagaraDataChannelPublic.h 移至 NiagaraDataChannelAsset.h。 |
| 5.8.4 已安装 | 存在基本外部编辑导出。缺少可选的直接 HLSL 和批量导出。 |
| 5.8.4 源码 | 存在基本导出和批量导出、直接图声明以及选定的直接图导出。 |
| 5.9.0 已安装 | 存在基本外部编辑导出。缺少可选的直接 HLSL 和批量导出。 |

有关各版本的单独编辑器探测和限制，请参见 [引擎检查](../generation/engines.md)。即使该安装也成功运行了编辑器测试，清单仍是一条离线记录。

对于每个构建，记录插件提交和本地更改、示例版本、运行时报告、已执行案例数量、失败和跳过及其原因，以及匹配的日志和帧。请将安装检查、链接成功、编辑、渲染和目标设备结果分开记录。
