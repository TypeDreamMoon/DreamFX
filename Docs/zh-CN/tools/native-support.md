<a id="native-niagara-support-assets"></a>

# 原生 Niagara 支持资产

在编辑器的原生操作接口中，为每个资产使用一条显式 JSON 请求。这些操作会创建独立的 Niagara 资产。它们不会接管现有包、修改系统的源，也不会授予重建受管资产的权限。

<a id="effect-types"></a>

## 效果类型

先预览一个显式的长包名。

```json
{
  "action": "previewSupport",
  "asset": "/Game/FX/NET_Impacts",
  "declaration": {
    "kind": "effectType",
    "frequency": "High",
    "reaction": "DeactivateImmediate",
    "allowLocalPlayers": false,
    "settings": [
      {"qualityMask": 1, "maxDistance": 800, "maxInstances": 40},
      {"qualityMask": 2, "maxDistance": 1400, "maxSystemInstances": 20, "maxGlobalBudgetUsage": 1.2}
    ]
  }
}
```

查看 `before`、`after`、`changed` 和 `canCreate`。空目标具有 null `before`。要保存，请提交相同的请求，将 `action` 改为 `createSupport`，并将返回的 `reviewId` 放在顶层。评审发生变化或包已被占用都会阻止创建。已占用的受支持资产仍可进行比较。比较涵盖声明的字段。在解释相等性之前检查 `gaps`。

使用 `{"action":"readSupport","asset":"/Game/FX/NET_Impacts"}` 读取当前对象，包括未保存状态。检查 `dirty`、`declaration` 和 `gaps`。非默认的不受支持字段（如自定义显著性处理程序、验证规则、发射器设置、可见性或预算曲线）会报告为缺口。切勿将带有缺口的投影视为完整备份。

- `frequency` 默认为 `SpawnOnly`。其他选项为 `Low`、`Medium`、`High` 和 `Continuous`。`reaction` 默认为 `DeactivateImmediate`。其他选项为 `Deactivate`、`DeactivateResume`、`DeactivateImmediateResume` 和 `PauseResume`。`allowLocalPlayers` 默认为 false。
- 提供 1–32 个设置行。每行必须至少启用一项限制。距离使用厘米。实例计数为正整数。全局预算使用量为引擎 FX 预算的正分数。省略某项限制会禁用该项检查。
- `qualityMask` 使用 Niagara 质量位，从位 0 开始。使用 -1 表示所有级别。该示例使所有其他级别保持未匹配。每行可以选择性地接受 `"profiles":[{"name":"Windows","setMask":1,"enabledMask":0}]`，以在 Windows 配置文件的质量 0 下禁用该行。`setMask` 中的位会覆盖基础选择，启用的位必须是基础选择的子集。使用已安装的设备配置文件。Niagara 检测到的重叠规则会被拒绝。

<a id="parameter-collections"></a>

## 参数集合

在任何实例或使用方之前创建该集合。命名空间独立于包名。

```json
{
  "action": "previewSupport",
  "asset": "/Game/FX/NPC_Weather",
  "declaration": {
    "kind": "collection",
    "namespace": "Weather",
    "parameters": [
      {"name": "Wind", "type": "vec3", "value": [10, 0, -3]},
      {"name": "Power", "type": "float", "value": 2.5}
    ]
  }
}
```

使用最长 128 个字符的短标识符，只能包含字母、数字和下划线。首字符不能为数字。名称遵循 Niagara 的不区分大小写标识规则。生成的原生名称为 `NPC.Weather.Wind` 和 `NPC.Weather.Power`。已被另一个集合占用的命名空间会阻止创建。预检会分别检查已保存的注册表标签和实时集合。如果保存为 `Weather` 的集合对 `Wind` 有未保存的更改，则两个名称都保持保留状态。放弃该编辑会释放 `Wind`，并使 `Weather` 保持受保护。

支持的类型有 `bool`、有符号 32 位 `int`、`float`、`vec2`、`vec3`、`vec4`、`color`（线性 RGBA）和 `quat`（XYZW）。使用 JSON 布尔值、数字和固定长度数组。预览以原生浮点精度显示值。材质驱动的集合、不支持的类型和无效名称存在读取缺口。新集合必须至少有一个参数。

运行 `DreamFX.Native.Support.Collection` 以检查命名空间冲突、无效元组、全部八种原生类型、冷重载以及 Niagara 世界集合使用方。`DreamFX.Native.Support.NamespaceReservations` 检查未保存的重命名和放弃操作。

<a id="parameter-collection-instances"></a>

## 参数集合实例

使用已保存集合的精确包名指向该集合。

```json
{
  "action": "previewSupport",
  "asset": "/Game/FX/NPCI_Weather",
  "declaration": {
    "kind": "instance",
    "parent": "/Game/FX/NPC_Weather",
    "overrides": [
      {"name": "Power", "type": "float", "value": 2.5}
    ]
  }
}
```

上面的显式 2.5 故意与其父级默认值相等。之后对父级的更改仍会让此实例保持在 2.5，而 Wind 会继承未来的父级默认值。检查每个值的 `effective` 及其 `overridden` 标志。要重置某个值，请在**新**实例的声明中省略其行。空的 `overrides` 数组会继承每个参数。现有实例始终保持不变。

预览包含 `parentFacts`，其中有完整的父级声明和已保存文件的指纹。请先解决缺失、脏、不兼容或过期的父级。对父级的编辑会使先前的评审失效，即使新的默认值不会更改显式覆盖。如果有任何创建失败，请停止。保存每个包后，在继续处理使用方之前，请在一个新进程中再次读取该包。此 API 不运行多资产事务。

运行 `DreamFX.Native.Support.Instance` 以检查缺失、循环、不兼容、脏和过期的依赖项、相同值覆盖、重置以及跨两次重载的继承。该测试会更改隔离夹具的父级，演练组件覆盖，并检查绑定的 Niagara 参数存储收到的值。

<a id="safety-and-verification"></a>

## 安全与验证

需要 UE 5.8 或更高版本。创建目标是项目内容中 `/Game/` 下的新包。每个主机使用一个写入器。评审指纹会在 commandlet 进程之间绑定项目、目标和规范化声明。创建会在保存前将构造的对象与评审进行核对。只有非空包成功保存时才会报告 `saved: true`。出现 `allocated: true` 的失败可能会留下新的内存中对象或不完整文件。停止依赖工作，并在编辑器中检查那个确切的包。保留所有用户编辑。为重试选择新路径。任何源、溯源戳记、先前的包或备份都不会被替换。

在隔离的测试主机中运行 `DreamFX.Native.Support.EffectType`。它会检查无效声明、过期评审、已占用目标、干净读取、保存/卸载/重载、实例限制、预算，以及两个共享重载后效果类型的瞬态系统。测试夹具仅启用活动配置文件和活动质量。其基础质量掩码为 0，因此丢失设备覆盖会改变结果。在 500 cm 的限制下，分别在 499、500 和 501 cm 处检查 Niagara 的剔除前决策。这会演练原生可伸缩性，而无需渲染帧。
