<a id="system-and-emitter-settings"></a>

# 系统和发射器设置

构建规划器、导出器和源码回写共用同一份允许键列表。只有该列表中的名称才能寻址 Niagara 字段。诸如 `bLocalSpace` 这样的原生拼写或整个 `Platforms` 数据块都会被拒绝。`ModulePaths` 单独配置生成器。渲染器块使用渲染器类的 schema。

* 系统从其类默认值开始。声明的 `FixedBounds` 框会启用 `UseFixedBounds`，除非源码显式给出该开关。已存储的框若开关关闭，会同时导出该框和关闭的开关。
* 普通发射器从全新的探测对象开始。带有 `inherits` 的子级使用其带版本的原生父级。即使显式的子级值等于普通默认值，只要它不同于父级，仍会导出。
* 被禁用的控件仍可持有值。导出会保留未激活的种子、固定 tick 间隔和非默认的发射器框，包括动态边界。发射器框不会改变 `CalculateBoundsMode`。
* `Enabled` 寻址发射器句柄。`QualityLevelMask` 仅寻址 `Platforms.QualityLevelMask`。使用 `PlatformSet` 表示整个选择。
* 导出和回写使用 `CPU`、`GPU`、`Fixed`、`Automatic` 和 `Manual` 作为原生枚举标记的别名。旧的标记仍被接受。

在测试宿主中运行 `DreamFX.Native.Settings`，以检查字段拼写、被禁用的控件和原生继承。独立的资产事实遍历是另一项检查。

<a id="inspect-the-current-engine"></a>

## 检查当前引擎

将 `{"action":"settingsSchema","scope":"all"}` 发送到编辑器服务。可选的 `scope` 接受 `system`、`emitter` 或 `all`。此读取使用已加载的类型。它不会创建探测对象、读取包或更改资产。

* `engine`、`counts` 和 `fields` 标识此构建和清单。清单包括系统属性、带版本的发射器数据和发射器句柄。它会展开已注册的嵌套路径，例如质量掩码。
* 每个字段都带有其原生 `owner`、`path`、`status`、`canExport` 和 `canGenerate`。已映射的字段包含源码中的 `name`、`kind` 和 `defaultPolicy`，以及适用的枚举别名和隐含开关。当引擎提供原生表达式时，`EditCondition` 即为该表达式。
* 状态为 `roundTrip`、`readOnly`、`generateOnly`、`excluded` 或 `unclassified`。计数描述的是可用映射，而不是构建或模拟的结果。检查 `reason` 可了解被排除或未分类的字段。反射数据缺失或不兼容的已注册路径也会增加 `incompatibleMappings`。新发现的属性绝不会授予写访问权限。

<a id="reflected-settings-on-ue-58"></a>

## UE 5.8 上的反射设置

```cpp
Settings = {
    SupportLargeWorldCoordinates = false;
    OverrideCastShadow = false;
    CastShadow = true;
}
Emitter Motes {
    Settings = { Importance = Critical; }
}
```

这两个影子字段相互独立。关闭覆盖时，存储的转换值会被保留，而不会打开覆盖。这对字段在 UE 5.8 上可写。在 UE 5.9 上这对字段为只读，因为编辑 API 在接受依赖值之前会检查之前的开关。非默认值会产生导出缺口，且无法拉取到源码中。`SupportLargeWorldCoordinates` 和 `Importance` 从 UE 5.8 起注册。请对正在运行的引擎使用其报告的原生枚举标记。数字、未知标记和原始 JSON 对象无法设置这些新字段。

导出器会省略等于其类默认值的新支持的系统布尔值。在已保存的资产上，移除某个新设置可能会重置现有值。`reviewImplicitReset` 会标记这些字段。如果重置更改了未声明的事实，常规的[构建安全检查](../tools/build-safety.md)会阻止保存。保留显式声明即可保留预期值。

<a id="platform-selection"></a>

## 平台选择

在 UE 5.8 上，任一 Settings 块中都可以使用有符号 32 位的 `QualityLevelMask` 简写仅更改掩码，或用类型化记录替换整个集合。

