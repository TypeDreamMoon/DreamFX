<a id="offline-native-requests"></a>

# 离线原生请求

使用 `dfx.ps1 native` 检查已关闭的 Windows 项目中的已保存资源。使用前请先重新构建插件。驱动程序会检查活动的 Unreal 进程，并拒绝同一项目或未知项目。请使用常规的 `.uproject` 文件。该检查会解析目录联接，并将共享同一项目目录的描述符视为同一主机。在完成之前请保持该主机处于保留状态。对于带有未保存编辑的实时会话，请使用编辑器桥接。

在项目目录中，将请求放入一个 JSON 文件，并在现有目录中选择一个全新的结果文件名。例如，要检查已保存的 GPU 冒烟测试示例，请将以下内容放入 `request.json` 中。

```json
{"action":"outline","asset":"/DreamFX/Samples/NS_DreamFXGpuSmoke"}
```

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native request.json -Out result.json
```

使用 `-Project` 和 `-Engine` 显式选择主机。驱动程序会基于当前目录解析这两个 JSON 路径，并使用 `-run=DreamFXNative -RequestFile=<absolute-path> -ResultFile=<absolute-path>` 启动单个 Null RHI commandlet。缺少入口点会导致请求失败。不会自动重试。

对于图形请求，请添加 `-RenderNative`。它会将 Null RHI 替换为 D3D12，并启用离屏 commandlet 渲染。它不会授权保存文件或编辑资源。请在配备受支持 GPU 的机器上使用活动的图形会话。

有关输入字段和结果检查，请参阅[操作指南](native-editing.md)。当同时提供 `saveFrames` 和 `-Apply` 时，[帧比较](native-observation.md) 可以在已关闭的主机上保存一组 PNG 文件。

<a id="write-permission"></a>

## 写入权限

每次调用默认只读。仅在明确授权写入时才添加 `-Apply`。它会将 `-NativeApply` 传递给 commandlet。所请求的操作仍必须支持写入，并满足其审核和修订检查。请保持[重建安全](build-safety.md) 生效。发生冲突时，请重新读取并查看更改，然后再提交新的请求。

<a id="results"></a>

## 结果

驱动程序需要匹配的 commandlet 完成记录、成功的进程判定结果，以及一个包含布尔值 `ok: true` 和 `result` 对象的 JSON 对象。请读取该文件以了解详情。请求失败时，控制台会打印响应路径和 `error` 字符串。结果缺失或格式错误，或者 `ok: false` 会导致非零退出码。原始响应会保留在磁盘上以供检查。每次后续尝试都应选择新路径，包括失败之后。使用 `-Raw` 获取完整的引擎输出。

`Tests/Tools/Test-DriverModes.ps1` 用模拟的 commandlet 覆盖该驱动程序。它不会编译或执行 Unreal。
