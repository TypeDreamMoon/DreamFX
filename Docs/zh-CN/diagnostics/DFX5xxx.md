<a id="dfx5xxx-----generation-and-asset-writing"></a>

# DFX5xxx --- 生成与资产写入

> 生成标记之间的块由 `.skill/gen-diagnostics.ps1` 写入。标记以下的所有内容均为手工编写，并在重新生成后保留。

<a id="dfx5001"></a>

## DFX5001

<!-- generated:begin DFX5001 -->
**严重性** 错误

**消息**

```
Stack '%s' has no Niagara script usage mapping.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1257`
<!-- generated:end DFX5001 -->

**原因。** 一种栈类型背后没有对应的 Niagara 脚本 usage。解析器能产出的每一种栈类型今天都有映射——六个固定栈、`OnEvent` 和 `Stage`——所以走到这里意味着有人往枚举里加了新的栈类型，却没有同时扩展 `ScriptUsageForStack`。

**修复。** 使用有映射的那些栈；如果你正在添加一种新的栈类型，请把适配器的这对映射（`ScriptUsageForStack`、`StackForScriptName`）一起扩展。

<a id="dfx5002"></a>

## DFX5002

<!-- generated:begin DFX5002 -->
**严重性** 警告

**消息**

```
This system declares no emitters, so it will produce nothing.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2474`
<!-- generated:end DFX5002 -->

**原因。** 没有发射器的系统能编译，但什么都不产生。

**修复。** 添加一个 `Emitter` 块。

<a id="dfx5003"></a>

## DFX5003

<!-- generated:begin DFX5003 -->
**严重性** 信息

**消息**

```
'%s' is not declared in this source, so its existing modules are left as-is: %s
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4199`
<!-- generated:end DFX5003 -->

**原因。** 声明一个栈意味着接管它；这份源码从未提及的栈会保留它原有的内容。`CreateNiagaraSystem` 会把一个 `SystemState` 放入 `SystemUpdate`，如果将其整体清除，会让每一个没有显式 `.dfs` 的 `SystemUpdate` 产出一个永远不运行的系统。设为提示级别，是为了让这种差异可见而不是悄无声息。

**修复。** 通常什么都不用做。要接管这个栈就声明它——空的 `SystemUpdate = { }` 会将其清除。

<a id="dfx5004"></a>

## DFX5004

<!-- generated:begin DFX5004 -->
**严重性** 信息

**消息**

```
No Material was set, so the engine default was applied: %s. Write 'Material = \"...\";' to choose your own.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4479`
<!-- generated:end DFX5004 -->

**原因。** 没有 `Material` 的渲染器会拿到引擎默认值，这也是为什么一个没有贴图的特效仍然能绘制出来。

**修复。** 写入 `Material = "...";` 来选择你自己的。

<a id="dfx5015"></a>

## DFX5015

<!-- generated:begin DFX5015 -->
**严重性** 错误

**消息**

```
Emitter '%s' has no record in the last build's plan.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4241`
<!-- generated:end DFX5015 -->

**原因。** 上一次增量快照中没有匹配的发射器，无法确定一组安全的现有栈节点。

**修复。** 允许使用正常的完整重建回退。如果仍然失败，请检查发射器别名并查看上一次的构建戳。

<a id="dfx5020"></a>

## DFX5020

<!-- generated:begin DFX5020 -->
**严重性** 错误

**消息**

```
The last build of this stack recorded %d module node(s) for %d module(s), so its nodes cannot be addressed.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2919`
<!-- generated:end DFX5020 -->

**原因。** 旧计划与其存储的节点列表不一致，增量编辑无法明确地选择模块。

**修复。** 在 Niagara 中检查栈，保留未保存的编辑，然后完整重建所检查的源以刷新其计划。

<a id="dfx5027"></a>

## DFX5027

<!-- generated:begin DFX5027 -->
**严重性** 错误

**消息**

```
Could not read native parent defaults: %s.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2227`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2307`
<!-- generated:end DFX5027 -->

**原因。** 显式默认值改变了原生父级的参数类型，或者 Niagara 无法应用发射器声明或继承的默认值。

**修复。** 保留继承的参数类型，并修正随附的适配器错误所指出的值、绑定或图条件，然后重新构建。

<a id="dfx5030"></a>

## DFX5030

<!-- generated:begin DFX5030 -->
**严重性** 错误

**消息**

```
Disk revision changed. Preserve both versions and review before saving. %s
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5161`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5338`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5343`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5581`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5793`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1436`
<!-- generated:end DFX5030 -->

