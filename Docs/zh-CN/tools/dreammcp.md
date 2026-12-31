<a id="dreammcp-for-dreamfx"></a>

# 面向 DreamFX 的 DreamMCP

`dream_fx` 工具使用协议 1。其 [清单](../../../Resources/DreamMCP.json) 描述了支持的操作和参数类型。编辑器插件负责 Niagara 操作。它在同一编辑器进程中使用 Unreal 的 HTTPServer 和 [原生 Bridge 调度器](native-bridge.md)。

<a id="connect-an-editor"></a>

## 连接编辑器

该端点**默认处于关闭状态**。使用 `-DreamFXMCP` 启动受信任项目可启用读取和预览操作。仅在打算进行经过审查的写入时才添加 `-DreamFXMCPWrite`。`-NoDreamMCP` 和 `-NoDreamFXEditor` 会覆盖这些开关。普通命令小程序不会启动监听器。显式请求的 `-DreamMCPHost` 可以响应读取和预览，但拒绝所有写入，即使写开关已启用。

使用本地 DreamMCP 客户端检查 `dream_workspace` 和 `dream_fx` 帮助。该客户端会读取 `Saved/DreamMCP/fx.json`。请将此发现文件保密。它包含一个每进程令牌。不要打印它、提交它，也不要将其附加到错误报告中。监听器默认使用端口 47800 上的回环地址，或提供的 `-DreamMCPPort=<port>`；如果第一个端口被占用，最多再使用 15 个额外端口。非回环监听器设置、非本地对等方、不带令牌的请求以及携带 Origin 标头的请求都会被拒绝。如果需要调用方提供的令牌，请优先使用 `DREAM_MCP_TOKEN`，而不是命令行凭据。

第一个活跃的 DreamFX 端点掌管该项目的发现记录。第二个编辑器或宿主不会改动该记录。启动替代端点之前，请先关闭掌管该记录的端点。正常关闭只会移除 PID 和随机实例 ID 均匹配的记录。如果宿主失去父进程或接受关闭请求，它会在退出前撤销发现记录。引擎退出前和模块关闭时会重试任何未完成的清理。进程被中断可能留下过期记录；一旦所记录的进程不存在，后续启动即可替换该记录。无法识别的记录会阻止启动。

UE HTTPServer 暴露一个进程范围的启动操作。DreamFX 在调用它之前会检查发现所有权并预留其路由。启用该端点还可能启动其他插件注册的监听器。DreamFX 在退出时只移除自己的路由。

<a id="read-and-preview"></a>

## 读取与预览

MCP 操作名称为小写。对于 Bridge 的 `readScope` 使用 `read-scope`，对于 `previewEdit` 使用 `preview-edit`。请求参数放在 `args` 中：

```json
{"action":"outline","args":{"asset":"/Game/FX/NS_Sparks.NS_Sparks","budgetBytes":16384}}
```

对于源，提供使用正斜杠的项目相对路径，例如 `Plugins/DreamFX/DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs`。文件必须位于已配置的 DreamFX 源根目录中。端点会对经过验证的项目路径解析一次，包括 Unreal 使用相对于引擎的项目目录时。响应会保留项目相对文件名，包括选定的原生保存上的 `backupManifest` 和 `recoveryDirectory`。插件源为只读。由一个编辑器返回的作用域和修订必须留在同一个编辑器中。

- `capabilities` 报告引擎能力。HTTP hello 响应会分别报告 `mode`、`render`、`busy`、`writesEnabled` 以及可用的操作名称。
- `outline`、`read-scope` 和 `preview-edit` 使用与 [原生请求](native-bridge.md) 相同的字段。查看 `data.native` 以获取它们的结果。
- `schema` 读取精确范围，包括带类型的输入以及普通栈上的当前静态开关。
- `compile`、`preview` 和 `visual-diff` 接受现有的 `asset`，以及可选的 `validation`（取值为 `cpu` 或 `strictGpu`）。`visual-diff` 还接受 `reference`。图形检查需要渲染主机。这些调用无法保存帧。参见[帧检查](native-observation.md)。
- `apply-edit`、`undo-edit`、`redo-edit`、`save-selected` 和 `review-mirror` 在启用写入的编辑器上均需要 `nativeApply: true`。它们各自仍会检查自己的目标、选择与审阅要求。空选择无效。被拒绝的保存可能带有来自较早编辑的 `pendingSave: true`。只有创建该事务的操作才会在 `writes` 中报告该内存写入。镜像仅写入专用的审阅树。HTTP 接口无法运行旧版构建、调用 Adopt、重定向输出或批准有损重建。

<a id="outline-pagination"></a>

### 大纲分页

默认的 `budgetBytes` 为 16384（范围 1024 到 1048576）。它涵盖一次成功的 outline 作业轮询的完整 UTF-8 JSON 正文，包括回显的调用 ID 和协议信封。HTTP 标头单独计算。如果存在 `data.native.nextOffset`，请读取它，保持相同的目标和范围，并将该数字用作下一次的 `offset`。合并分页前，请检查修订版本是否仍然匹配。每一页都包含完整的行。如果信封和单行无法容纳，请缩短 ID 或提高预算。不会跳过任何内容。

<a id="diagnose-a-connection"></a>

## 诊断连接

需要身份验证的路由位于 `/dream/fx` 下。直连协议客户端会先发送 `GET /hello`，然后发送 `POST /call`，其中带有一个唯一字符串 `id`，以及 `action` 和 `args`。202 响应表示作业已排队。轮询 `GET /jobs/<job>`。`POST /jobs/<job>/cancel` 可取消已排队的工作。正在运行的编辑器操作在游戏线程上是同步的，无法中断。一次只运行一个作业，该端点会在内存中保留最近八条结果。超时并不能证明失败。在决定是否重试之前，先检查该作业并重新读取状态。`POST /shutdown` 仅对空闲主机有效。编辑器始终会拒绝它。

已完成的任务包含 `result.ok`、`outcome`、`reason`、`summary`、`diagnostics`、`writes`、`artifacts`、`data` 和 `next`。Bridge 封装位于 `data` 中。未知操作返回 404，格式错误的调用返回 400，被禁用的写入或繁忙的会话返回 409。被拒绝的操作绝不会回退到文件邮箱，也不会启动第二个进程。不需要 WebSocket，也不需要专用的 DreamFX host commandlet。
