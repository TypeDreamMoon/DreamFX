<a id="dreamfx-workbench"></a>

# DreamFX Workbench

打开 **Tools ▸ DreamFX Workbench**。要以现有 Niagara System 开始，请在内容浏览器中右键单击它并选择 **DreamFX ▸ Preview in DreamFX Workbench**。Niagara 系统编辑器在 **DreamFX** 下也有相同的入口。这些菜单需要交互式编辑器集成。

该窗口遵循 Unreal Editor 主题。使用顶部栏中的地球图标，可在当前编辑器会话中仅将工作台在英文和中文之间切换。Tools 菜单和审阅窗口跟随编辑器语言。模板卡片上的插图展示其运动。中央视口运行实际的 Niagara 系统。

<a id="create-a-project-effect"></a>

## 创建项目效果

未打开资产就打开工作台会启动一个私有的 Cinder 预览。在左侧选择任意模板，并在右侧调整其参数。预览模板既不会创建项目源，也不会创建已保存的包。你可以更改建议的名称。**Create system** 会将当前值作为默认值保存到新源和生成的 Niagara 系统中。最多使用 64 个 ASCII 字母、数字或下划线，且以字母开头。例如，`NS_Hit01` 会在项目的[源目录](../getting-started/project-layout.md)中创建 `Effects/NS_Hit01.dfs`，并构建 `/Game/Effects/NS_Hit01`。状态行会显示源路径。**Open source** 可打开它。

| 模板 | 运动 | 可先尝试的控件 |
| --- | --- | --- |
| Cinder burst | 带有沿飞行路径的渐细拖尾的火花 | Count、Speed、Gravity |
| Tidal ring | 移动的浪峰、拖尾的波浪和悬浮的飞沫 | Radius、Twist、Lifetime |
| Orbital helix | 两股旋转的流，带有纤细的丝状轨迹和飘移的火花 | Rate、Turns、Height |

每个模板都是一个独立的 CPU 系统。请与团队共享新源。对 `Resources/Workbench/` 下原始文件的更改不会影响副本。如果目标文件、已加载或已保存的包，或另一个声明该路径的已解析源已经存在，工作台会拒绝该名称。如果创建后生成失败，源会保留在磁盘上以便修正。

<a id="check-motion-in-isolation"></a>

## 单独检查运动

资源选择器会将系统的私有副本加载到编辑器预览世界中。此处可使用普通的视口相机控制。选择 **Perspective**、**Front** 或 **Top**，以及 **Studio**、**Black** 或 **Slate** 背景。相机会适配起始运动。取景按钮会将当前边界居中。需要时可切换地面网格或边界和统计信息。检查时，将鼠标悬停在发射器计数上可查看模拟时间和各发射器计数。GPU 计数为估算值。使用聚焦按钮可隐藏两侧面板，或仅从顶部栏收起库。

拖动标尺可定位并暂停。时间轴获得焦点时，空格键切换播放，方向键以 1/60 s 步进。Home 和 End 移动到标尺两端。速度菜单涵盖 0.25× 到 2×。重新开始按钮会回到零并播放。模板和新建系统显示三个 1.3 s 周期。加载项目资产时使用其正的 Niagara 编辑器播放结束时间，否则回退到八秒。系统完成时播放也会重新开始。这不会编辑 Niagara 时间轴。固定的模拟步长可能产生略有不同的模拟时间。长距离定位可能耗费若干帧。非确定性系统在重放时可能有所差异。如果编辑器减少了后台渲染，工作台会为交互请求一次短暂重绘，并在暂停的定位完成时再请求一次。这不会改变编辑器的后台 CPU 设置。

右侧面板读取 Niagara 暴露的 `User.*` 默认值，包括导入系统的默认值。浮点、整数、布尔、Vector2、Vector、Vector4 和线性 Color 参数可编辑。颜色通道为 RGBA，并允许 HDR 值。单击色块可打开颜色选择器。可按名称或类型搜索，单击 **Edited** 可仅查看已修改的行。源可以提供分组标题和参数说明。其他参数类型以只读方式列出。更改值会重新模拟预览，包括仅在生成时使用的输入。**Reset** 恢复单个控件，**Reset all** 放弃所有预览更改。**Reload** 用当前资产替换快照。

<a id="apply-defaults-to-a-project-source"></a>

## 将默认值应用到项目源

选择 **Apply to source** 可查看更改的组件并确认。此操作需要具有当前项目源的已生成系统。它仅替换发生更改的字面量组件。从其他源继承的默认值、表达式或不同的资产默认值会阻止整个保存。请重置该控件以应用其余控件。脏资产、源字节变化、过期依赖、缺少基线或资产信息不匹配也会阻止写入。请解决这些编辑并重新加载。

先前的文件会备份在 `Saved/DreamFX/Workbench/` 下。Workbench 会对已审阅的源执行[受保护的重建](build-safety.md)并等待其结果。其他待处理文件保留其正常的监视程序策略。保存成功后**重新加载**即可查看构建出的默认值。如果构建失败，备份会保留。与其他重建一样，请先销毁所有活动的关卡实例。预览本身使用临时副本。编辑器检查磁盘上的更改，无法检测外部编辑器中未保存的文本。

<a id="verify-in-a-test-host"></a>

## 在测试宿主中验证

`DreamFX.Workbench.Parameters` 和 `DreamFX.Workbench.Templates` 自动化测试会检查字面量编辑，并编译每个展开的模板而不保存包。单独的渲染测试会创建唯一的项目效果，并将源、资产、备份和截图保留在[测试宿主](../../../Tools/TestHost/README.md)中。关闭其编辑器，然后在 PowerShell 中运行以下内容。

```powershell
& "<EngineDir>/Engine/Binaries/Win64/UnrealEditor-Cmd.exe" "<HostDir>/DreamFXTestHost.uproject" -unattended -nosplash -RenderOffscreen -DreamFXWorkbenchCapture "-ExecCmds=Automation RunTests DreamFX.Workbench.Interaction" "-TestExit=Automation Test Queue Empty"
```

渲染测试需要真实的 RHI。需要同时提供显式启用标志和 `DreamFXTestHost` 项目名称，才能执行编辑器控件。在日志中检查 `Saved/DreamFX/Workbench/` 下的六个捕获路径。对每个模板，检查暂停的 `Draft_` 图像以及启用边界后的已创建系统图像。测试会检查实际的 Niagara 时间，并从视口读回明亮的有色像素。即使标尺已移动，过期或空的视口也可能导致失败。测试还会切换语言、筛选参数、检查聚焦模式，并验证已创建资产及其解析源中的默认值。