**原因。** 生成器拒绝写入已修改或已变更的活动包，或者目标位置无法保存。只读文件、源码管理锁定以及无效的目标位置也会触发此消息。

**修复。** 先保留未保存的更改。解决冲突，重新加载目标版本，然后再次构建所检查的源。对于文件错误，请检查权限和签出状态。保存失败无法建立最新的构建戳。

<a id="dfx5031"></a>

## DFX5031

<!-- generated:begin DFX5031 -->
**严重性** 错误

**消息**

```
Missing previous event stack identity or module names.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4583`
<!-- generated:end DFX5031 -->

**原因。** 增量生成找不到先前记录的处理器标识或其模块名称。一个接收器可能有多个 [事件处理器](../language/events-and-stages.md)，各自具有不同的 ID。

**修复。** 验证当前的源和接收器的事件组，然后完整重建系统以刷新其计划。重新排序时保持 ID 稳定。在替换任何原生处理器之前，先查看报告的所有权冲突。

<a id="dfx5032"></a>

## DFX5032

<!-- generated:begin DFX5032 -->
**严重性** 错误

**消息**

```
Emitter '%s' declares two Stage blocks named '%s'. Stages are identified by name; rename one.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2355`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4663`
<!-- generated:end DFX5032 -->

**原因。** 一个发射器声明了两个同名的 `Stage` 块。写入侧按名字「创建或复用」stage（这也是引擎 UI 自己对 stage 的身份认定），所以两个块会落到同一个 stage 上，而它会静默地只保留最后写入的那个栈。同一段代码也承载构建期由适配器报告的 stage 失败——一个从未闭合的切片、资产上某个类不是引擎通用 stage 的 stage。

**修复。** 给其中一个块改名。一个发射器内的 stage 按名字标识，所以每个都需要有自己的名字。

<a id="dfx5033"></a>

## DFX5033

<!-- generated:begin DFX5033 -->
**严重性** 错误

**消息**

```
Emitter '%s' declares Stage blocks but simulates on the CPU. Simulation stages are a GPU feature: set `SimTarget = GPU` in the emitter's Settings.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4695`
<!-- generated:end DFX5033 -->

**原因。** 一个发射器声明了 `Stage` 块，却在 CPU 上模拟。模拟阶段是 GPU 计算特性；CPU 发射器无法运行它，而 Niagara 自己的抱怨会晚一步以一条不指向任何源码行的编译错误出现。这项检查读取的是活动发射器而不是本文件的 `Settings`，因为一个 `from` 发射器可能是 GPU 的，而 `.dfs` 里并没有写。

**修复。** 在发射器的 `Settings` 块中设置 `SimTarget = GPU`（连同 `FixedBounds`，GPU 发射器无法自行计算它），或者删除 `Stage` 块。

<a id="dfx5034"></a>

## DFX5034

<!-- generated:begin DFX5034 -->
**严重性** 错误

**消息**

```
Emitter '%s' uses 'as %s' on two module calls. Node names are unique per emitter; rename one.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2434`
<!-- generated:end DFX5034 -->

**原因。** 一个发射器中的两次模块调用带有相同的 `as <name>` 后缀。这个后缀命名的是函数调用节点，`Output.<node>.<value>` 链接按这个名字解析，而节点名在一个发射器图内是唯一的——两个占用者会让所有这类链接解析到遍历时最先遇到的任意一个节点。

**修复。** 给其中一个改名。反编译器只会用原资产的节点名来写出 `as`，那些名字天然唯一，所以这条只会在手工编辑过的源码上触发。

<a id="dfx5035"></a>

## DFX5035

<!-- generated:begin DFX5035 -->
**严重性** 错误

**消息**

```
'%s' is still open in the Niagara script editor. The rebuild was cancelled to protect its editable copy. Close the editor, then rebuild again.
```

**触发位置** `Source/DreamFXEditor/Private/UI/DreamFXEditorGeneration.cpp:46`
<!-- generated:end DFX5035 -->

**原因。** 目标 Niagara 脚本编辑器无法关闭，例如其关闭确认被取消了。如果继续重建，它的可编辑副本可能会覆盖生成的图。

**修复。** 处理编辑器中挂起的更改并关闭它，然后重建。成功关闭的编辑器会在生成完成后重新打开。

<a id="dfx5036"></a>

## DFX5036

