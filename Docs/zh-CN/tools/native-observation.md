<a id="compile-and-inspect-frames"></a>

# 编译并检查帧

全部三种操作都接受现有 Niagara 系统的确切挂载路径。它们使用私有副本。原始资源可以是脏的。工作台的临时调优覆盖与实时资源相互独立。默认验证模式为 `cpu`。

```json
{"action":"compile","asset":"/DreamFX/Samples/NS_DreamFXGpuSmoke.NS_DreamFXGpuSmoke","validation":"strictGpu"}
```

读取 `compileReport` 以获取 VM、转换、ShaderMap、材质和诊断证据。仅编译成功会使帧状态停留在 `NotRun`。严格的 GPU 请求需要已启用的计算发射器以及受支持的图形 RHI。参见 [GPU 验证](gpu-validation.md) 了解失败和恢复行为。

<a id="inspect-an-animated-burst"></a>

## 检查动画爆发

```json
{"action":"preview","asset":"/DreamFX/CheatSheet/NS_CheatSheetSparks.NS_CheatSheetSparks"}
```

帧检查使用固定相机，距离为 600，水平视场角为 45°，yaw 为 180°，pitch 为 −10°。它使用种子偏移 42，以 60 Hz 步进，并从第 2 到第 24 个 tick 中每隔一个 tick 采样一次，分辨率为 448 × 252。它记录相对于空视图的可见像素数。全空白和冻结的序列无法确立可通过的预览。对于更大的场景或启动更晚的效果，请使用 [捕获驱动](capture.md) 调整相机和持续时间。

<a id="compare-the-same-effect-across-assets"></a>

## 跨资源比较同一效果

```json
{"action":"visualDiff","asset":"/Game/Tests/NS_SparksCandidate.NS_SparksCandidate","reference":"/Game/Tests/NS_SparksOriginal.NS_SparksOriginal","saveFrames":true}
```

项目关闭时，请使用新的输出文件名。渲染开关和写入权限相互独立。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 native comparison.json -Out result.json -RenderNative -Apply
```

默认仅保存在内存中。`saveFrames: true` 在驱动上需要 `-Apply`，或在文件 Bridge 和编辑器库上需要 `nativeApply: true`。它在 `Saved/DreamFX/Observations` 下创建一个新目录并返回其路径。调用方无法重定向它。[DreamMCP](dreammcp.md) 操作仅接受内存检查。运行中的编辑器拥有当前 RHI 帧。GPU 序列请使用离屏 commandlet。编辑器和 commandlet 的结果记录不同的视图类型，必须分别比较。编辑器查询在采样前会等待材质编译，这可能延迟首次响应。在第一个作业运行期间不要提交第二个作业。

参考对象在两个独立的世界中模拟两次，然后候选对象模拟一次。稳定比较要求对照重放中的 RGB 采样完全相等。`baselineReplay` 和 `comparison` 给出第一个不同的帧、通道误差总和最大的帧，以及逐帧的计数和误差。结果为 `exact` 仅指这些采样帧。`different`、`blank`、`frozen`、`inconclusive`、`compileFailed` 和 `unavailable` 是不成功的结果。使用 [visual-diff](visual-regression.md) 审阅已保存的捕获，以获取阈值和放大的差异。
