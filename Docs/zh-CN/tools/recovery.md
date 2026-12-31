<a id="restoring-a-dreamfx-package"></a>

# 恢复 DreamFX 包

当已批准的有损重建写入 Niagara 系统时，DreamFX 会将原始包保留在诊断所指定的目录中。每次批准在 `Saved/DreamFX/BuildSafety` 下都有各自的目录。在工作被接受之前，请保持该目录完整。其中的 `manifest.json` 描述原始文件，而 `result.json` 描述已批准构建所写入的字节。仅凭诊断的 `.facts` 文件本身无法恢复包。

<a id="inspect-first"></a>

## 先检查

关闭此项目，包括其后台 commandlet。从项目目录出发，将恢复工具指向**该次运行的**清单。首次调用只检查两条记录、挂载、原始文件以及当前包。

```powershell
$manifest = 'Saved/DreamFX/BuildSafety/<loss prefix>/<attempt>/manifest.json'
$tool = 'Plugins/DreamFX/Tools/Recovery/Restore-DreamFXPackage.ps1'
& $tool -Project ./MyGame.uproject -Manifest $manifest
```

查看打印出的目标位置后，带明确批准应用同一操作。

```powershell
& $tool -Project ./MyGame.uproject -Manifest $manifest -Apply
```

在 Windows 上，此操作会先恢复附属文件，最后恢复主文件。被替换的版本会保留在清单旁的一个新的 `restore-*` 目录中。替换前会再次检查文件。失败的操会尝试按相反顺序回滚。若发生断电或回滚错误，请保留整个目录，并在重新打开项目前离线检查这些文件。

<a id="scope"></a>

## 范围

- 原始包必须属于此项目的 Content 文件夹或其某个项目插件。外部挂载、重定向目录以及已移动的项目需要人工审查。
- 原始快照与重建快照必须都可用。后续编辑、意外的部分、损坏的备份以及不完整的保存都会中止自动恢复。没有可用的覆盖选项。
- 该操作恢复所记录的系统包，包括其记录的附属文件。源文件、生成的着色器资产和依赖项保持其当前版本。在重建恢复的资产之前请先核对源文件。完整的项目备份仍然有用。
- `Tests/Tools/Test-Recovery.ps1` 中的测试夹具会演练预览、篡改、后续编辑、替换中途的文件锁定、回滚以及恢复。
