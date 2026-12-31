<a id="inspecting-scratch-pad-graphs"></a>

# 检查 Scratch Pad 图表

`graphOutline` 和 `readGraph` 检查原始内存中的系统，包括未保存的编辑。两者都不会创建独立模块，也不会参考先前已物化的脚本。在 `asset` 中传入包路径或对象路径。两个操作都按声明顺序返回 `graphs` 数组。可选的 `owner` 和 `name` 过滤器均为精确匹配。多个作用域共享的名称会返回错误，并附带匹配的候选项。

```json
{"action":"readGraph","asset":"/Game/VFX/NS_Wind","owner":"emitter:Sparks","name":"Vortex","layout":true}
```

- `system`、`emitter:<name>` 和 `parent:<name>` 标识脚本容器。赋值节点不会成为额外的 Scratch Pad。
- 完整的 `graph` 包含用途、版本设置、变量、节点属性和有序的引脚记录。连线会标明其对端端口，例如 `n1.p2`。本地 GUID 标记用于连接同一图表内的引脚默认值和元数据。它们不是稳定的编辑地址。
- `revision` 覆盖完整语义图，即使请求的是大纲也是如此。它不包含节点位置和注释。设置 `layout` 可单独请求这些内容。它是供审查使用的校验和，并非替换资产的授权。
- 检查清单和脚本中的 `gaps`。不支持的节点仍会公开其原始类和引脚。带版本的脚本只公开当前版本。绝对包含路径和升级脚本不会被传输。在这些情况下请保留原始资产。
- `SerializeGraph` 是用于裸堆栈图的仅审查用 C++ 入口。它不会将堆栈转变为私有模块。`ReadScriptGraph` 在显式指定所有者的情况下检查单个脚本。

检查回归测试为 `DreamFX.Native.Graphs.InspectOriginal`。

<a id="using-the-native-driver"></a>

## 使用原生驱动程序

对已关闭的项目使用[离线原生请求](native-driver.md)，或对已打开的系统使用编辑器桥接。从项目根目录运行示例，并使用新的结果路径。先将上面的 JSON 放入 `read.json` 中。

```powershell
$ErrorActionPreference = 'Stop'
& pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native read.json -Out read-result.json
if ($LASTEXITCODE -ne 0) { throw 'Inspection failed' }
$response = Get-Content -LiteralPath read-result.json -Raw -Encoding utf8 | ConvertFrom-Json -AsHashtable
$catalog = $response.result
if (!$response.ok -or $catalog.gaps.Count -or !$catalog.graphs.Count) { throw 'Review the catalog' }
foreach ($script in $catalog.graphs) {
    if (!$script.canRestore -or $script.gaps.Count -or !$script.graph) { throw 'Review the graph' }
}
$request = [ordered]@{ action = 'restoreGraphs'; catalog = $catalog; save = $false }
if (Test-Path -LiteralPath restore.json) { throw 'Choose an unused request path' }
$request | ConvertTo-Json -Depth 100 | Set-Content -LiteralPath restore.json -Encoding utf8
& pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native restore.json -Out preview-result.json -Apply
if ($LASTEXITCODE -ne 0) { throw 'Review preview-result.json' }
```

调度器将 `restoreGraphs` 视为可写操作，因此即使只是临时编译，驱动程序也要求提供 `-Apply`。查看预览后如需保存，请创建另一个请求，将 `save` 设为 true，并在 `target` 中使用未使用的包名，例如 `/Game/Review/NS_WindCopy`。使用新的响应文件名。经过筛选的读取仅包含匹配的脚本。恢复包含私有调用的清单时，请包含所有依赖项。

<a id="restoring-the-script-catalog"></a>

## 恢复脚本清单

`restoreGraphs` 接受 `readGraph` 的完整结果作为 `catalog`。默认情况下，它会构建并编译一个临时系统。若要保存，请显式发送 `save: true` 和 `target`，并在 `/Game/` 下使用新的包名。响应包含 `saved`、成功时的 `compileStatus` 以及 `scope: "scratchScriptsOnly"`。