<!-- generated:begin DFX5036 -->
**严重性** 警告

**消息**

```
OnEvent source '%s' is an id no emitter in this system answers to, so this handler never fires. Point it at the emitter that raises the event, or delete the handler.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4601`
<!-- generated:end DFX5036 -->

**原因。** 某个 `OnEvent` 头的 `Source` 是一个本系统中没有任何发射器响应的 id，它被写成了反编译器写无法解析的 id 的那种形式：`` `<unresolved GUID>` ``。有两种情况会产生它。把一个处理器带进复制的系统时，它会保留在原系统中的 id——复制时没有任何东西会重新映射它，于是多个系统最终共用一个过期的 id。或者源发射器被删掉了，而处理器留了下来。

处理器会带着该 id 被写回，所以往返是忠实的，但它永远不会触发：运行时会根据 id 的**字符串形式**构建事件处理器查找表，然后按**名字**找到事件集（`NiagaraEmitterInstanceImpl.cpp:418-419`，查找位于 `:1307`），而没有任何发射器会响应 a guid。资产正处于完全相同的状态——这是关于资产的事实，而不是关于文本的。

**修复。** 判断这个系统中哪个发射器本来应该触发 `Event`，并在 `Source` 中写出它的名字。源可以出现在文档中接收者之前或之后：处理器是在所有发射器都存在之后才添加的。如果已经没有东西再触发那个事件，就删除该处理器以及它的栈所携带的模块——这会让资产丢掉一些事实，所以必须告诉构建安全门（`-Force`），它的报告会列出丢掉了什么。之后重新构建：警告会一直存在，直到 `Source` 指向一个活着的发射器。

<a id="dfx5037"></a>

## DFX5037

<!-- generated:begin DFX5037 -->
**严重性** 错误

**消息**

```
The module DreamFX generated for this DynamicMesh did not parse (%s is the text). This is a DreamFX defect -- report it with the .dfs:\n%s
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXDynamicMesh.cpp:946`
<!-- generated:end DFX5037 -->

**原因。** DreamFX 为 `DynamicMesh` 块生成的 `.dfm` 文本无法解析。该文本由生成器产生，因此这是 DreamFX 的缺陷，而不是源中的错误；消息中会附带解析器的输出以及 `Saved/DreamFX/DynamicMesh/` 下生成文本的路径。

**修复。** 上报时请附上 `.dfs` 以及消息中给出的生成文件。

<a id="dfx5093"></a>

## DFX5093

<!-- generated:begin DFX5093 -->
**严重性** 错误

**消息**

```
'MaterialParam' is reserved syntax and is not implemented in v1 (plan section 7).
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1679`
<!-- generated:end DFX5093 -->

**原因。** `MaterialParam` 是保留语法（L8），v1 没有实现。

**修复。** 用不了。改成在材质实例上设置材质参数。

<a id="dfx5097"></a>

## DFX5097

<!-- generated:begin DFX5097 -->
**严重性** 错误

**消息**

