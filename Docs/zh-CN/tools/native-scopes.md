<a id="inspect-an-existing-niagara-system"></a>

# 检查现有 Niagara 系统

在游戏线程上使用编辑器服务 `UE::DreamFX::Editor::RunNativeScope`。将 `asset` 指向一个完整的系统对象路径。读取器优先使用已加载的对象，包括未保存的编辑。冷读取可能会加载现有包及其依赖项。它不会创建编辑器视图模型、运行反编译器、物化脚本、接管资产、构建或保存该资产。

```json
{"action":"outline","asset":"/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks","budgetBytes":16384}
```

- 检查 `managed`、`dirty`、`source` 以及任何 `readOnlyReason`。托管系统仍由源所有。
- 如果 `diskBlocked` 指出[包修订冲突](package-revisions.md)，请在重新加载前保留两个版本。可编辑草稿可能仍然可用。
- `scopes` 的每个条目都有一个 `scope`、`kind`、`name` 和不透明的 `revision`。可选的 `scope` 请求字段将大纲限制到一个子树。
- 当 `truncated` 为 true 时，在下一次调用中将 `nextOffset` 作为 `offset` 发送。如果根修订发生变化，请重新开始。紧凑 JSON 结果预算范围为 1024 到 1048576 字节。CLI、file Bridge 和 DreamMCP 将完整的 JSON 结果信封也计入该限制。读取器仍会为每一页遍历整个系统。
- 使用 `readScope` 和返回的地址读取该行的完整 `detail`。唯一的短名称也可用于读取。有歧义时返回 `candidates`。切勿将数组位置持久化为地址。

```json
{"action":"readScope","asset":"/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks","scope":"Gravity"}
```

该清单涵盖可编辑的反射设置、用户参数、发射器句柄、包括事件和阶段使用 ID 的堆栈脚本、参数映射链上的函数调用、覆盖引脚、快速迭代输入、自定义 HLSL 和渲染器。快速迭代值可能被某个引脚遮蔽。在解释它之前先读取引脚。对象值参数包含其存储类型和已加载引用。此清单用于导航和冲突检查。它无法重建任意系统。

修订范围限定于一个项目和一次编辑器会话。其输入包括已加载对象、**所有**行的已检查状态、图和引脚数据、包脏状态、包括包附属文件的磁盘内容、内嵌曲线、私有图以及直接引用的模块、Effect Type 和父包。响应预算和显示偏移从不计入修订。选定行之外的更改可能使其失效。发生冲突、编辑器重启、重新加载或图重建后，请重新读取。

构建插件的 CheatSheet 示例后，运行 `DreamFX.Native.Scopes.Read` 和 `DreamFX.Native.Scopes.Conflicts`。后者在一个私有测试夹具上复制一个渲染器，并且仅更改一段较长 HLSL 主体的末尾。

<a id="review-one-gravity-literal-on-a-draft"></a>

## 在草稿上审查一个 Gravity 字面量

对于非托管系统，读取现有 GravityForce `Gravity` 输入的**完整**地址。只有已启用且没有继承发射器或覆盖引脚的内置 CPU 粒子更新模块才符合条件。`editable` 用于标识候选对象。预览会解析实时架构，并在进行更改之前在单独的瞬态系统上检查当前字面量。它会检查任何依赖的插值生成存储，强制进行 VM 编译并回读该值。它不验证 GPU 着色器或渲染后的外观。

1. 使用 `asset`、完整的 `scope`、`revision` 以及一个像 `"(0, 0, -450)"` 这样的 `value` 字符串发送 `previewEdit`。默认的 `target` 是 `"transient"`。
2. 审查 `oldValue`、`newValue`、`target` 和 `draftCompile`。成功的审查在同一会话中有效期为五分钟。对该资产的新预览会取代先前的审查。
3. 使用相同的请求字段、返回的 `reviewId` 以及恰好包含完整作用域字符串的 `selected` 发送 `applyEdit`。验证会重复执行。该标识符在应用前被消耗。
4. 最新应用的草稿可在 `draftAsset` 处获取，直到应用另一草稿或编辑器退出。使用 `readScope` 对它进行检查，以查看结果。原始对象保留其值和脏状态。

`DreamFX.Native.Scopes.Draft` 会演练一个隔离且已处于脏状态的副本、无效值、过期请求、更改后的选择、重复投递以及草稿回读。

<a id="apply-one-explicit-native-transaction"></a>

## 应用一个显式原生事务

若要对实际资产进行内存内编辑，请在预览请求和应用请求**两者**中都指定 `target: "native"`。这仅限于空闲编辑器中的一个现有、已完全加载、可写、仅使用 CPU 的 `/Game/` 系统。该包必须只有一个资产，并且没有任何现有的未保存编辑。在启用快速迭代的情况下于 Niagara 中打开它，并等待 VM 达到最新状态。由源所有的资产、命令小程序、PIE、嵌套事务和烘焙的快速迭代均会被拒绝。

应用步骤会重复草稿检查，检查同一编辑器实例，仅在限定作用域的 Undo 事务中修改脚本存储，并比较其他已检查行。它返回 `transactionId`、更新后的 `revision` 和 `pendingSave`。使用编辑器的 Undo 和 Redo 控件，并在任一操作后再次读取。该服务从不撤销任意先前的事务。验证失败时仅恢复仍由该操作拥有的值。如果无法证明确已恢复，请在继续前检查未保存的系统。

在隔离的编辑器测试宿主中运行 `DreamFX.Native.Scopes.Transaction`。它使用唯一的临时项目包，并在调用 Undo 或 Redo 之前检查其自身的事务 ID 位于栈顶。

<a id="save-only-the-reviewed-asset"></a>

## 仅保存已审查的资产

在显式原生应用之后，使用相同的 `asset` 和 `scope`、**应用后**的 `revision` 以及包含该单个**资产对象路径**的 `selected` 请求 `saveSelected`。未选择、空数组或超过一项都会失败。保存会检查此编辑器会话中的待处理操作、同一个资产编辑器、当前包内容以及其他已记录状态。其中包括包级元数据、逐对象元数据以及 Niagara 编辑器对象的持久字段，例如播放范围和堆栈注释。应用后美术人员的编辑可能会改变修订，即使该包已经处于脏状态。过期的保存会在创建存档之前被拒绝，并保留未保存的工作。在 Niagara 中审查当前资产。不存在全部保存的回退方案。

保存前，经过验证的原始版本会放入[恢复归档](recovery.md)。成功时，响应包含 `backupManifest`、`recoveryDirectory`、`saved`、`dirty`、`pendingSave` 和新的修订版本。归档标识符并不授予重建权限。保存失败会使内存中的值保持为脏状态。如果 `manualRecovery` 为真或恢复证据不完整，请先检查这两个版本，再采取任何操作。保存后验证错误可能返回 `saved: true`。切勿假定错误意味着文件未更改。使用离线恢复工具前，请关闭编辑器。
