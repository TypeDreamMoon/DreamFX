<a id="native-lightweight-emitters"></a>

# 原生轻量级发射器

编辑器操作 `stateless` 按系统顺序读取原生发射器句柄。该操作在编辑器游戏线程上运行。对于轻量级发射器，普通的 DreamFXLang 导出仍报告 [DFX8017](../diagnostics/DFX8xxx.md#dfx8017)。检查系统绝不会采纳它，也不会更改其源。

```json
{"action":"stateless","operation":"schema"}
```

响应给出正在运行的引擎版本、可用的反射字段类型，以及单独的 `inspect`、`create` 和 `canReplace` 能力。缺失的原生类型不会出现在 `types` 中。`defaultTemplateModules` 按执行顺序列出已安装的 Niagara 默认模板中的类。`recognizedTemplate` 要求按该顺序包含 initializer、velocity 和 solver，且不能有缺失、重复或第三方的模块类。仅识别模块列表本身并不能在其它引擎版本上启用创建。

```json
{"action":"stateless","operation":"inspect","asset":"/Game/FX/NS_Sparks.NS_Sparks"}
```

请使用精确的对象路径。读取器会报告包的脏标志以及每个句柄的 `name`、`id`、`mode` 和 `enabled` 状态。轻量级行还会补充模板、边界、种子、功能掩码、发射器状态、平台、可扩展性覆盖、有序生成记录、模块和渲染器。条目会保留已禁用的设置。字段带有原生类型和检查文本，分布结构另有 `mode`。文本仅供审阅。缺失或格式错误的原生成员会列在该行的 `gaps` 中。仅凭一次成功读取并不能确定某个源可以重建系统，也不能确定它能渲染。

运行 `DreamFX.Native.Stateless.Discovery` 以检查模式发现和缺失目标防护。

<a id="build-a-mixed-spark-system"></a>

## 构建混合火花系统

UE 5.8 的外部编辑后端提供了 `schema.example`，这是针对一个名为 Core 的标准 CPU 发射器和一个名为 Sparks 的轻量级精灵发射器的完整参数集。将返回的对象用作 `spec`。将 `operation` 设为 `validate` 可构建并编译一个临时系统。将其设为 `create` 并提供新的包名，可持久化一个经过验证的副本。例如，

```json
{
  "action": "stateless",
  "operation": "create",
  "target": "/Game/DreamFXStateless/NS_S08",
  "spec": {
    "duration": {"mode":"UniformConstant", "values":[1.5]},
    "rate": {"mode":"UniformRange", "values":[12,20]},
    "burst": {"mode":"UniformConstant", "values":[8]},
    "lifetime": {"mode":"UniformRange", "values":[0.35,0.7]},
    "size": {"mode":"UniformRange", "values":[2,5]},
    "velocity": {"mode":"NonUniformRange", "values":[-65,-65,40,65,65,120]},
    "color": {"mode":"NonUniformConstant", "values":[1,0.5,0.125,1]},
    "burstTime": 0.125,
    "qualityMask": -1,
    "rateEnabled": true,
    "burstEnabled": true,
    "velocityEnabled": true,
    "statelessFirst": false
  }
}
```

对标量字段使用 `UniformConstant` 或 `UniformRange`。大小和线性 RGBA 颜色也接受 `NonUniformConstant` 和 `NonUniformRange`，以使用独立分量。速度要求使用其中一种非均匀模式。范围会先列出所有最小值，再列出所有最大值。此示例使用以下限制。

| 字段 | 单位与范围 |
| --- | --- |
| duration | 每个循环 0.1–60 秒 |
| rate | 每秒 0.1–512 个粒子 |
| burst | 1–512 个粒子，整数 |
| lifetime | 0.01–5 秒 |
| size | 0.01–100 cm |
| velocity | −500 至 500 cm/s |
| color | 每个分量 0–16 |

爆发时间从循环开始度量，且必须早于最短循环的结束。至少必须启用一个生成器。质量掩码接受 −1 或正的带符号 32 位掩码。`statelessFirst` 决定两个句柄的顺序。Niagara 的默认模板固定了模块顺序。精灵使用 Niagara 的 DefaultSpriteMaterial。返回的 `asset` 路径在重新加载后适用于 `inspect`。编译检查覆盖系统和标准 VM 脚本。渲染和帧比较需在图形主机上单独进行。

创建仅限新的 `/Game/DreamFXStateless/NS_<name>` 包。已加载或已保存的目标会阻止该操作。请使用新名称尝试另一个完整规范。这些包没有源所有权戳。不支持源更改或逐模块编辑。其他模板、任意参数绑定、表达式、其他曲线形状以及未验证的引擎版本仍为只读。缺少引擎能力时会以 `DFX8017` 拒绝创建。运行 `DreamFX.Native.Stateless.Validation` 以测试拒绝和恢复。

`DreamFX.Native.Stateless.MixedReload` 使用唯一的测试包，首先请求 Sparks，禁用 Rate 并选择质量掩码 31。它在卸载、垃圾回收和重新加载的前后检查原生运行时值。它检查内存中的冲突和磁盘上的冲突都不会允许第二次写入。该测试会移除自己生成且未更改的文件。渲染、硬件执行和视觉等价性需要单独的图形测试。

<a id="more-initial-colors"></a>

## 更多初始颜色

`schema.distributionModes` 列出每个火花字段允许的模式。对于渐变，只需将 `color` 对象替换为以下值。

```json
{"mode":"ColorGradient","values":[1,0,0,1, 0,0.75,0,1, 0,0,1,1]}
```

提供两到八个线性 RGBA 色标，在 [0, 1] 上均匀分布。Niagara 在生成时从该渐变中随机采样初始颜色。对于用户参数，使用 `{"mode":"Binding","parameter":"User.SparkTint"}`。这会声明一个默认为 (1, 0.5, 0.125, 1) 的系统局部颜色，并将初始化器绑定到它。其他名称会被拒绝。MixedReload 会运行单独的 Constant、Gradient 和 Binding 用例。

在可渲染的 RHI 上，相同的重新加载用例还会在私有预览世界中运行系统。测试会在 0.25 s（八个轻量级粒子和三个标准粒子）和 1 s（没有轻量级粒子）时采样 Niagara 的发射器计数器。NullRHI 会记录未运行播放。这些计数器无法确定视觉等价性。要比较捕获结果，请根据同一规范创建两个新包，并使用现有的控制重放工作流。

```powershell
& $dfx preview /Game/DreamFXStateless/NS_Candidate -ReferenceAsset /Game/DreamFXStateless/NS_Original -Seed 42 -Frames 48 -Step 0.025
```

<a id="review-and-copy-a-complete-emitter"></a>

## 审阅并复制完整发射器

使用此版本创建的新混合示例会将火花配方及其原生状态的基线存储在编辑器包元数据中。这与 DreamFXLang 源所有权无关。请从已保存且干净的示例和新的目标开始。

```json
{
  "action": "stateless",
  "operation": "previewCopy",
  "asset": "/Game/DreamFXStateless/NS_S08.NS_S08",
  "target": "/Game/DreamFXStateless/NS_S08_Copy"
}
```

省略 `spec` 会请求不做更改的副本。响应包含完整的火花 `spec`、带有旧值和新值的 `changes` 列表、`sourceRevision`、`review` 标识符以及临时候选项的发射器行。预览会编译一个私有示例，绝不会创建目标包。这些行描述的是全新的句柄。其 ID 在创建时会改变。

要更改某个值或交换发射器顺序，请将完整的 `spec` 附加到同一预览请求。例如，将 `burst` 改为 `{"mode":"UniformRange","values":[9,15]}`，并将 `statelessFirst` 改为 `true`。审阅这两处更改。将 `operation` 设为 `copy` 重复该请求，并添加来自该预览的 `review`。保存前，该操作会再次验证源包片段、观察到的原生状态、目标以及完整的拟定配方。它会在新包中根据配方重建示例。只有 Sparks 和两个句柄的顺序可配置。色调绑定还会声明其系统参数。

过期的评审、native 或 graph 状态发生变化、缺少元数据、未知分布或目标冲突都会阻止复制。先前的样本和第三方系统仍可检查。编辑器绝不会替换原始对象、采用源，或将轻量级模块视为普通堆栈条目。运行 `DreamFX.Native.Stateless.ReviewedCopy`，以检查卸载后、出现过期提议、脏源以及存在未声明更改时的未更改和已修改副本。