```
A template preview requires a standalone system and a synchronous, unsaved build.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5446`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5506`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5515`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:5894`
<!-- generated:end DFX5097 -->

**原因。** 直接生成需要一个系统或模块。临时预览还需要一个同步的、未保存的系统以及一个隔离的编辑器事务。

**修复。** 在 `.dfs` 中用 `from` 引用共享的 `.dfe`。对于预览，请先完成任何正在进行的编辑器操作并等待包加载完成。如果事务在预览期间发生了变更，请丢弃结果并在重试前检查编辑器历史。

<a id="dfx5098"></a>

## DFX5098

<!-- generated:begin DFX5098 -->
**严重性** 错误

**消息**

```
Data interface parameter '%s' takes its configuration as a quoted JSON object, the form the decompiler writes.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1997`
<!-- generated:end DFX5098 -->

**原因。** 一个 `DI<T>` user 参数的配置是一个带引号的 JSON 对象——与模块的数据接口输入是同一种逐字形式，也是导出器写出的形式。这里放别的东西，应用器就读不了。配置格式正确但引擎拒绝应用时，代码也会在 DFX5098 下报告，这通常意味着 blob 里的某个属性名在那个接口类上已经不存在了。

**修复。** 把配置写成带引号的 JSON 对象，或者干脆让参数保持裸的——没有值的声明是留给运行时填的槽，合法且不会有任何提示。对一个已经把接口按你想要的方式配好的系统跑 `dfx decompile`，它会打印出那个 blob 的确切内容。

> **2026-08-12 变更。** 这条以前是警告，意思是「只声明，v1 不应用默认值」（计划 3.5）。现在配置会被应用。那次范围削减在付出真实的行为代价：`NS_Spawn_Ninja_Root` 上的碰撞源和属性读取器全是 user 数据接口，而每一个镜像都把它们 default-construct 了——特效画出来了，却不对任何东西产生交互。

<a id="dfx5100"></a>

## DFX5100

<!-- generated:begin DFX5100 -->
**严重性** 错误

**消息**

```
'%s' is a %s with no generated asset at '%s', and %s
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:834`
<!-- generated:end DFX5100 -->

**原因。** 没有找到以前生成的资产，而这次构建没有可用的图后端去造一个。这比以前罕见得多：不导出那五个声明的引擎仍然能拿到反射后端，所以走到这里意味着它的启动自检没过，消息里点名的就是哪一项检查。三种结果见 [dfm.md](../language/dfm.md)。

**修复。** 读那条被点名的检查——它说的是后端期待、但没找到的那个引擎形状，那才是真正要修或要上报的东西。在此之前，去一台后端跑得起来的引擎上生成这个模块并提交资产；任何引擎都能正常加载、引用和 cook 它。或者用内联 `hlsl { }` 表达式或一个已有的 dynamic input 资产完全绕开这个模块。

<a id="dfx5101"></a>

## DFX5101

<!-- generated:begin DFX5101 -->
**严重性** 错误

**消息**

```
(built at runtime)
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXDynamicMesh.cpp:228`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:716`
<!-- generated:end DFX5101 -->

**原因。** `.dfm` 上的 `Root="..."` 没有指向一个已挂载的内容根。

**修复。** `Root` 取 `Game`、空串或 `Plugin.<PluginName>`。

<a id="dfx5102"></a>

## DFX5102

<!-- generated:begin DFX5102 -->
**严重性** 信息

**消息**

```
Input '%s' is marked [StaticSwitch]. Tier-one generation (plan 3.3) lowers the whole Body to a single custom HLSL node, which has no branch for a switch to select, so it is written as an ordinary input instead. The body reads it the same way; only the compile-time folding is lost.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1068`
<!-- generated:end DFX5102 -->

**原因。** 一级生成（计划 3.3）把整个 body 放进一个 custom HLSL 节点，那里没有给开关选择的分支，所以一个 `[StaticSwitch]` 输入变成了普通输入。这件事要说出来，因为把一个声明过的编译期开关静默降级成运行时值，正是那种日后以「性能问题但谁也说不清来源」形式浮现的差别。

**修复。** 什么都不用做——body 读它的方式完全一样。丢掉的只是编译期折叠。

<a id="dfx5103"></a>

## DFX5103

<!-- generated:begin DFX5103 -->
**严重性** 错误

**消息**

```
Package '%s' exists on disk but could not be loaded.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:746`
<!-- generated:end DFX5103 -->

**原因。** 包在磁盘上存在但加载不了。通常是写了一半的文件，或者被另一个进程占着。

**修复。** 检查那个文件。编辑器开着它的话，关掉资产再重建。

<a id="dfx5104"></a>

## DFX5104

<!-- generated:begin DFX5104 -->
**严重性** 错误

**消息**

```
Package '%s' exists but holds no Niagara script named '%s'. Refusing to overwrite it.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:755`
<!-- generated:end DFX5104 -->

**原因。** 目标包存在，但里面装的不 是期待的那个脚本。DreamFX 拒绝覆盖它，而不是替掉一个无关资产。

**修复。** 改 `Name="..."`，或者那个资产确实过时了就删掉它。

<a id="dfx5105"></a>

## DFX5105

<!-- generated:begin DFX5105 -->
**严重性** 错误

**消息**

```
Could not create package '%s'.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1117`
<!-- generated:end DFX5105 -->

**原因。** 包创建不出来——通常是根没挂载，或者名字非法。

**修复。** 检查 `Root` 和 `Name`。

<a id="dfx5106"></a>

## DFX5106

<!-- generated:begin DFX5106 -->
**严重性** 错误

**消息**

