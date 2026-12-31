---
title: 事件与 simulation stage
description: OnEvent 处理器与具名 Stage 块——它们的标识、声明顺序，以及为什么一个 DataInterface 名字就是全部契约。
---

在六个固定栈之外，一个发射器还可以携带多个**事件处理器**和任意数量的 **simulation stage**。两者都是普通的栈：模块调用、折叠赋值、`disabled`，一样都不少。

<a id="onevent--reacting-to-another-emitters-events"></a>

## `OnEvent` —— 响应另一个 emitter 的事件

```cpp
Emitter Receiver
{
    ParticleSpawn = { … }

    OnEvent(Source = Sparks, Event = "LocationEvent", Mode = SpawnedParticles, SpawnNumber = 2) = {
        ReceiveLocationEvent();        // ordinary stack statements; runs per received event
    }
}
```

头部配置这个处理器；块本身就是一个和别处一样的栈。

| 参数 | 含义 |
| --- | --- |
| `Source` | 本系统里生成该事件的那个 emitter。**必填** |
| `Event` | 它生成的事件（一个 `GenerateLocationEvent()` 模块发出的就是 `"LocationEvent"`）。**必填** |
| `Mode` | `SpawnedParticles` 每个事件生成 `SpawnNumber` 个新粒子并在它们身上运行这个块；`EveryParticle` 在已有粒子上运行它 |
| `SpawnNumber` / `RandomSpawnNumber` / `MinSpawnNumber` | 生成多少个 |
| `MaxEventsPerFrame` | 每帧处理事件的上限 |
| `UpdateAttributeInitialValues` | 是否更新初值 |

