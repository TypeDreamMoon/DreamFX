<a id="standalone-emitters-and-functions"></a>

# 独立发射器与函数

`.dfe` 仍然是一个源片段。普通的 `Emitter ... from "Fragment.dfe"` 会把它的声明复制到系统中，不会创建发射器包。需要共享时，请显式使用 `standaloneCreate` 创建原生资产。在需要实时 Niagara 父级的每个使用方中，使用 [`inherits`](../language/native-emitter-inheritance.md)。

<a id="create-an-emitter"></a>

## 创建发射器

向原生操作调度器提交单个 JSON 请求。如果需要重建，请将该请求与项目源文件保存在一起。声明属于此请求。该操作不会接管资产，也不会注册源监视器。

```json
{
  "action": "standaloneCreate",
  "kind": "Emitter",
  "asset": "/Game/FX/NE_Shared",
  "version": "eedb1a934fb34f009ba72a456626f811",
  "declaration": {
    "dfe": "Emitter(Name=\"Shared\",Root=\"Game\"){Settings={LocalSpace=true; Determinism=true; RandomSeed=71;} ParticleSpawn={float Particles.SharedMarker=2.0;} SpriteRenderer Card {}}"
  }
}
```

- `asset` 是 `/Game/` 下的新长包名。最后一段是原生资产名称和发射器别名。内联片段的 `Name` 是源标签。它从不选择其他输出。
- `version` 是新资产单个公开版本的非零 GUID。重建到干净的主机时请保留此 GUID。更改它会使固定到先前版本的使用方失效。
- 对于派生自另一个原生发射器的发射器，请将 `parent` 和 `parentVersion` 一起添加到 **declaration**。提供完整对象路径（例如 `/Game/FX/NE_Base.NE_Base`）及其精确的版本 GUID。先保存父级。整个祖先链必须可用、干净且已合并。
- 对于模块调用，请在 `declaration.scripts` 中逐一列出每个精确的公共脚本**对象路径**。包括解析后图中仍然存在的动态输入和继承调用。当特定脚本修订版本很重要时，使用常规的源版本固定。缺失、未使用或重复的条目会导致请求失败。赋值节点保留其本地生成的脚本。
- 该片段会在新的瞬态系统中编译。Handle `Enabled`、系统 `User.*` 绑定、事件、模拟阶段、私有 Scratch Pad 以及带引号的属性或参数值不在此创建路径内。请将这些效果保留在其所属系统中。独立发射器构建不提供 GPU 渲染或模拟等价性的单独证明。

为每个使用方使用不同的 `System(Name=...)`。这两个声明共享同一个原生父级，而只有第二个更改了局部空间。

```dfs
System(Name="FX/NS_First",Root="Game")
{
    Emitter Sparks inherits "/Game/FX/NE_Shared.NE_Shared" version "eedb1a934fb34f009ba72a456626f811" {}
}
```

```dfs
System(Name="FX/NS_Second",Root="Game")
{
    Emitter Sparks inherits "/Game/FX/NE_Shared.NE_Shared" version "eedb1a934fb34f009ba72a456626f811"
    {
        Settings = { LocalSpace=false; }
    }
}
```

<a id="create-a-function"></a>

## 创建函数

```json
{
  "action": "standaloneCreate",
  "kind": "Function",
  "asset": "/Game/FX/NF_Product",
  "version": "805fa269adb84390bdb7346b9157139d",
  "declaration": { "operation": "Multiply", "type": "float" }
}
```

结果是一个具有 **Function** 用法的 Niagara 脚本。数值形式将两个必需输入 `A`、`B` 连接到原生 `Add`、`Subtract` 或 `Multiply` 操作以及 `Result` 输出。为所有三个端口选择 `float` 或 `Vector`（三个分量）。这使现有的 `.dfm` 模块和动态输入构建保持不变。

或者，在 `declaration` 内**仅**提供 `scriptGraph`。使用来自独立函数读取的完整图文档。它必须满足 `owner` 等于 `standalone`、`usage` 等于 `Function`、`canRestore` 为 true，且没有间隙，也没有私有或外部内容引用。图解码器会验证并重新编译一个新脚本，然后比较图。[图支持](scratch-graphs.md) 可以独立于数值编写而变化。包含不受支持节点的图仍可读取。

<a id="inspect-and-recover"></a>

## 检查与恢复

```json
{
  "action": "standaloneRead",
  "kind": "Emitter",
  "asset": "/Game/FX/NE_Shared"
}
```

读取会返回公开版本、版本计数、对象路径、脏标记和原生事实。发射器读取在存在父级时会包含父级标识，以及仅用于检查的 `stackGraph`。对于函数，检查 `scriptGraph`，包括其间隙。摘要无法重现完整资产或历史版本。读取从不批准替换。

创建会在编译前后检查内存和磁盘。已存在的目标始终会阻止请求，包括未保存的资产。任何 force 标志都不授权替换。在项目中保持只有一个包写入者处于活动状态。每次成功的创建都会保存一个包，并返回 `saved`、`inputDigest` 以及直接脚本和父链依赖指纹。这些是输入记录，而非手工编辑基线。请将构建回执与请求保存在一起。它们不会为每个传递材质、着色器包含文件或平台设置生成指纹。

如果创建失败，请停止依赖构建。更正声明，并仅在一个未使用的目标处重试。在选择新路径之前，检查失败保存留下的任何文件。现有的父级和使用方仍为独立资产。回滚时，请通过其常规的经审核构建工作流恢复先前的使用方引用。关于现有生成的系统，请参见 [build safety](build-safety.md)。

<a id="verification"></a>

## 验证

在隔离的测试主机中运行 `DreamFX.Native.Standalone`。这些测试要求在重新加载已保存的包之前进行实际卸载。它们检查图连线、所有者与版本拒绝、恢复、私有图隔离、脏父级保护、具有不同覆盖的两个使用方，以及 `from` 的仅源行为。分别检查该运行发现的测试和完成的测试。
