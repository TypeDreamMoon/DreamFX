<a id="review-a-batch-of-niagara-support-assets"></a>

# 审查一批 Niagara 支持资产

使用 `previewAssetBatch` 规划一组新的[支持资产](native-support.md)。`assets` 中的每一行拥有一个明确且未使用的 `/Game/` 包。实例可以引用稍后声明的集合，或引用批处理之外的已保存集合。将现有父级排除在 `assets` 之外，并仅在 `parent` 中提供其长包名。

```json
{
  "action": "previewAssetBatch",
  "assets": [
    {
      "asset": "/Game/FX/NPCI_Wind",
      "declaration": {
        "kind": "instance",
        "parent": "/Game/FX/NPC_Weather",
        "overrides": [{"name": "Power", "type": "float", "value": 4}]
      }
    },
    {
      "asset": "/Game/FX/NPC_Weather",
      "declaration": {
        "kind": "collection",
        "namespace": "Weather",
        "parameters": [
          {"name": "Power", "type": "float", "value": 4},
          {"name": "Enabled", "type": "bool", "value": true}
        ]
      }
    },
    {
      "asset": "/Game/FX/NET_Wind",
      "dependsOn": ["/Game/FX/NPCI_Wind"],
      "declaration": {
        "kind": "effectType",
        "settings": [{"qualityMask": -1, "maxDistance": 800}]
      }
    }
  ]
}
```

<a id="read-the-preview"></a>

## 查看预览

- `order` 给出计划顺序。此示例将集合放在最前，然后是实例，最后是效果类型。声明的 `parent` 提供原生依赖。可选的 `dependsOn` 条目在批处理目标之间施加额外排序，不会创建任何 Niagara 引用。
- `packages` 遵循**输入顺序**。检查每个规范化后的 `after` 及其 `status`。基于未来父级的实例具有 `after.parentFacts.pending` 和完整的 `effective` 值投影。Power 的覆盖项即便与默认值一致，也保持显式。
- `preflightPassed` 和一个 `reviewId` 表明所有目标均已检查。循环会通过闭合边报告其包路径。无效行标记为 `failed`，依赖它们的行标记为 `blocked`，其他未检查的行标记为 `skipped`。预检失败中的 `ready` 行仍保持未写入。

请求可以包含 1–256 个新的效果类型、集合和实例。目标标识和集合命名空间必须唯一。未保存的命名空间更改会在整个批处理中同时保留持久化名称和待定名称。依赖项的拼写必须与包路径完全一致。预览使用声明来表示未来父级，并为已保存的外部父级生成指纹。它绝不会分配目标包。预览令牌涵盖项目、顺序、路径、依赖项、有效值和原生声明。

<a id="commit-the-reviewed-batch"></a>

## 提交已审查的批处理

审查完整个结果后，发送同一请求，将 `action` 设置为 `createAssetBatch`，并在顶层添加返回的 `reviewId`。每台主机使用一个写入器。创建操作会在首次保存前重复整个预检。更改输入或父级事实会使审查失效，即使编辑影响的是被覆盖的父级默认值。

对于每个包，服务会检查先前已提交的先决条件，再次运行单资产预览，并将其完整结果与审查过的值进行比较。新父级会用已保存包的精确哈希替换待定依赖项。只有匹配的预览才能通过常规支持资产创建服务继续。保存后，服务会验证文件是否存在，记录其指纹，并回读内存中的资产。对于冷重新加载验证，请在全新进程中执行 `readSupport`，然后再将结果用于生产。

<a id="failure-and-recovery"></a>

## 失败与恢复

失败时保留返回的报告。`savedCount` 统计已完成的保存数，包括随后验证失败的包。`stoppedAt` 标识执行期间的第一个失败。`packages` 保留原始审查快照，包括任何 `pending` 标记。每一行记录 `status`、`saved`、`allocated`，并在可用时记录 `fileHash`、`boundParentHash` 和 `error`。

保存或验证失败会停止所有后续包。较早的保存保持不变，后续条目保持为 `skipped`。继续之前，检查任何设置了 `allocated` 或 `saved` 的失败目标。不要重放原始请求。保留已完成的工作和尚未完成的编辑，然后仅预览剩余的未占用目标。移除指向已完成目标的仅用于排序的边。保留实例的原生 `parent` 路径，它现在是已保存的外部依赖项。在创建任何其他内容之前，先审查新计划。

在隔离的主机中运行 `DreamFX.Native.AssetBatch` 自动化组。

- `Preview` 检查共享依赖项、循环、重复项和预期值，而不分配包。
- `Create` 观察原生保存事件，以检查排序和绑定的父级哈希、过期审查拒绝以及重放拒绝。它会卸载三个夹具并首先读取实例，以验证 Niagara 能解析其已保存的集合引用。
- `NamespaceReservations` 检查未保存的集合重命名会在写入任何包之前阻止这两个名称，然后放弃该编辑并使用已释放的名称重试。
- `StopAndRecover` 在包保存回调中编辑外部夹具父级。它检查部分成功、保留的脏数据、跳过的包以及另行审查的恢复过程。
