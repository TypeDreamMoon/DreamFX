<a id="reviewing-a-rebuild-that-would-lose-asset-data"></a>

# 审查会丢失资产数据的重建

让驱动程序与编译后的 DreamFX 编辑器模块保持在同一修订版本。**在运行新驱动程序之前重建插件。**构建驱动程序需要 `DreamFXSafeBuild` commandlet 入口点及其完成记录。较旧的二进制文件无法解析该名称，因此驱动程序会在调用旧构建逻辑之前失败。直接使用 `-run=DreamFX` 的用户也必须更新二进制文件。旧版本将 `-Force` 视为允许丢失数据。

<a id="check-without-saving"></a>

## 在不保存的情况下检查

关闭该项目的编辑器。对单个系统运行一次完整的内存内构建。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Spark.dfs -Force -NoSave
```

`-Force` 仅跳过来源新鲜度检查。`-NoSave` 即使在新鲜度命中时也会运行比较。发生丢失时会返回非零退出码和 `DFX8018`。系统包及其戳记都不会保存。日志会显示旧值和拟议值、`LossId` 以及完整的本地 `report.json`。缺失的值显示为 `(missing)`。`verify` 检查来源，`lint` 检查源语法和语义。两者都不运行此比较。

将拟议值与作者的意图进行比较。优先将缺失的参数或绑定添加到源中，然后重复预检。`pull` 有助于协调现有字面量。如果源无法表示所需内容，则将该资产保留为由编辑器编写。

<a id="confirm-an-intentional-loss"></a>

## 确认有意的丢失

只有审阅了这组确切更改的人才能运行以下命令。将 `<LossId>` 替换为当前报告中的 40 个十六进制字符。

```powershell
pwsh -NoProfile -File Plugins/DreamFX/.skill/dfx.ps1 build DreamSource/FX/Effects/NS_Spark.dfs -Force -AllowLossyRebuild <LossId>
```

对应的 Unreal commandlet 参数为 `-run=DreamFX -File=DreamSource/FX/Effects/NS_Spark.dfs -Force -AllowLossyRebuild=<LossId>`。确认需要一次完整的 `.dfs` 构建。裸标志、多个文件、其他模式、`-All`、`-Incremental` 和 `-NoSave` 都会被拒绝。生成独立 DynamicMesh 模块包的系统无法通过这种方式确认。这些包需要单独审查。

该 ID 绑定完整的包路径和源路径、生成器版本、有效源哈希（包括父源、发射器引用和脚本编译输入）、原始包字节、规范的前后事实以及每一项丢失。构建会重新计算该 ID。任何不匹配、缺少原始文件或目标干净都会拒绝请求的写入。更改后需重新审查。切勿通过从日志复制 ID 来编写自动接受脚本。

批量构建、CI、编辑器重建、Adopt、文件监视器和 DreamGUI 桥接都保留安全检查。批处理可以在报告失败之前保存其他成功的构建。`-DreamFXSaveFailedBuilds` 无法替换现有的系统包。

<a id="inspect-the-local-record"></a>

## 检查本地记录

每次丢失审查在 `Saved/DreamFX/BuildSafety/<first 16 ID characters>/<run GUID>/` 下都有自己的目录。

| 文件 | 内容 |
| --- | --- |
| `report.json` | 版本、目标、包文件名、源哈希、丢失 ID、决策，以及包含地址、旧值、拟议值和分类的完整丢失记录 |
| `before.facts`, `after.facts`, `lost.facts` | 完整的可比较事实以及将会丢失的原始值 |
| `original.uasset` 及匹配的附属文件 | 仅在保存前获得匹配确认时才创建的字节副本 |
| `manifest.json` | 每个已验证原始文件的扩展名、大小和 SHA-1 校验和 |
| `result.json` | 成功保存后回读文件的校验和 |

该副本包含现有的 `.uexp`、`.ubulk`、`.uptnl`、`.m.ubulk` 和 `.upayload` 文件。复制失败、验证失败或必需的报告写入失败都会阻止包保存。`confirmed` 决策仅记录许可。缺少 `result.json` 意味着保存或其验证尚未完成。请保留备份并在重试前检查当前文件。校验和可检测更改和复制错误。仅使用受信任的本地清单。

要在编辑器关闭的情况下预览恢复，请运行 `dfx.ps1 restore <manifest.json> -Project <project.uproject>`。在应用之前请参阅 [恢复](recovery.md)。保留单独的项目备份。比较涵盖 [门控跟踪的事实](write-back-coverage.md)，包括保留结构中的未声明值。它不能防止每一种创作决策，例如在源中移除整个发射器，或来自其他进程的同时写入。
