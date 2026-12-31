---
title: 测量大型源码读取
description: 生成可重复的三发射器系统，并将大纲页面与同一次会话中的完整读取进行比较。
---

<a id="measure-a-large-system-s05"></a>

# 测量大型系统（S05）

在插件检出目录中使用 Python 3.9 或更高版本运行这些命令。该工具只使用标准库，从不启动 Unreal。离线测试使用合成响应。

```powershell
python -B Tests/Tools/test_native_s05.py
python -B Tests/Tools/native_s05.py generate <DisposableHost>/DreamSource/FX/NativeS05
```

在[隔离主机](../../../Tools/TestHost/README.md)中使用新的源码目录和未使用的 `/Game/NativeS05` 包前缀。在生成或构建之前关闭编辑器。生成器会拒绝已存在的目录。它复用[速查表](../cheatsheet.md)中的模块调用。共享发射器同时提供父发射器和本地副本。子项覆盖 `SparkSpeed`，并添加第三个发射器 `Sparks`，其中在单个 HLSL 表达式中包含一个 512 项的 alpha 渐变。将生成器打印的源码和 HLSL 大小与所测试的提交一并记录。

1. 在编辑器关闭的情况下，使用 `-Force` 通过[驱动程序](headless-compilation.md)先构建 `NS_S05Parent.dfs`，再构建 `NS_S05Child.dfs`。分别记录它们的时间、UE 调用、包变更和诊断信息。遇到安全拒绝时停止。对于增量测量，只修改子项速度，并记录哪些包发生了变更。
2. 打开该主机。使用同一编辑器会话和未更改的源码缓冲区，请求子项的根大纲以及完整的根 `readScope`。用唯一的名称保存完全一致的 UTF-8 大纲请求、大纲响应和完整响应。每个响应可以是载荷，也可以是包含单个作用域载荷的 Bridge 封装。保持序列化方式一致。对于多页大纲，针对每个新的请求和响应重复测量，直到 `nextOffset` 消失。
3. 测量每一页，将冷运行和热运行分开记录。

```powershell
python -B Tests/Tools/native_s05.py measure request.json outline.json scope.json
```

该预算适用于所提供的整个大纲文件，包括任何封装、BOM、空白和非 ASCII 文本。默认值为 16,384 字节。使用 `--budget N` 可测量其他限制。退出码 1 表示该页超出了预算。退出码 2 表示输入无效、修订版本不匹配、响应失败或缺少完整的表达式。退出码 0 仅确认该页的大小和内容检查。单独计量 UE 调用时间。

对于冲突测试，在读取后一次只编辑一个输入。尝试脏缓冲区、父级默认值、共享发射器和编辑器重新连接。记录旧编辑被拒绝的情况，确认没有第二个写入者更改文件，然后重新读取并再次预览。保留原始响应作为证据。字节计数器无法确定冲突处理、编译、渲染输出或包安全性。

<a id="check-the-entire-dreammcp-response"></a>

## 检查完整的 DreamMCP 响应

保留来自单次只读会话的原始 UTF-8 响应体。将根 `read-scope` 请求和已完成的任务保存为 `full.request.json` 和 `full.response.json`。将每个根 `outline` 请求和已完成的任务依次保存为 `outline0.request.json`、`outline0.response.json`，然后是 `outline1.*`，依此类推。使用对最终任务轮询的响应。不要包含标头或凭据。逐字节保留响应体。不要对其进行美化或解包。

```powershell
python -B Tests/Tools/native_s05.py jobs <directory>
```

此检查会拒绝损坏的续页、重复的行、不完整的根、不匹配的请求 ID 或修订版本，以及超过 16,384 字节的页面。完整读取允许超出该预算。大纲可减小每次调用的响应大小。分页仍会使编辑器为每一页解析输入并计算其指纹。