这会创建一个**脚本容器**。它包含已声明的系统脚本，以及用于已声明发射器脚本的空白发射器所有者。它不会复制系统设置、模块堆栈、渲染器配置或运行时绑定。切勿用该容器替换效果。常规的托管重建和丢失审查仍适用于效果。继承的脚本需要其原始父级，并且仍仅供检查。

临时外壳和可选消费者在编译前分别隔离其 Niagara 事务。在恢复前完成任何活动的编辑器事务。失败的尝试必须保持先前的撤销和重做队列完好无损。

清单必须包含 1–128 个完整文档，且每个所有者内的名称必须明确无歧义。该操作会拒绝存在缺口的清单，并在编译后再次检查目标位置。无效输入和转换错误不会创建目标包。如果保存本身失败，错误会标识新的内存中容器以供检查。`DreamFX.Native.Graphs.CompileRecovery` 验证两次转换失败后进行一次干净的临时编译。

<a id="saving-with-external-dependencies"></a>

## 带外部依赖保存

临时编译可以在内存中检查未保存的图表。当 `save` 为 true 时，由图字段、默认值和消费者模块调用引用的外部资产必须已经保存、没有未保存更改，并且从当前磁盘修订版本加载。该操作在编译前捕获对象标识和包内容，并在创建和保存目标之前再次检查它们。`/Script/` 下的原生类型和作用域内私有声明会单独解析。过期、缺失或带有未保存更改的依赖会中止保存。该操作绝不会保存这些依赖。`DreamFX.Native.Graphs.DependencyRevision` 会测试未保存的公共脚本、已保存但带有未保存更改的脚本、捕获后产生未保存更改以及恢复。

<a id="optional-consumer-system"></a>

## 可选消费者系统

带有 `consumers: true` 的未筛选 `readGraph` 还会在临时副本上反编译消费者堆栈。它会在 `source` 中返回自包含的 DreamFXLang 文本，以及对照原生调用节点指针检查的 `privateCalls`。无法表示的消费者会产生清单缺口。如果仅进行脚本检查，请省略 `consumers`。

一个 `catalog.source` 会让 `restoreGraphs` 选择重建消费者。其名称是固定的，不能用于指示写入。只有该操作显式指定的新 `target` 控制保存。例如，给定 Motes 上的模块 Vortex 和系统上的动态输入 Gain，源内容可以包含

```cpp
System(Name="GraphConsumer", Root="Game")
{
    Emitter Motes
    {
        Settings = { AllocationMode=Fixed; PreAllocationCount=32; }
        EmitterUpdate = {
            EmitterState(LifeCycleMode=Self, LoopBehavior=Infinite);
            SpawnRate(SpawnRate=8.0);
        }
        ParticleSpawn = {
            Vector Particles.Velocity = (1.0, 2.0, 0.0);
            float Particles.Lifetime = 1.0;
        }
        ParticleUpdate = {
            `private:emitter:Motes/Vortex`(Strength=`private:system/Gain`(Strength=0.25));
        }
        SpriteRenderer R {}
    }
}
```

此子集允许使用标准 CPU 发射器、默认精灵、简单粒子赋值、选定的内置 Niagara 模块以及显式私有脚本。此源不接受外部源文件、继承的发射器、用户参数、自定义材质路径、动态网格体、事件或阶段。编译使用常规生成器的临时预览分支。脚本对象在第二次编译前迁移到新的所有者。未解析的所有权、外来临时引用、隐藏的私有调用丢失或不完整的导出都会中止该操作。成功结果会报告 `scope: "consumerSystem"`。

`DreamFX.Native.Graphs.ConsumerSystem` 检查被拒绝的源重定向和跨发射器访问、新保存的包、重新加载后的更新 VM 字节码及原生模块/动态输入指针，然后从导出的消费者进行另一次独立构建。它不对图像等效性作出声明。

<a id="scoped-dreamfxlang-names"></a>

## 作用域内的 DreamFXLang 名称

消费者生成和导出只能在图操作的同步声明作用域内使用带引号的 `private:` 名称。每个作用域都有一个隔离的架构库，架构探测对象位于临时包中。常规构建绝不会接收缓存的私有别名。`DreamFX.Native.Graphs.ResolutionScope` 检查错误用法、同级查找、嵌套作用域以及与普通缓存的隔离。

