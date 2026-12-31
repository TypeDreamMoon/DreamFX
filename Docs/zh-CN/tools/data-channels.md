<a id="niagara-data-channels"></a>

# Niagara 数据通道

原生编辑器服务在游戏线程上接受 JSON 请求。该服务与 DreamFXLang 构建相互独立。通道声明归属于其调用方，不会接管系统、更改其来源，也不会授予覆盖资产的权限。

<a id="check-a-schema"></a>

## 检查架构

发送 `{"action":"channelSchema"}` 以检查编译后的 API、Niagara 启用开关和反射属性布局。当通道头文件不可用时，能力查询会返回 `available: false` 和一个原因。其他操作会失败。该实现面向 UE 5.8。

使用 `{"action":"channelRead","asset":"/Game/FX/NDC_Hit"}` 检查已挂载的包。仅使用包名。服务会在资产已加载时读取当前加载的资产，并拒绝缺失、被重定向和类型错误的目标。它会报告原生类、有序字段、原生类型路径、变量版本与通道版本、上一帧保留、tick 顺序、布局有效性和脏状态。不支持的通道变体和字段会出现在 `gaps` 中。读取这些事实并不会使自定义设置或通道子类变为可写。

<a id="preview-one-new-global-channel"></a>

## 预览一个新的 Global 通道

```json
{
  "action": "channelPreview",
  "target": "/Game/FX/NDC_Hit",
  "channelType": "Global",
  "fields": [
    {"name":"HitId","type":"int"},
    {"name":"Strength","type":"float"},
    {"name":"Active","type":"bool"},
    {"name":"Origin","type":"position"},
    {"name":"Velocity","type":"vector"}
  ]
}
```

使用 1 到 64 个字段。每个字段只有一个名称和一个类型。名称为最多 128 个字符的 ASCII 标识符，作为 Unreal 名称时唯一，且排除 `None`。资产名称遵循相同规则。只有 `/Game/` 下的新包才符合条件。已加载、已注册或已存在的包会阻止预览。响应会回显有序声明，其中包含根据项目、包和带类型字段派生出的 `previewId`。不会创建任何包。

运行 `DreamFX.Native.Channel.SchemaAndPreview` 以演练架构发现、预览、无效声明和恢复。

<a id="create-and-verify"></a>

## 创建并验证

查看预览，保持目标、类型和有序字段不变，将 action 切换为 `channelCreate` 并添加返回的 `previewId`。声明发生变化或目标已被占用时，需要重新查看。创建使用 Niagara 的默认 Global 传输设置。该声明仅涵盖字段架构。它无法克隆非默认传输设置或子类行为。服务会在 `gaps` 中报告这些差异。预览和创建会拒绝不支持的声明属性，包括传输设置。

编辑器会构建一个全新的自有通道，请求刷新原生布局，然后在 `Saved/DreamFX/Channels/` 下暂存单个包。它以不覆盖的方式移动该包，并通过独立的链接器实例加载生成的文件。验证会比对有序字段、原生类型、通道版本和传输设置。临时实例绝不会替换活动对象。UE 5.8 变量序列化器会持久化名称和类型句柄。请将 `nativeFields[].sessionVersion` 视为会话本地。

同时检查 `saved` 和 `reloaded`。移动失败会保留暂存文件以供检查。如果移动后验证失败，已保存的包会保留在目标位置。在选择新的目标之前先检查该包。任何回滚都不会删除现有资产。运行 `DreamFX.Native.Channel.CreateReload` 执行查看、保存、重新加载和冲突测试。

<a id="send-and-receive-a-typed-record"></a>

## 发送和接收带类型的记录

探测现有资产时，使用预期的消费者架构（包括顺序）。这样服务就能在发送任何数据之前捕获重命名的字段或类型变化。若要同时固定原生修订版本，请将上次 `channelRead` 响应中的 `channelVersion` 作为 `expectedVersion` 传入。不匹配同样会阻止探测。

```json
{
  "action": "channelProbe",
  "asset": "/Game/FX/NDC_Hit",
  "channelType": "Global",
  "fields": [
    {"name":"HitId","type":"int"},
    {"name":"Strength","type":"float"},
    {"name":"Active","type":"bool"},
    {"name":"Origin","type":"position"},
    {"name":"Velocity","type":"vector"}
  ],
  "payload": {
    "HitId": -17, "Strength": 2.625, "Active": true,
    "Origin": [50000000.125,-100.5,7.75], "Velocity": [-1.5,2.5,3.5]
  }
}
```

每个字段需要声明类型的一个 JSON 值。整数必须能放入有符号 int32。数字字符串、带小数的整数、非有限值和多余的键都会被拒绝。位置和向量都使用三个有限数值，但使用不同的原生访问器。游戏侧的 Niagara 浮点数使用双精度。

