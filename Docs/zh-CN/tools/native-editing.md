---
title: 原生 Niagara 检查与编辑
description: 选择变更的归属方，检查活动堆栈，审核一次编辑并验证其效果。
---

<a id="native-niagara-inspection-and-editing"></a>

# 原生 Niagara 检查与编辑

[三个实践练习](../getting-started/native-walkthrough.md)涵盖共享源、由美术师负责的效果以及一次有意触发的 GPU 故障。

从 [工作台](workbench-review.md) 中的 **审核** 开始，或使用 [编辑器 Bridge](native-bridge.md)。实时编辑器是唯一可以检查未保存的资产编辑、复用草稿修订或操作当前撤销历史的地方。对于已关闭的项目，请使用 [离线 JSON 驱动](native-driver.md)。

<a id="choose-the-owner"></a>

## 选择归属方

| 当前打开的内容 | 首先读取 | 变更应落在哪里 |
| --- | --- | --- |
| 由 DreamFX 源构建的系统 | `outline` 配合 `source` | 一个[经审核的源字面量](source-scopes.md)。单独构建相同的经审核源。 |
| 带有未保存更改的源缓冲区 | 包含完整的 `buffer` 及其客户端 `bufferRevision` | 在所属客户端中应用提议的替换内容。 |
| 在 Niagara 中创建的系统 | `outline` 配合 `asset` | 默认使用[临时副本](native-scopes.md)。只有受支持的 Gravity 输入具有显式的实时事务和单独的选定保存。 |
| 共享发射器或父源 | 检查声明及其使用方 | 在目标使用方中创建本地覆盖。 |
| 私有脚本 | 先 `graphOutline`，再 `readGraph` | 将[已检查的目录](scratch-graphs.md)还原到新目标。未知脚本状态会作为缺口保持可见。 |
| 轻量级发射器 | `stateless` 配合 `operation: "inspect"` | 对受支持的样本使用[独立的 Stateless 操作](stateless.md)。普通源构建会拒绝混合目标。 |

每个请求只使用一个目标字段。按照响应中的 `nextOffset` 继续，不要猜测数组位置。默认的 outline 限制为 16,384 个 UTF-8 字节，包括 CLI、Bridge 以及最终 DreamMCP 轮询上的 JSON 响应信封。完整读取可以更大。修订涵盖整个作用域。在发生冲突、引擎重启或出现新缓冲区版本后，丢弃先前的提议。

<a id="read-the-actual-inputs"></a>

## 读取实际输入

使用 outline 返回的精确地址。此示例读取示例源上某个模块的类型、可见性、静态开关和可用枚举选项。

```json
{"action":"schema","source":"NS_CheatSheetSparks.dfs","scope":"/emitter/Sparks/stack/EmitterUpdate/module/EmitterState"}
```

源路径会在内存中构建一个临时系统。资产路径查询实时堆栈的私有副本。两者都不会使用可能过时的模块索引。不可用的脚本、无效别名或不受支持的事件或阶段地址会返回原因。对这些声明使用 `readScope`。`canPreviewEdit` 表示待审核的候选项。组装瞬态系统时，DreamFX 会隔离 Niagara 的撤销记录，并在等待编译前将其丢弃。活动事务会通过 [DFX5097](../diagnostics/DFX5xxx.md#dfx5097) 阻止此操作。请先完成该编辑，然后再试。只有成功的 `previewEdit` 才能提供审核 ID。最终应用操作会再次检查该 ID、所选项、归属关系和修订。

对系统的源设置使用 `scope: "/"`，对其资产设置使用 `scope: "system/settings"`。完整的[设置清单](../language/settings-registry.md)也可以直接使用 `{"action":"settingsSchema","scope":"all"}` 读取。

对于系统或发射器，带作用域的 `schema` 会为每个字段添加一个 `valueState`。`source` 或 `buffer` 值包含确切的声明文本，以及其文件、行和 `valueScope`。`asset` 值携带实时快照的 Unreal 文本，包括存在时的非活动设置。这些字符串使用不同的格式。`undeclared`、`ambiguous` 和 `unavailable` 不携带值。对于不可用的嵌套成员，请使用 `readScope` 检查其完整的父记录。注册表的导出和生成方向不会授权实时设置编辑。

<a id="verify-the-result"></a>

## 验证结果

- 在副本上[编译并检查帧](native-observation.md)。使用[严格 GPU 验证](gpu-validation.md)检查实际的着色器映射。
- [导出审核镜像](review-mirror.md)，以便在版本控制中比较原生更改。它绝不会用作构建输入。
- 保存前检查[包修订](package-revisions.md)，并在出现问题时保留[恢复证据](recovery.md)。
- 分别检查[引擎能力](capabilities.md)和[样本证据](native-baseline.md)。字段可用并不能证明其运行时行为。

<a id="create-shared-assets"></a>

## 创建共享资产

[独立发射器和函数](standalone-assets.md)使用显式的新目标。普通的 `.dfe` 组合保持其现有行为。[效果类型、集合和实例](native-support.md)也可以使用[经审核的批次](native-asset-batch.md)创建。使用 [Data Channel 操作](data-channels.md)检查字段契约，创建写入器和读取器对，然后发送实际的类型化负载。失败的多包操作会列出其已完成的包。在请求新的审核之前解决该故障。

<a id="disable-or-roll-back"></a>

## 禁用或回滚

在不需要时，让[本地 HTTP 端点](dreammcp.md)和自动镜像路径保持禁用。要停止活动端点，请在不带显式启用标志的情况下重启编辑器。源构建仍使用[丢失审核](build-safety.md)。将原始源文件、已批准的快照和已保存的资产备份放在一起。在检出较早的插件版本之前，保留它无法解释的任何新事件组和平台记录。在单独的干净主机上重新构建旧的编辑器模块，并在覆盖保存到共享目标之前在那里比较恢复后的输入。