<a id="script-level-gaps"></a>

## 脚本级缺口

检查会将可编辑的脚本属性与类默认对象进行比较，并检查版本设置。受支持的模式之外的非默认属性（包括验证规则和预览影片）会阻止恢复以及重用旧提取结果。该未表示值只有摘要会进入审阅文档。对于验证规则，摘要包括规则类及其可编辑设置。不会根据摘要创建规则实例、预览文件或升级代码。`DreamFX.Native.Graphs.NonDefaultScriptFields` 涵盖已安装的 No Events 规则、严重性更改和恢复。UE 5.7 及更高版本还会测试两条预览影片路径。UE 5.6 验证影片字段不存在。

继承条目在可寻址时携带直接原生 `parentAsset` 和 `parentVersion`。`DreamFX.Native.Graphs.ParentScope` 构建真实子实例，并检查读取和拒绝继承目录时是否保留父对象及其私有脚本。不支持将继承脚本扁平化为子声明。

<a id="existing-extractions"></a>

## 现有提取结果

`CompareMaterializedScript` 将私有原始脚本与现有的独立提取结果进行比较。它会报告第一个发生变化的语义路径（包括节点和引脚索引），并且如果任一图存在缺口则拒绝比较。它从不更新任一脚本。Vortex 回归比较独立副本，在内存中编辑原始脚本，并要求下一次比较拒绝过期的 HLSL。

`DreamFX.Native.Graphs.Reconnect` 检查交换物理节点存储或移动节点时其修订版本保持稳定，交换两条真实连线会使其改变，而删除并重新创建等效分支会恢复原始修订版本。

<a id="restoring-a-single-fresh-script"></a>

## 恢复单个全新脚本

C++ 入口 `RestoreScriptGraph` 接受空 `UNiagaraScript` 和完整脚本文档。图和高级 `Body` 互斥。v1 读取器重建 Input、Parameter Map Get、Custom HLSL、Parameter Map Set 和 Output 节点。`canRestore` 仅说明尝试恢复的资格。该命令仍会验证模式和连线对称性，检查 Niagara 的连接规则，进行编译，验证同步，并在编译后比较图。失败的候选对象必须被丢弃。此入口点不会保存任何包。普通模块生成保持不变。

`DreamFX.Native.Graphs.Vortex` 检查未知节点、断开的连线、冲突的源形式、恢复、原生输入默认值和原生连线数量。

恢复会依据当前运行的 Niagara 类型注册表解析普通引脚和变量类型。加载具有相同路径的 UObject 并不能确定它是有效的 Niagara 类型。格式错误的枚举和动态添加引脚会在 Niagara 替换为另一类型之前被拒绝。

启用 `layout: true` 时，独立注释框通过 `comments` 随各节点布局一同传递。边界、文本和样式在语义图之外恢复。移动注释或更改其字体大小不会改变图修订版本。

参数定义订阅携带所引用的定义资产以及已订阅变量的外部 ID。缺少定义或绑定发生更改都是错误。Niagara 的缓存变更哈希会被重新计算。冷测试夹具在首次导出前执行与原生 PostLoad 相同的基于名称的同步。图检查本身从不订阅原始资产。

<a id="operators-and-branches"></a>

## 运算符和分支

同一格式携带 Op、If、Select 和 Static Switch 节点。恢复操作会要求已安装的 Niagara 类分配第二组端口以供比较。对于分支，读取器在编译前验证持久端口标识、声明数量和选项范围。隐藏值和可见值都会保留。`DreamFX.Native.Graphs.BranchDefaults` 使用原生布尔 NOT 运算，并更改布尔静态开关，同时检查两个分支上的独立值。

<a id="functions-and-dynamic-inputs"></a>

## 函数和动态输入

Native Function Call 节点保留所选脚本版本和原始签名。目录在编译调用方之前按所有者和名称解析私有依赖项。发射器可以引用其自身脚本或系统脚本。不可用版本、循环或对同级发射器的引用都是错误。私有被调用方上的变量绑定会依据其新元数据解析。函数输入刷新有四轮限制。对隐藏端口或其默认值的意外更改会导致编译后比较失败。