探测会在私有的预览世界中创建原生写入器和读取器。它会检查读取器是否为空、写入一条游戏可见的记录、推进通道处理器并读取当前帧。成功的响应包含设为 `game` 的 `transport`、设为 1 的 `records`，以及包含每个独立读取值的 `received`。该探测不会向运行中的游戏发布，也不会持久化消费者图表。它涵盖游戏侧的 Niagara 通信。CPU 粒子消费者、GPU 模拟、视觉输出和跨帧计时仍不在本次检查范围内。在缺失、重命名、类型变更和格式错误输入这些失败情形之后，运行 `DreamFX.Native.Channel.TypedPayload`，在相互独立的世界中处理两条不同的记录。

<a id="persist-a-writer-and-reader-as-niagara-modules"></a>

## 将写入器和读取器持久化为 Niagara 模块

使用已保存到磁盘的干净的 Global 通道。提供其声明的架构、一条固定的带类型记录，以及 `/Game/` 下各自独立的新模块目标。

```json
{
  "action": "channelPairPreview",
  "asset": "/Game/FX/NDC_Hit",
  "writerTarget": "/Game/FX/NM_WriteHit",
  "readerTarget": "/Game/FX/NM_ReadHit",
  "channelType": "Global",
  "fields": [
    {"name":"HitId","type":"int"},
    {"name":"Strength","type":"float"},
    {"name":"Active","type":"bool"},
    {"name":"Origin","type":"position"},
    {"name":"Velocity","type":"vector"}
  ],
  "payload": {
    "HitId": 37, "Strength": 2.625, "Active": true,
    "Origin": [1,2.5,3.75], "Velocity": [-1,-2.5,-3.75]
  }
}
```

预览会编译临时性的 Particle Spawn 模块。它将返回的 `previewId` 绑定到两个路径、有序架构、原生通道版本、通道文件摘要以及模拟字面量。提供相同的请求，将 `action` 改为 `channelPairCreate`，并在 `previewId` 中放入该标识符。可选的 `expectedVersion` 还会固定原始通道。避免使用保留字段名 Emit、Index、Add 和 Success。Niagara 模拟浮点数和三元组使用 float32。写入器会检查 Niagara 序列化的引脚默认值是否保留了这些模拟值。

写入器使用自有的 Data Channel Write 接口，在索引零处向游戏和 CPU 消费者发布一条固定记录。为一个 CPU 粒子运行它。读取器为同一通道使用自有的 Data Channel Read 接口，并在当前帧读取索引零。将其安排在写入器发布之后执行。它输出 `Particles.DFX_<field>`。两个状态属性为 `Particles.DFXSent` 和 `Particles.DFXReceived`。

两个路径和两个模块图表都必须在其中任一个发布之前通过预检。先保存并独立重新加载写入器，然后再处理读取器。每个 `packages` 条目报告其角色、目标、阶段、`saved` 和 `reloaded`。失败会停止后续工作，并保留已发布的文件和任何已报告的暂存文件以供检查。对于部分保存的情况，请检查这些文件，并在创建另一对之前选择两个新目标。该服务绝不会重写消费者或其通道。

使用带有相同声明的 `channelPairVerify` 再次加载并编译独立的磁盘实例。验证会检查带类型的函数签名、通道所有权、参数映射接线和字面量值。显式设置 `"execute": false` 可请求在无头主机上仅执行这些图表检查。该响应会报告 `graphsVerified` 为 true、`executed` 为 false，且不进行粒子回读。

默认情况下，验证还会在一个私有预览世界中的两个独立瞬态 CPU 系统中运行重新加载的模块。每个系统使用 Niagara 的 EmitterState 和 SpawnBurst_Instantaneous 模块来生成恰好一个粒子。写入方必须报告成功并发布一条记录。游戏侧观察者只统计记录数。验证直接从其 CPU 数据集读取第二个粒子的状态和类型化属性。成功运行会返回 `executed`、`transport: "particleCPU"`、`records` 和 `received`。单步模拟需要一个不强制 tick 顺序的 Global 通道。缺少运行时支持会导致验证失败。创建本身只检查持久化和编译。

运行 `DreamFX.Native.Channel.PersistentPair` 以检验缺失依赖、重新指定类型的字段、目标冲突、冷重载以及拒绝在 Null RHI 上运行粒子。在渲染主机上运行 `DreamFX.Native.Channel.ParticleCPU` 以进行实际的粒子传输。对于 D3D12 命令let，使用 `-d3d12 -AllowCommandletRendering -RenderOffscreen` 而不带 `-NullRHI`。即使对于此 CPU 模拟，Niagara 也需要具备渲染能力的主机。测试框架通过模块架构解析 burst 计数，并要求唯一的非静态整数输入。