```cpp
PlatformSet = platform(
    QualityLevelMask = 31,
    DeviceProfileStates = [
        profile(ProfileName = "Windows", QualityLevelMask = 3, SetQualityLevelMask = 7)
    ],
    CVarConditions = [
        condition(CVarName = "r.ViewDistanceScale", UseMaxFloat = false, MaxFloat = 3.5)
    ]
);
```

每个配置文件中的两个掩码均为无符号 32 位整数。`SetQualityLevelMask` 选择被覆盖的级别。`QualityLevelMask` 在该选择内启用级别。记录会保留顺序和未激活的阈值。CVar 条件描述 Niagara 检查。它们绝不会设置控制台变量。请使用目标项目的配置文件和 CVar 名称。在加载时被项目重定向或列出多次的配置文件无法可靠地重建，因此会被拒绝。

使用 `platform()` 表示原生默认值，包括空的过滤器数组。它还会清除子级上继承的过滤器。单独使用 `QualityLevelMask` 会让继承的过滤器保持不变。同时声明两者是错误的。只有当不会丢失任何配置文件或条件时，导出器才使用简写形式。

只接受 schema 的 `record` 中列出的具名、类型化参数。未知成员、带引号的 JSON 数据块或超出范围的掩码无法进入原生导入器。这些新增内容在 UE 5.9 及更高版本上为只读。现有的发射器掩码保留其独立的写入路径。

<a id="scalability-overrides"></a>

## 可扩展性覆盖

系统和每个发射器各自拥有独立的有序数组。Niagara 使用第一个适用的系统覆盖，因此导出会保留源码顺序和掩码。在 5.8 上，数组拥有完整列表。`[]` 可在原生子级上显式清空它。

```cpp
Settings = {
    OverrideScalabilitySettings = true;
    OverrideAllowCullingForLocalPlayers = false;
    AllowCullingForLocalPlayersOverride = true;
    ScalabilityOverrides = [
        systemOverride(Platforms = platform(QualityLevelMask = 3),
            OverrideDistanceSettings = true, CullByDistance = false, MaxDistance = 750.0,
            VisibilityCulling = visibility(MaxTimeWithoutRender = 4.0),
            BudgetScaling = budget(MaxDistanceScaleByGlobalBudgetUse = ramp(EndY = 0.25)))
    ];
}
Emitter Motes {
    Settings = {
        ScalabilityOverrides = [
            emitterOverride(Platforms = platform(QualityLevelMask = 3),
                OverrideSpawnCountScale = true, ScaleSpawnCount = true, SpawnCountScale = 0.5)
        ];
    }
}
```

开关和值相互独立。即使距离剔除已关闭，上面的距离值仍会保留。系统记录涵盖距离、效果和系统实例限制、可见性、预算缩放和剔除代理。发射器记录涵盖生成数量缩放。省略的参数使用所属原生记录的默认值，包括特定于预算的渐变默认值。源码中不会固化任何活动的机器配置文件或当前质量。

不兼容的记录布局会阻止写入。UE 5.9 及更高版本仅将这些额外字段暴露用于检查。非默认值会产生导出缺口。在编辑记录之前，使用 `settingsSchema` 检查嵌套的参数名称。

在 UE 5.8 写入之后，DreamFX 会直接读取原生记录，并将其与计划的值进行比较。仅修改掩码的编辑还会检查现有过滤器是否保持不变。记录发生变化会使缓存的 Niagara 平台选择失效。若不一致，构建会在保存包之前失败。

<a id="removing-child-overrides"></a>

## 移除子级覆盖

原生子级仅存储其自身的 Settings 声明。更改子级设置的增量构建会先恢复选定的父级版本，再应用其余声明。快速编辑后端会重建受影响的发射器。不支持部分结构编辑的后端会重建系统。普通发射器保持其仅更新设置的路径。

恢复父级可能会更改先前保存的、新源不再指明的值。同样的 `DFX8018` 检查适用于完整保存和增量保存。要保留覆盖项，请在子源中保留其声明。