只写与默认值不同的那几项。缺少 `Source` 或 `Event`，或者出现未知参数，都是 [DFX2025](../diagnostics/DFX2xxx.md#dfx2025)。

导出也可以使用反引号包裹的源令牌：`` `<none>` `` 表示处理器读取自己的 emitter，`` `<unresolved GUID>` `` 表示一个过期的源标识符。两者都按原样重建；无法解析的源会报告 `DFX5036`，因为这个处理器永远不会触发。完整的事件源契约见[系统参考](dfs.md)。

<a id="distinguishing-handlers"></a>

### 区分处理器

当一个发射器声明多个处理器时，为**每个**处理器使用不同的 `Id`。单个处理器可以省略 `Id` 以保持兼容。使用诸如 `Id = Front` 或 `Id = Back` 的标识符。别名不区分大小写，作用域限于接收方发射器。导出使用等价的带引号的 32 位 Niagara 脚本用法 GUID。移动块或更改其来源时，请保留 id 与块在一起。重复的 id，或混用具名与未具名的处理器，会以 `DFX5200` 失败。

声明任意事件处理器的 `from` 或 `Parent` 覆盖会按声明顺序替换整个组。全部省略则保留继承的组。同一规则适用于原生 `inherits`。

写入之前，DreamFX 会检查每个现有事件组，包括将被 `inherits` 移除或重置的接收器。当前源中或同一源的上一次构建中匹配的 id 标识一个自有处理器。继承的事件必须与实际父版本及其上次合并的快照匹配。指定新的父级不能认领现有发射器上不相关的事件。

`DFX5203` 会阻止未认领的处理器，包括未认领的零 id。检查原始源并导出整个系统。对于没有 id 的旧式单一处理器，首次采用时必须通过相同的事件名和来源来标识它。混合组对零成员使用导出的 id。此前构建过的单处理器源保留其现有归属。强制构建仍会检查归属和保存门。

事件的*生成方*通常需要在源 emitter 的 `Settings` 里设置 `RequiresPersistentIDs = true`，因为它会读取 `Particles.ID`；缺了它，构建会报告引擎自身的栈问题（[DFX6003](../diagnostics/DFX6xxx.md#dfx6003)）。

<a id="stage--simulation-stages"></a>

## `Stage` —— simulation stage

```cpp
Emitter Fluid
{
    Settings = { SimTarget = GPU; }

    ParticleUpdate = { … }

    Stage Settle = {                     // a bare stage: enabled, particle iteration, runs once
        ScaleColor();
    }

    Stage Project(DataInterface = "Emitter.PressureGrid", NumIterations = 10) = {
        …                                // ordinary stack statements; runs per grid cell, ten times
    }
}
```

stage 是运行在 `ParticleUpdate` **之后**的粒子栈，作用于 GPU 发射器（`SimTarget = GPU`；带 `Stage` 块的 CPU 发射器属于 [DFX5033](../diagnostics/DFX5xxx.md#dfx5033)）。**声明顺序就是执行顺序。** 在不改变配置或主体的情况下移动整个 stage，可以让增量构建移动现有的 stage。检查包括静态开关、禁用的模块、脚本版本和输入值。缺失或有歧义的实时脚本或图表输出会使该捷径失效。原生子级在应用 stage 覆盖之前会回到父级基线。

失败的栈写入或无效的 stage 设置会释放脚本及其输出上的临时编辑 id。修正源并重新构建同一系统。`DreamFX.Reorder.StageRecovery` 检查中止的写入以及无效的第二个 stage 之后成功重试的情形。释放 id 不会回滚之前的内存中编辑。

| 头部参数 | 含义 |
| --- | --- |
| `DataInterface` | stage 迭代的那个网格（一个线程一个 cell，而不是一个粒子一个线程）；它已经隐含了迭代源 |
| `Iteration` | 显式声明的迭代源——`Particles`、`DataInterface`、`DirectSet`——用于需要它的形态，比如没有任何绑定的数据接口迭代 |
| `NumIterations` | 重复该 stage（默认 1） |
| `Enabled` | `false` 把它停在那里 |
| `ExecuteBehavior` | 什么时候运行（例如 `Always`、`OnSimulationReset`） |

这些是常见的头部字段。通用 stage 还额外支持 direct-dispatch 尺寸设定、线程数覆盖以及粒子迭代状态过滤；完整的参数表见[系统参考](dfs.md)。

只写与刚添加的 stage 不同的那些。参数不认识或形状不对是 [DFX2026](../diagnostics/DFX2xxx.md#dfx2026)；两个同名的 `Stage` 块是 [DFX5032](../diagnostics/DFX5xxx.md#dfx5032) —— stage 按名字标识，否则构建会悄悄留下最后运行的那个栈。

<a id="datainterface-is-a-name-and-the-name-is-the-whole-contract"></a>

### `DataInterface` 是个名字，而这个名字就是全部契约

引擎在编译期**按名字**解析迭代网格，并且**从不读取绑定里存着的类型**。这不是猜测：创作出来的资产带着的类型句柄在后来的会话中会解析成垃圾，而它们照样正常模拟。

网格本身通常是由某个模块的内部写入物化出来的——绑定要成立并不需要它是一个声明过的参数，而名字拼错会表现为这个 stage 对着一个并不存在的网格编译。

<a id="numiterations-and-enabled-take-a-value-or-a-parameter"></a>

### `NumIterations` 与 `Enabled` 接受一个值**或**一个参数

值所在的位置决定是哪一种：数字、`true` 或 `false` 是字面量，任何读起来像名字的东西是绑定。

```cpp
Stage Project(NumIterations = 6, NumIterations = Emitter.OVERRIDE.SolveIterations) = { … }
Stage DebugSlice(Enabled = Grid3D_GAS_CONTROLS_SPAWN.RenderDebugSlice) = { … }
```

两者可以同时出现，如上所示，因为引擎两个都存：数字是绑定覆盖不到时的兜底。

> **警告：**
>
> 这件事值得照写，而不是简化掉。`Enabled` 被绑定的 stage 在特效说了算的时候才运行，而只保留字面量标志的重建会**永远**运行它——Ninja 的 debug slice 就是这样在每一个镜像里画到了流体上面。

<a id="gaps"></a>

## 缺口

**[DFX8016](../diagnostics/DFX8xxx.md#dfx8016)：** 自定义 C++ stage 类的 stage——任何不是引擎通用 stage 的东西——没有 DreamFXLang 形式，会被作为缺口写进导出文件的头部。

缺失或重复的脚本 id，或有歧义的输出，会在 Niagara 打开其栈视图之前阻止该操作（`DFX5204`）。请在 Niagara 中修复事件组后再重试。

**[DFX8015](../diagnostics/DFX8xxx.md#dfx8015)** 标记无法读取的事件栈，或没有源上下文的独立发射器导出。请导出所属系统以保留连接。空事件栈仍携带其配置并被导出。如果原生组将零 id 与有编号的兄弟节点组合在一起，导出会在临时副本上为这个零成员分配第一个空闲的正 id。

两者都属于「声明过就绝不丢弃」的契约——见[往返与等价](../generation/roundtrip.md)。

<a id="verification"></a>

## 验证

[多处理器测试夹具](../../../Tests/Corpus/RoundTrip/EventHandlerPair.dfs) 首先声明接收器。两个栈都使用 LocationEvent，但生成数量和速度缩放不同。资产事实包括原生配置，以及按脚本顺序区分的快速迭代事实和编译事实。`DreamFX.Events.Pair` 检查资产、编辑和故障恢复。在渲染 RHI 上运行 `DreamFX.Events.PairRuntime`，以进行实际的 CPU 模拟。Unreal 5.8 会以 `-NullRHI` 拒绝激活 Niagara，即使对于 CPU 脚本也是如此。每次测量都会在私有预览世界中激活一个单独的 `UNiagaraComponent`，并以 60 Hz 推进它。接收器没有独立的生成器。测试预期第一批三个事件生成九个粒子，然后在更改并重新排序第二个处理器后生成十二个，再移除它后生成三个。`DreamFX.Incremental.Equivalence.Relay` 增加了已保存包的重新加载，并将增量写入与完整构建进行比较。`DreamFX.Events.Routes` 覆盖自身令牌、两个发射器触发同一事件、重命名的源、禁用的模块以及独立导出缺口。禁用模块只会跳过该调用。配置为生成粒子的处理器即使其模块被禁用，仍可生成粒子。

在事件与阶段探测期间，DreamFX 会临时禁用 Niagara 的 usage-ID 遍历缓存。它在退出时移除自己带标记的覆盖值。仅当临时值仍然存在时，才会恢复更高的显式控制台优先级。`DreamFX.Reorder.TraversalScope` 检查嵌套作用域、Niagara 实时设置以及操作后保留的优先级。

在 UE 5.8 或更高版本上使用图形 RHI 运行 `DreamFX.Reorder.StageShaderMap`。它会在内存中构建[两阶段夹具](../../../Tests/Corpus/RoundTrip/SimulationStage.dfs)。编译器先发出其内置粒子调度，然后发出 Settle。启用 Sharpen 并将其移到最前面，会使其四次迭代排在 Settle 之前。恢复顺序并禁用 Sharpen 后，它会从编译列表中移除。每一步都会检查实时计算 ShaderMap、脚本标识、原生 usage ID 和编译后元数据。此测试覆盖调度计划。对于依赖模拟输出的效果，请单独检查渲染结果。