```
Could not wire the module graph. The Niagara schema rejected a parameter map connection.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1216`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1241`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1250`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1264`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1341`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1350`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1367`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1379`、`Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:1387`
<!-- generated:end DFX5106 -->

**原因。** 构建模块图时 Niagara 的 schema 拒绝了一条连接。最常见的原因是输入的声明类型与它要喂的引脚类型不匹配。

**修复。** 检查输入的类型。如果那是 Niagara 没有对应引脚的类型，模块就接不了它。

<a id="dfx5107"></a>

## DFX5107

<!-- generated:begin DFX5107 -->
**严重性** 错误

**消息**

```
'%s' no longer matches the module asset at '%s', and this build cannot regenerate it. Rebuild it where a graph backend runs and commit the updated asset; %s
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXModuleGenerator.cpp:851`
<!-- generated:end DFX5107 -->

**原因。** `.dfm` 源码与它提交进来的资产已经不一致，而这次构建没有图后端可以重新生成。与 DFX5100 分开，是因为补救办法不同：资产是有的，只是过期了。

**修复。** 去一台后端跑得起来的引擎上重建这个模块，并提交更新后的资产。消息后半段点名的是没通过的那项检查——如果你本来预期这台引擎能生成，那就是要修的地方。

<a id="dfx5109"></a>

## DFX5109

<!-- generated:begin DFX5109 -->
**严重性** 错误

**消息**

```
'%s' references '%s', which does not exist. Create the asset before building (a renderer built against a missing asset renders nothing), or fix the path.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:1788`
<!-- generated:end DFX5109 -->

**原因。** 渲染器引用了无法在此项目中解析的资产。

**修复。** 检查挂载点和对象名称。在系统之前构建任何依赖的材质或网格体。

<a id="dfx5200"></a>

## DFX5200

<!-- generated:begin DFX5200 -->
**严重性** 错误

**消息**

```
Multiple OnEvent blocks in '%s' need distinct nonzero Id values. Check the handler at line %d.
```

**触发位置** `Source/DreamFX/Private/Parser/DreamFXParser.cpp:1311`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2380`
<!-- generated:end DFX5200 -->

**原因。** 同一发射器上的两个或更多处理程序缺少互不相同的非零标识。

**修复。** 为每个 OnEvent 块指定显式且稳定的 Id。编辑资产时保留现有已导出的 ID。

<a id="dfx5201"></a>

## DFX5201

<!-- generated:begin DFX5201 -->
**严重性** 错误

**消息**

```
Emitter '%s' cannot receive event '%s' from undeclared emitter '%s'.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2461`
<!-- generated:end DFX5201 -->

**原因。** 某个事件引用了源组合后不存在的发射器。

**修复。** 使用准确的最终发射器别名。重命名生产者时更新事件源。当发射器依赖同级发射器时，导出整个系统。

<a id="dfx5202"></a>

## DFX5202

<!-- generated:begin DFX5202 -->
**严重性** 错误

**消息**

```
Cannot reuse the module order in '%s'. %s
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:4405`
<!-- generated:end DFX5202 -->

**原因。** 请求的模块顺序无法安全地应用到当前栈。别名、脚本、版本或参数映射链接已发生变化。

**修复。** 检查指定的调用及其连接。为每次调用使用不同的别名，并在无法复用时允许回退到正常的完整重建。

<a id="dfx5203"></a>

## DFX5203

<!-- generated:begin DFX5203 -->
**严重性** 错误

**消息**

```
Emitter '%s' contains event '%s' with id %s not owned by this source. Review the original source and export the owning system before replacing its event group.
```

**触发位置** `Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:3371`
<!-- generated:end DFX5203 -->

**原因。** 替换此事件组会移除某个处理程序，而源及其先前的计划并不拥有该处理程序。

**修复。** 导出并检查现有的系统。在对应的声明上保留原始处理程序 ID。在再次尝试重建之前解决原生更改。

<a id="dfx5204"></a>

## DFX5204

<!-- generated:begin DFX5204 -->
**严重性** 错误

**消息**

```
(built at runtime)
```

**触发位置** `Source/DreamFXEditor/Private/Decompiler/DreamFXDecompiler.cpp:2254`、`Source/DreamFXEditor/Private/Decompiler/DreamFXDecompiler.cpp:2582`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:2184`、`Source/DreamFXEditor/Private/Generation/DreamFXGenerator.cpp:3323`
<!-- generated:end DFX5204 -->

**原因。** 事件脚本或其输出图无法与其所属发射器上的唯一使用 ID 匹配。

**修复。** 在 Niagara 中检查指定的处理程序、其脚本以及匹配的输出节点。在导出或重建之前修复缺失或重复的标识。

