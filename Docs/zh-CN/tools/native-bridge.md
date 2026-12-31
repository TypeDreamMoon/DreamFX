<a id="native-actions-in-the-running-editor"></a>

# 在运行中的编辑器中执行原生操作

使用[文件 Bridge](editor-integration.md#the-bridge)，或在游戏线程上调用 DreamFX 编辑器库中的 **Execute Request**。两者返回相同的 JSON。文件传输需要 `protocol: 1`。使用全新的、文件名安全的 `requestId`，先将请求写入临时文件，再将其重命名为 `Requests/<requestId>.json`。在做任何其他事情之前，先检查匹配的响应。超时会使结果未知。再次尝试写入前，重新读取目标。

对于可选的 [DreamMCP 端点](dreammcp.md)，使用小写的操作名称，并在 `data` 下读取相同的响应。

<a id="read-a-system"></a>

## 读取系统

对于编辑器中已存在的系统，请替换为其对象路径。

```json
{"protocol":1,"requestId":"scan-1","action":"outline","asset":"/Game/FX/NS_Sparks.NS_Sparks","budgetBytes":16384,"offset":0}
```

响应包含 `ok`、`message`、`diagnostics`、`durationMs`、`protocol` 和 `requestId`。即使服务错误带有详细信息，原生服务结果仍在 `native` 中。先检查 `ok`。要翻到另一页，在存在时使用 `native.nextOffset`。从 `native.scopes` 的某一行中复制准确的 `scope`。行的摘要仅用于导航。

```python
import json
import unreal

def request(**fields):
    raw = unreal.DreamFXEditorLibrary.execute_request(json.dumps(fields))
    reply = json.loads(raw)
    if not reply["ok"]:
        raise RuntimeError(reply["message"], reply.get("native"))
    return reply["native"]

system = "/Game/FX/NS_Sparks.NS_Sparks"
page = request(action="outline", asset=system)
row = page["scopes"][0]  # inspect a row, then choose the exact input before editing
detail = request(action="readScope", asset=system, scope=row["scope"])
print(detail["revision"], detail)
```

对于源代码读取，提供 `source`（一个 .dfs 路径）而非 `asset`。对于未保存的源代码，在每次请求中同时发送 `buffer`（完整文本）和 `bufferRevision`。Bridge 完整保留作用域地址、修订版本、缓冲区和结构化错误。原生结果不会改动构建诊断表。

<a id="request-compiler-evidence"></a>

## 请求编译器证据

单个 `build` 请求接受 `sourceFile`，即一个 .dfs 文件的路径。它可以保存生成的包。要要求真实的 GPU 验证，请包含 `"strictGpu": true`。严格模式会拒绝 `verify`、批处理作用域和其他文件类型。它需要渲染 RHI 以及至少一个已启用的 GPU 发射器。检查响应的 `compile` 对象中的 `cpuVm`、`gpuTranslation`、`shaderMap`、`rhi`、`target` 以及各个脚本结果。缺失的报告或被标记为 `NotRun` 的阶段不会为该阶段提供任何证据。编译成功仍需要单独的帧捕获来进行视觉验证。

<a id="review-and-commit-one-change"></a>

## 审查并提交一项更改

1. 读取准确的输入。将其 `scope`、`revision`、相同的目标以及 DreamFXLang 字面量语法中的字符串 `value` 传递给 `previewEdit`。对于针对非托管资产事务的审查，使用 `target: "native"`。检查旧值和建议值。对于未保存的缓冲区，请在此停止，并在拥有该缓冲区的客户端中应用返回的替换内容。缓冲区预览没有磁盘审批。否则保留返回的 `reviewId`。
2. 仅在获得批准后，使用相同的字段、审查 ID、`selected: ["<exact scope>"]` 和 JSON 布尔值 `nativeApply: true` 提交 `applyEdit`。修订版本发生变化时，需要重新读取并审查。
3. 对非托管资产的更改可能会在内存中保持未保存状态。要保存它，请使用相同的资产和作用域、新修订版本、仅包含资产路径的 `selected` 以及 `nativeApply: true` 提交 `saveSelected`。对于原生事务，使用编辑器的 Undo。对于受支持的源代码编辑，使用 `undoEdit` 或 `redoEdit`，并提供当前源代码、作用域、审查 ID、修订版本、所选作用域和显式写入标志。

每次原生写入（包括 `reviewMirror`）都需要 `nativeApply: true`。此标志不会批准数据丢失、绕过审查或将读取变为写入。旧版命令保留其自身的写入语义。例如，`pull` 要求 `apply` 为 JSON 布尔值，并要求任何提供的 `text` 缓冲区为字符串。无效的缓冲区无法选择磁盘模式。