`DreamFX.Native.Graphs.PrivateFunction` 测试对带布尔开关的私有函数的前向调用、自循环、错误所有者和恢复。动态输入也是四代包测试的一部分。

<a id="conversions-and-simulation-selectors"></a>

## 转换和模拟选择器

Convert 节点保留有序子属性路径、引脚引用、类型标志和属性 ID。无效分量、类型错误的端点和重复目标会被拒绝。分量回归从 float3 中提取 Y，并尝试读取一个缺失的分量。用法和模拟目标选择器保留每个选项。独立函数编译使用 CPU 分支。GPU 消费方仍需要单独的着色器和图像检查。

<a id="data-interface-calls"></a>

## 数据接口调用

仅签名调用必须匹配一个已安装的数据接口函数，包括版本、所需输入/输出数量、CPU/GPU 标志、参数名称和类型。执行引脚需要参数映射。可变参数尾部会被保留，并根据序列化的调用端口进行检查。节点拥有的输入声明可以创建全新的**默认**曲线、向量曲线、颜色曲线、float 数组或 int32 数组。自定义实例保持只读。`DreamFX.Native.Graphs.CurveFunction` 涵盖已安装的浮点曲线采样器、未知函数版本和非默认曲线输入。可变参数效果和 GPU 执行需要单独的消费方测试。

<a id="map-loops-event-payloads-and-tags"></a>

## 映射循环、事件载荷和标签

Parameter Map For、For With Continue、For Index 和 Output Tag 保留其有序端口。索引必须恰好有一个可达的循环所有者。Read Data Set 和 Write Data Set 需要已声明的事件载荷结构体。端口名称和类型会根据其有序变量进行检查。Niagara 必须在不对结构体进行修复的情况下接受它。

`DreamFX.Native.Graphs.MapLoops` 覆盖分离的循环索引与恢复。`DreamFX.Native.Graphs.EventPayload` 覆盖不匹配的事件字段以及一对单浮点事件读写。独立的模块转换无法确定 GPU 循环行为或运行时事件传递。请针对这些主张测试消费方系统。

<a id="four-generation-regression"></a>

## 四代回归

`DreamFX.Native.Graphs.FourColdGenerations` 在系统作用域创建一个 Vortex 模块，在 Left 和 Right 中创建同名模块，并创建一个 Gain 动态输入。它只更改 Right。每一代都会获得一个新包，拒绝第二次写入，卸载，验证对象已消失，重新加载，重新编译，并检查原生所有者、链接和源同步。下一代在卸载上一个目标后接收重新解析的 JSON。这是单个编辑器进程内的冷**包**测试。它不声称每一代使用独立进程，也不声称粒子轨迹与图像等价。

Niagara 在 PostLoad 期间为 Map Set 端口填充缺失的持久 ID。这些端口在首次保存之前也使用确定性的本地令牌。现有连接保持不变。经过同步私有编译后，任何新获得根的瞬态编译副本在可释放之前，必须直接引用原始图的节点。预先存在的根保持不变。冷测试验证原始弱引用确实失效。

在启用图形的编辑器中，运行 `DreamFX.Native.Graphs.ConsumerRuntime` 以进行单独的 CPU 模拟检查。其自身保存的夹具会被卸载、重新加载，并在私有预览世界中以 60 Hz 运行。两个连续的粒子速度必须在 0.0001 以内匹配来自动态输入的预期旋转。静止、缺失或有歧义的样本判定为失败。Unreal 会将该 NonNullRHI 测试排除在无头 NullRHI 发现之外。

消费方可以包含系统反编译器发出的标准数值种子、时序值、布尔系统标志以及六个数字的固定边界。诸如 EffectType 等以资产为值的设置在此隔离的源码中仍不受支持。

编辑 HLSL 也可能刷新其签名和端口。如果先报告了较早的差异或空缺，比较还会通过其精确的 `graph.nodes[…].properties.CustomHlsl` 路径识别发生更改的原始主体。
