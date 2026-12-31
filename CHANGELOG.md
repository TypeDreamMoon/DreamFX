# Changelog

## Unreleased

### 不兼容变更

- 生成器版本升至 `1.7`，计划摘要升至 v2。新增引用、平台记录和事件组身份会影响生成结果。下一次 build 会重新生成旧版本资产并继续检查有损变更。除依赖指纹、继承、VM 完成校验和 `.dfm` 写回修正外，还会在编译后同步 Niagara 各脚本中的快速迭代参数。这个顺序可以避免打开系统时丢弃旧缓存导致下一次误判为手改，也能移除被动态输入覆盖的旧字面量。
- `.dfm` Body 中新声明的粒子属性（`float Particles.X = ...;`）必须在顶层无条件初始化，且同一属性不能以不同类型声明，否则报 `DFX3057`。此前条件分支内的首次声明可以编译，但未执行分支时输出未初始化。只读取上游模块写入的属性时，先写不带初始化的类型声明。
- `asset-diff` 把缺失镜像、无法解析的内容根和编译失败计入退出码；系统级可编辑运行设置参与比较。
- Adopt 不再覆盖已存在的规范源码路径（`DFX8011`），Bridge 的 Adopt 同样拒绝。
- **生成资产不再记录构建机器的绝对路径**：此前每个生成资产的包元数据里都有 `DreamFX.SourceFullPath`（盘符加用户目录），资产提交到别的仓库时一起带了进去，且没有开关能关。现在溯源记录只存源码根 `DreamFX.SourceRoot`（`Game`、`Plugin.<名称>`，以及新增的 `Project`：在工程目录内但不在任何 `DFX/` 下的源码，如测试夹具）和根内相对路径 `DreamFX.SourcePath`，打开源码、从源码重建、校验、写回用到时才在当前机器上解析成文件；工程目录之外的源码只记文件名，编辑器命令找不到它。旧资产的 `DreamFX.SourceFullPath` 仍会读取（相对位置找不到文件时兜底），但带着它的资产在下一次 `build` 时会重新生成一次、存盘时去掉这个键；`verify` 不报告也不改写它。旧版 DreamFX 靠这个键判断资产是否为生成资产，在旧版里打开新资产时菜单显示 *Export .dfs* 而不是 *Open Source*。详见 `Docs/generation/provenance.md`。
- **构建安全闸（`DFX8018`）**：重建会丢掉文本无法表达的事实（未声明的渲染器属性、被清空的材质参数绑定等）时拒绝保存并逐条列出（[#48](https://github.com/TypeDreamMoon/DreamFX/pull/48)）。命令行 `-Force` 仅跳过时效检查。编辑器、Adopt、Bridge 和批量构建均不放行有损重建。拒绝后不更新该系统的溯源记录，编辑器会尝试从磁盘重载已保存的包。
- 更新驱动后需要重新编译插件。驱动通过 `DreamFXSafeBuild` 入口发起构建，旧 DLL 不支持此入口，避免以旧语义执行 `-Force`。单个常规系统可用 `-NoSave` 预检。人工审核后可用 `-Force -AllowLossyRebuild <LossId>` 确认同一份差异，保存前校验原包与附属文件的备份。覆盖范围和限制见[构建安全](Docs/tools/build-safety.md)。
- **DreamSource 目录布局**（`Docs/getting-started/project-layout.md`）：项目源码从 `DFX/` 改到 `DreamSource/FX/`，插件源码从 `<Plugin>/DFX` 改到 `<Plugin>/DreamSource/FX`。旧 `DFX/` 永久兼容：只有它存在时照常读取，并提示已废弃；新旧都在时读新目录，`DFX/` 被忽略并提示合并后删除。插件的旧目录只写日志。源码里 `from "DFX/..."` 这类带目录前缀的引用继续能解析（开头的 `DFX/` 或配置的目录前缀会被去掉），生成的资产路径不变。项目源码目录每个编辑器会话解析一次，改设置或迁移后需重启编辑器。
- Bridge 目录从 `Saved/DreamFX/Bridge/` 移到 `Intermediate/DreamSource/FX/Bridge/`（`Requests/`、`Responses/`、`status.json`），协议不变。`diagnostics.json` 取消：最近一次响应的诊断写进 SQLite 库 `Intermediate/DreamSource/fx.db`（`diagnostics(seq, file, json)` 一行一条，`meta` 里有 `schema`、`producer`、`revision`、`diagnostics_revision`、`diagnostics_updated_utc`）。
- 模块索引从 `<源码目录>/.dfx-index.json`（及 `.inflight` / `.quarantine`）改为 SQLite 库 `<源码目录>/.dreamfx/index.db`（`meta`、`modules`、`probe_journal`、`quarantine`，`synchronous=FULL`）。schema 不一致时从不删库，拒绝打开并提示更新插件。旧文件在下一次 `dfx index`（或 Bridge 的 `refreshIndex`、迁移按钮）时自动导入后删除，读不了的文件（被占用、没有权限）留到下次导入；`dfx index -Out=<文件>` 仍写 JSON 及旁边的两个文件。`.dreamfx/` 建出来时自带一个内容为 `*` 的 `.gitignore`，不论源码在 `DreamSource/FX/` 还是 `DFX/`，里面的库都不会出现在未跟踪文件里。
- `DecompiledOutputDirectory`（`DefaultEditor.ini`）默认值改为空，表示 `<源码目录>/Decompiled`；ini 里写着旧默认值 `DFX/Decompiled` 时按空处理。
- 新增插件依赖 `SQLiteCore`。`Saved/DreamFX/{Pull,BuildSafety,WriteBack,DynamicMesh}`、`*.facts`、`l3-report.md` 位置不变。

### 新增

- [原生资产审查](Docs/tools/native-editing.md)可分页查看磁盘源码、未保存的客户端缓冲区和打开的 Niagara 资产。按完整作用域定位同名模块、Renderer、事件处理器与 Stage，歧义时返回候选。静态开关决定的类型、枚举、可见性和编辑资格可在工作台「字段」里查看。作用域 Schema 返回当前设置值及来源，区分磁盘、未保存缓冲区、原生快照和未声明状态。字段页可按名称、原生属性、类型或值筛选，导出和生成能力与实际编辑权限分开显示。
- 新增单值预演、选项审查、冲突检测和恢复记录。审查摘要突出当前值和预演值，并显示依赖及引用方。临时系统构建隔离 Niagara 的撤销记录，保留编辑器已有的撤销和重做历史，遇到进行中的事务会拒绝预演。受管系统只写回已审查的源码声明，支持源码撤销与重做。未接管系统默认预演临时副本，满足条件的 CPU Gravity 输入可显式启用编辑器事务并单独保存。
- 新增按目录启用的[审查镜像](Docs/tools/review-mirror.md)，保留用户参数对象路径、私有图和快速迭代参数的完整模块名。可只读识别系统发射器连线和引擎生成的赋值节点，核对脚本归属和赋值目标。重复保存合并，外部修改冲突时保留双方。镜像不参与编译、Adopt 和自动导入。
- 新增本机 DreamMCP 端点、文件 Bridge 及编辑器库动作。HTTP 默认关闭，后台宿主只读。选存资产返回的备份清单和恢复目录采用工程相对路径。选存失败时保留已有的待保存状态，不把上次的内存修改列成本次写入。命令行 `native` 默认使用 Null RHI，`-RenderNative` 开启离屏渲染，`-Apply` 单独控制写入。
- [严格 GPU 构建](Docs/tools/strict-gpu-driver.md)按发射器检查 CPU VM、GPU 翻译与当前 ShaderMap。重复错误、同数量错误替换、无图形后端和禁用的 GPU 发射器分别处理。画面检查以固定步长渲染两次参考和一次候选，记录逐帧 RGB 差异。
- 系统与发射器使用同一份[字段表](Docs/language/settings-registry.md)。UE 5.8 支持受控的平台集、画质掩码、设备条件和有序可伸缩性覆盖，关闭开关仍保留阈值。未验证的字段会显示只读或缺口。
- [Scratch Pad](Docs/tools/scratch-graphs.md)可按所属系统或发射器读取，区分布局、注释和编译语义。可在新目标上恢复受支持的脚本图及有限的 CPU 消费系统。继承脚本、非默认对象或不支持的节点会给出具体缺口。
- `OnEvent` 支持同发射器多个处理器、具名 ID、自事件及跨发射器绑定。可验证的具名模块和 Simulation Stage 重排会复用节点，失败时释放临时脚本身份。检查事件和阶段输入时临时关闭 Niagara 遍历缓存，完成后恢复原值和设置优先级。
- [Stateless](Docs/tools/stateless.md)支持模板与分布检查、混合样例创建、整发射器复制预演及新包写入。常规构建拒绝覆盖含轻量发射器的系统。
- 支持显式创建[独立函数与发射器](Docs/tools/standalone-assets.md)、Effect Type、参数集合与实例、Global Data Channel 及读写模块。支持资产批量操作先预检依赖与循环，再逐包保存，遇错停止并列出已完成项。`.dfe` 的常规组合仍不生成独立资产。
- 增加引擎能力报告、S01–S09 证据清单、实际请求分页度量及 D3D12 专项。自动化检查核对每条路径的发现、开始和完成记录，漏跑、重复和显式跳过均不得算作全通过。旧版引擎的自动化进程使用英文结果名，离线工具也可读取 UE 5.7 中文日志中的成功与失败。
- UE 5.6、5.7 的兼容层修正对象遍历、渲染器内部字段、图引脚和自动保存判断。旧版只记录已跑过的专项，5.8 仍是发布基线。5.9 未验证写入的条件平台记录继续只读。
- 样本清单 v4 可核对模拟阶段启用、重排和恢复后的 GPU 编译顺序、脚本身份及 ShaderMap。支持从烟雾、程序化网格、星鸢连招和轻量火花的三组原始 PNG 复算画面差异。严格 GPU 记录校验 11 个场景和失败前后的包签名。SimCache 两边都没有粒子位置时记为无法判定，拒绝缺失帧和重名发射器串流。

- [恢复工具](Docs/tools/recovery.md)支持 `dfx.ps1 restore <manifest.json>` 预检，显式 `-Apply` 后恢复。目标在有损构建后再被编辑时拒绝自动恢复。
- 系统菜单的 *Write Back to Source…* 支持比较并勾选要写回的字面量，未选项留待下次处理。可查看该资产最近一次有损重建报告。
- [特效工作台](Docs/tools/workbench.md)和写回、构建安全审查窗口跟随 UE 编辑器主题。菜单与审查窗口支持中文，工作台可单独切换中英文。
- 工作台可先预览模板、调节参数，再创建带有新默认值的 Niagara 系统和源码。焰火、水波、双轨螺旋新增方向拖尾、错层波峰、细光丝与飞散粒子。已有系统仍在隔离副本中预览。
- 预览支持自动取景、透视、正面和顶部机位、三种背景、专注模式和倍率调节。时间尺可拖动和逐帧检查。参数面板支持筛选已修改项、分组、HDR 取色和重置。
- 修复后台编辑器中时间尺已跳转、预览仍停在旧画面的问题。工作台会在交互和模拟追上目标时刻后刷新当前视口，保留 UE 的后台节流设置。
- [画面预览与回归](Docs/tools/visual-regression.md)支持单系统 `build -Preview`、已保存系统 `preview`、离线 `visual-diff`。新增关键帧、逐帧 HTML 查看器、JSON 报告和基于原件重播的差异判定。
- [星鸢](Examples/Combat/README.md)演示 DreamShader 材质和 DreamFX 特效的联合构建。清单按顺序检查和构建指定源，可选自动渲染。

- **源码目录可配置**：*Project Settings ▸ Dream Source ▸ FX ▸ Source Directory*，存于 `Config/DefaultDreamSource.ini` 的 `[/Script/DreamFXEditor.DreamFXSourceSettings]` `SourceDirectory`，默认 `DreamSource/FX`，相对项目目录（绝对路径或空值按默认处理），重启编辑器后生效。
- **迁移提示**：项目仍在用 `DFX/` 时，编辑器启动后弹出通知，按钮为「Migrate」「Don't show again」「Later」。Migrate 在目标目录已存在时拒绝（不合并）；否则整体移动 `DFX/`（里面的 `.git` 一起带走），把旧索引文件导入 `.dreamfx/index.db`，改写 `DreamFX.code-workspace` 里指向移动目录之外的相对路径（目录内的随目录一起搬走，不改），删除 `Saved/DreamFX/Bridge/`，然后提供「Restart Now」/「Later」。重启之前新写的源码、索引和工作区文件已经落在新目录，不会把 `DFX/` 再建出来；存盘自动重建要重启后才跟到新目录。Don't show again 记在 `EditorPerProjectUserSettings` 的 `[DreamSource] bHideFXMigrationNotice`，只影响本机。commandlet、`-NoDreamFXEditor` 和无人值守会话只写日志。
- 自动化测试 `DreamFX.DreamSource.{Database,IndexImport,WorkspaceRebase,Layout}`。配套的 VS Code 扩展 `dreamfxlang-language-support` 0.8.0（需要 VS Code 1.147+，用其自带的 `node:sqlite` 读库；新增命令 `DreamFX: Migrate to DreamSource`）和 dream-mcp 已按同一约定更新。
- **一页速查卡与 JSON 版诊断码**：`Docs/cheatsheet.md` 把语言压到一页（三种文件、一个完整的系统、栈里的语句、值的四种写法、用户参数与渲染器、`.dfe` 引用、`.dfm`），结尾列出最费时间的诊断码；其中完整的系统示例生成到 `DreamSource/FX/CheatSheet/`，由闸门的 `lint`/`build`/`verify` 编译。`Docs/diagnostics/codes.json` 列出每个 `DFXnnnn` 的严重度、阶段、消息、含义、修法和文档站链接。两者都由 `.skill/gen-knowledge.ps1` 生成，CI 检查是否过期。

- **`DynamicMesh` 块：在 `.dfs` 里声明程序化几何**（`Docs/language/dynamic-mesh.md`）。一个块声明拓扑（`Grid` / `Strip` / `Ring` / `Tube` / `Sphere` 网格补丁，各自分辨率、`Copies` 份数、可选材质与 `Flip`，按书写顺序拼进一张网格）、材质与顶点布局（`TexCoords`、`Colors`、`Normals = None | Auto | Explicit`、`Bounds`、`Duration`、`Visible`），以及每个补丁一段每顶点执行的 HLSL：能读 `U`/`V`/`I`/`J`/`K`/`Rand`/`T` 与 `Inputs`（任何栈输入值，含数据接口，如 `DI<Texture>`），写 `Position`、`Color`、`UV0..n`、`Normal`/`Tangent`。构建把它降级为一个 `DI<DynamicMesh>` 用户参数、每个补丁一个 GPU 发射器（一顶点一粒子）、两个生成的模块（共享的网格拓扑模块 + 每补丁一个顶点模块，生成文本落在 `Saved/DreamFX/DynamicMesh/`）和一个画网格的发射器（`Renderer` 属性、`Draw` 栈语句、`Visible` 走渲染器可见性标签），并自动处理 UE 5.8 动态网格的纹理坐标寻址缺陷（按引擎着色器模板探测）、首帧（生成时也算一次顶点）与正面朝向（`cross(dP/dU, dP/dV)` 一侧，实测）。`Normals = Auto` 在四分之一格距处对补丁体求差分，得到与解析法线一致的光照。新增诊断 `DFX2030`、`DFX3058`–`DFX3065`、`DFX5037`；Lint 不加载资产也能检查整块。示例 `DreamSource/FX/Samples/NS_DreamFXDynamicMesh.dfs`（分层扇面锥壳、扭转管、噪声球壳）。

- **增量构建**：每次成功的系统构建把「计划摘要」（`DreamFX.PlanDigest`）写进资产的包元数据，与溯源记录并列。摘要是展平后的构建计划（`.dfe` 合并、继承与模块版本已解析）的哈希树，加上构建给每个模块起的节点名，以及资产构建安全事实的哈希。下一次增量构建拿新计划与它比较，只写差异：改变的参数值被写入；动态输入链形状改变的参数先重置再整组重写；源码不再设置的字面量/枚举参数、曲线等数据接口值的变化，以及模块、顺序、版本、`as` 名、`disabled`、Set Parameters 条目或静态开关变了的堆栈单独清空重建（按完整重建的顺序：先清空、再清理残留常量、再添加）；新增的发射器、父级（`inherits`）或 `SimTarget` 变了的发射器、以及其堆栈与另一个被重建的堆栈共用模块的发射器整个重建，被删的发射器被移除；发射器设置、渲染器、事件处理器、模拟阶段、参数默认值、用户参数和系统设置只在变化时重新应用。结果必须与对同一文本做完整重建得到的资产相同，完整重建仍是对照基准。1230 行的系统（`NS_Magic_Explosion`）改一个值：编辑器内完整重建每次存盘 17 秒（MoonEngine 构建）/ 56 秒（原版预编译 UE 5.8，写入 API 更慢），增量构建约 1 秒（原版 5.8 约 1.7 秒），大部分是 Niagara 对系统的重编译；单独重建两个堆栈约 2.5 秒；原版预编译引擎上增量只覆盖改值和增删发射器，其余结构性改动走完整重建（那个引擎每次编辑都发起编译，被隐藏输入的常量最终取值取决于编译的先后顺序，局部重建与整体重建落不到同一个资产上）；命令行整个 commandlet 约 3 秒，大部分是进程启动和编辑器会缓存的冷模块探测。增量构建请求 Niagara 做普通（非强制）编译，只重编需要重编的脚本；完整重建仍强制编译，构建结束后照旧校验编译状态、发现过期则强制重编。以下情况自动退回完整重建，Output Log 会写明原因（如 `full rebuild (the asset changed since its last build)`）：资产是新的；没有存储的计划（旧版 DreamFX 构建或 Adopt 得到）；存储的计划格式、生成器版本或写入路径（MoonEngine 快速编辑 / 原版引擎）不同；资产的事实与上次构建记录的不符，即在 DreamFX 之外被改过（Niagara 编辑器里手改、源码管理回退）；发射器被重排；数据接口按位置引用发射器或渲染器（自引用 token），而发射器或渲染器集合变了；增量写入本身失败（同一次构建里改跑完整重建并报告它自己的诊断）。详见 `Docs/tools/incremental-builds.md`。
- 编辑器里增量构建默认只用于源码监视器的存盘触发重建，设置项为 *Project Settings ▸ Plugins ▸ DreamFX ▸ Workspace ▸ Incremental Build on Save*（`bIncrementalBuildOnSave`，默认开）。*Rebuild DFX*、*Rebuild from Source* 和批量积压的「Rebuild them now」始终完整重建，是退路。
- 命令行增量构建默认关闭（CI 和闸门要的是完整重建的答案）：`dfx.ps1 build <源码> -Incremental` / `UnrealEditor-Cmd <uproject> -run=DreamFX -File=<源码> -Incremental` 开启。commandlet 与监视器每个文件记一行，如 `incremental: 0 emitter(s) and 1 stack(s) rebuilt, 3 input(s) written, 1 reset, nothing to recompile` 或 `full rebuild (<原因>)`；生成器动手前也会记下要改动的范围，如 `incremental build -- Sparks ParticleSpawnScript values(+0 ~1 -0)`。闸门不要用该开关。
- **原版预编译 UE 5.8 上完整重建提速**：构建期间让系统保持「有待发编译请求」，引擎在构建自己的那次编译之前不再发起任何编译（原先每次编辑都重新发起，`NS_Magic_Explosion` 一次构建数百次）；写静态开关后只刷新该模块，不再重建整个编辑上下文；一批模块添加只在栈末刷新一次；清空栈改为一次从图上切掉（系统栈与模拟阶段/事件栈仍逐个移除）；改版本、改名、启用/禁用模块尽量保留编辑上下文，模块探测每次只建一个上下文。`NS_Magic_Explosion` 无头完整重建 110 秒 → 约 32 秒（含引擎启动），系统视图模型构建 412 → 163 次。`-RebuildOnSwitch`、`-RebuildPerAdd`、`-ClearPerModule`（`dfx.ps1 build` 同名开关）分别恢复旧行为。
- 规划阶段每个进程复用同一个模块库：构建所需的模块探测在一次编辑器会话 / 一次 commandlet 运行里只做一次，不再每次构建都做。
- `dfx.ps1 pull <源码>`：把资产中实际存储的值写回文本已声明的字面量（默认试运行，`-Apply` 写入，`-Structure` 写回可唯一定位的结构差异，`-Asset` 指定读取的资产）。只改动值所占的字符，保留注释、换行和文件编码；写前备份到 `Saved/DreamFX/Pull/`（`DFX7106`–`DFX7116`）（[#48](https://github.com/TypeDreamMoon/DreamFX/pull/48)）。
- `dfx.ps1 info`：打印提交问题要用的环境信息（插件版本与提交、关联引擎的版本与类型、系统、界面语言、PowerShell 版本），每项一行 `键 : 值`，可直接贴进 issue。不启动引擎、不打印任何路径；读不到的项写 `unknown`，找不到工程或引擎时照常退出 0。
- **在编辑器里写回源码**：Niagara 系统的右键菜单和 Niagara 编辑器工具栏的 DreamFX 菜单新增 *Write Back to Source*，把编辑器里调过的值（含未保存的）用 `pull` 写回它的 `.dfs`，注释和排版不动；结构差异按设置 *Pull Structural Edits*（`bPullStructuralEdits`，默认关）决定写入还是只报告。*Pull on Asset Save*（`bPullOnAssetSave`，默认关）在每次保存生成的系统资产时自动写回；DreamFX 自己的构建、Adopt、自动保存、Cook 和 PIE 中的保存不会触发。编辑器写回的文件不会被源码监视器当成改动再重建一次（按写入内容的哈希识别，之后再改照常重建）。
- **Bridge `pull` 动作**：VS Code 扩展可以把当前缓冲区（可以未保存）发给编辑器，拿回写回后的文本自己应用；带文本时编辑器从不写文件，`apply` 只记录基线。命令行与编辑器共用同一份基线。详见 `Docs/tools/pull.md` §4e。
- 系统 `Settings` 新增 `UseFixedBounds`（`bFixedBounds`）：声明 `FixedBounds` 时默认开启，可显式写 `false` 保留不生效的包围盒；反编译在需要时写出该项，往返保持一致。
- `System(..., Parent="../Base.dfs")` 源码级系统继承：Settings / Properties / 系统栈 / 发射器按名称合并，父链及其 `.dfe` 参与指纹与监听（[#5](https://github.com/TypeDreamMoon/DreamFX/issues/5)）。
- `Emitter X inherits "/Game/NE_Parent" version "GUID"` 保留 Niagara 原生父发射器关联，重建保留 handle GUID，支持属性、栈、渲染器、事件组和默认值覆盖（[#5](https://github.com/TypeDreamMoon/DreamFX/issues/5)）。
- 表达式与默认值支持 `int(...)` 显式截断转换（`DFX4044`）（[#36](https://github.com/TypeDreamMoon/DreamFX/issues/36)）。
- Stage 支持 generic stage 的调度、线程组覆盖与粒子状态过滤参数（[#27](https://github.com/TypeDreamMoon/DreamFX/issues/27)）；`disabled` 可修饰赋值（[#20](https://github.com/TypeDreamMoon/DreamFX/issues/20)）。

### 修复

- 画面对比会标明整段静止的参考、复播或候选，区分编辑器视图和离屏视图，记录首个异常帧与最大差异帧。对没有变化的基准不给出通过结论。
- 修复 UE 5.9 在关闭确定性时拒绝保留系统随机种子的问题。事件与模拟阶段的导出读取瞬态副本，避免导出后源对象被临时资产持有。
- 修复 `EffectType` 导出遗漏。冷重建保留原始对象路径。错误类型与缺失资源拒绝写入，漏写已有引用需经 `DFX8018` 审查，显式 `None` 可清空。
- 修复原生父发射器的子级移除设置覆盖后增量构建残留旧值的问题。未被当前来源认领的事件处理器不会再随父级重置被替换。
- 预演、应用和保存会复核依赖内容、源字节、加载实例、包元数据与磁盘版本，防止外部检出、编辑器重新连接和未保存修改导致误写。参数集合改名未保存时，旧名称和新名称都受保护。
- 修复构建失败后留下成功戳及工作台单文件构建连带提交其他排队修改的问题。离线写入按工程目录互斥。编辑器拒绝覆盖脏包，已保存资产的失败构建只在版本可核对时恢复。
- 严格编译会核对渲染绑定产生的附加变量。当前错误文本缺失时，可用同一份 HLSL 进行独立诊断编译。只有完整、无错误且资源匹配当前 VM 的过期映射才允许重新请求一次编译，随后重新校验。

- 编辑器监听到重复保存时跳过已是最新的资产，避免重复写包。显式重建仍会强制执行；空项目执行重建后不会把强制状态泄漏到下一次普通保存。

- **往返后值被静默改变（[#53](https://github.com/TypeDreamMoon/DreamFX/issues/53)）**：`DynamicMesh` 为生成的 writer / draw 发射器写了 `FixedBounds`，却没有把 `CalculateBoundsMode` 设为 `Fixed`，发射器仍是 Dynamic，引擎不读这个盒子，`Bounds` 成了死值，反编译器按模式跳过盒子，往返后回到默认 ±100；现在这些发射器同时写 `CalculateBoundsMode = Fixed`。系统设置表（生成器 `SystemSettings` 与反编译器 `SystemSettingFields`）补上 `Determinism`、`RandomSeed`、`InitialOwnerVelocityFromActor`，系统级的这三项往返后不再回到引擎默认值。这两处 `mirror-diff` L1/L2 都看不出来，只有 `asset-diff -DumpFacts` 逐值对比才会发现。

- 文档：`.dfs` 用户参数示例里的 `Texture2D` 不是类型（报 `DFX4021`）。裸名是数据接口简写，纹理数据接口写 `Texture`（即 `DI<Texture>`），值是接口配置 JSON `{"Texture":"<对象路径>"}`，不是资产路径；`dfm.md` / `values.md` 同步修正。

- **构建安全事实（`DescribeSystemFacts`，供构建安全闸与 `asset-diff` 使用）只统计从系统经非瞬态引用可达的数据接口**：重建后遗留在内存里的接口（被移除的节点、`Invalidated_*` 缓存默认值、瞬态占位）不再被报告。此前同一份资产在垃圾回收或保存前后会给出不同的描述。
- **事件处理器的源不再"要么是名字、要么建不出来"**：反编译器解析不出源发射器时写 `` `<unresolved GUID>` ``（复制系统没重映射 handler id 的典型形状——多个系统会共用同一个陈旧 id），无效 id 写 `` `<none>` ``，而写侧只接受发射器名 ⇒ 读侧产出写侧拒绝的 token，这类文本永远重建不了（与 `Docs/tools/write-back-coverage.md` §3.3 同型）。现在两种 token 都按原样回写，资产保持它原有的 id；悬空 id 额外报 `DFX5036` 警告——那类处理器本来就不触发（运行时用 id 的字符串形式建查找名、再按名字取事件集，`NiagaraEmitterInstanceImpl.cpp:418-419`、`:1307`），但这是资产的事实，不该是拒绝构建的理由。新增往返语料 `Tests/Corpus/RoundTrip/EventHandlerUnresolvedSource.dfs`。

- 源码位置按 DFX 根与根内相对路径判断：同一源码树在另一台机器、CI 或测试宿主的检出路径下不再被当成"已移动"而全量重建、重存资产；溯源记录的绝对路径不存在时，Open Source / Rebuild 按根与相对路径找到源码（[#37](https://github.com/TypeDreamMoon/DreamFX/issues/37)）。
- 源码监听只递归监听 DFX 根；根的上级目录与外部依赖目录改为只报告直接子项的浅监听，不再递归监听整个工程目录（Saved / Intermediate / DDC）乃至盘符根。被整体替换的已监听目录会重新订阅（[#38](https://github.com/TypeDreamMoon/DreamFX/issues/38)、[#44](https://github.com/TypeDreamMoon/DreamFX/issues/44)）。
- MoonEngine 直连后端：`.dfm` 属性的 HLSL 符号按引擎引脚唯一化规则（忽略 FName 数字后缀）避让，`Particles.A.B` 与 `Particles.A_B` 等同名碰撞不再因引擎重命名引脚而编译失败（[#43](https://github.com/TypeDreamMoon/DreamFX/issues/43)）。
- 表达式浮点常量取能精确还原的最短写法（`0.1` 不再写成 `0.10000000000000001`）（[#34](https://github.com/TypeDreamMoon/DreamFX/issues/34)）。
- 命令行 `decompile -Out` 统一写 UTF-8（无 BOM）；此前含非 ASCII 名称或说明时写成 UTF-16LE。
- `dfx.ps1` 只在 `-CleanNew` 时要求资产快照完整，普通 build 不再因无法读取的子目录失败；每次运行的独立日志只保留最近 20 份。
- 导出镜像被拒绝时，通知重新附上该镜像已有源码的链接。
- 无头构建校验 VM 编译结果；模块及原生父发射器的编译输入参与增量指纹（[#6](https://github.com/TypeDreamMoon/DreamFX/issues/6)）。MeshRenderer 的无效 `Material` 报错、未启用的 `OverrideMaterials` 警告（`DFX7105`）（[#7](https://github.com/TypeDreamMoon/DreamFX/issues/7)）；DI / 实例类型默认值在加载资产前报告（`DFX4043`）（[#8](https://github.com/TypeDreamMoon/DreamFX/issues/8)）。
- Adopt 在读取资产前和确认后都检查目标冲突，并以不覆盖目标的方式发布源码（[#29](https://github.com/TypeDreamMoon/DreamFX/issues/29)）；Bridge decompile 返回真实导出状态与路径（[#31](https://github.com/TypeDreamMoon/DreamFX/issues/31)）；反编译转义用户参数说明（[#35](https://github.com/TypeDreamMoon/DreamFX/issues/35)）；Lightweight / Stateless 发射器报告覆盖缺口（`DFX8017`）（[#40](https://github.com/TypeDreamMoon/DreamFX/issues/40)）。
- `.dfm` Body 扫描跳过注释（[#39](https://github.com/TypeDreamMoon/DreamFX/issues/39)）、正确识别 `return`（[#42](https://github.com/TypeDreamMoon/DreamFX/issues/42)）、条件写入保留旧值（[#41](https://github.com/TypeDreamMoon/DreamFX/issues/41)），`++` / `--` 与复合赋值写回属性（[#16](https://github.com/TypeDreamMoon/DreamFX/issues/16)）。
- `.dfe` 内容参与宿主增量构建和 verify；监视器会重建引用它的宿主。`from` 按 Stage 名称合并，并按参数名合并 `Defaults`，类型冲突会报错。
- `.dfm` 分量写入会保留未写分量并接入 Parameter Map Set；DynamicInput 的 Usage 数组通过 lint。移除系统或 emitter Settings 后，重建恢复引擎默认值。
- 反编译保留禁用赋值、材质用户参数绑定和完整的 generic Stage 调度与粒子状态过滤设置；5.6 / 5.7 兼容后端保留 emitter 启用状态。
- Bridge 全量 verify 同步执行只读验证；编辑器构建统一关闭并重开目标模块编辑器，取消关闭时中止。监视器发现新 DFX 根目录，生成资产警告等待编辑器初始化后注册。
- `-CleanNew` 仅清理本次新建资产，扫描或 Git 检查失败时保留资产；驱动只读取本次独立日志。SimCache 采集失败或零帧不再误报等价。
- CI 检查诊断文档、驱动回归和全部 DreamFX automation suites；新增生成、往返和工作区回归测试。
- **5.6 / 5.7:静态开关暴露的条件输入现在看得见了**([#1](https://github.com/TypeDreamMoon/DreamFX/issues/1))。没有外部编辑 API 的引擎走 `Compat/` 那一层,
  而它枚举模块输入时在第一个 `UNiagaraStackFunctionInput` 就停手。模块输入是一棵**层级**:开关揭示的输入是
  该开关的**子节点**,不是它的兄弟——`InitializeParticle` 的 `Lifetime` 挂在 `LifetimeMode` 下,
  `UniformSpriteSize` 挂在 `SpriteSizeMode` 下。于是探测只看得到 13 个顶层输入,写开关像是没生效,
  它揭示的每个实参都被当成拼写错误(DFX3003)。改成引擎自己那两条规则:进入输入的子节点,
  在 Dynamic 输入处停下(那是动态输入链,归 `GetDynamicInputChain`)。写入路径同一个解析器,
  所以条件输入现在也能寻址。5.8 与 MoonEngine 用引擎自带 API,从来不走这条路,不受影响。
- **5.6 / 5.7:输入的可见 / 可编辑改用引擎的三条门。** `GetIsHidden` + VisibleCondition + EditCondition,
  与 `GetStackInputTopology` 逐字一致。原先的 `GetShouldShowInStack` / `GetIsEnabled` 在这两个引擎上
  分别只回答「只显示已修改」过滤器和宿主节点的启用状态,一律报 true——顶层输入没有东西会隐藏它们,
  所以此前无害;一旦开始收集条件子节点就不再无害,未被选中的分支也是存在且隐藏的子节点。
  反编译器按 `!bVisible || !bEditable` 跳过输入,是会被骗到的那个读者。
- **保存失败不再让编辑器崩溃。** 四处 `UPackage::SavePackage`(adapter 落盘、模块生成、模块库、
  Phase0 commandlet)都用了 `FSavePackageArgs` 的默认 `Error = GError`——GError 上的任何一条消息都是
  fatal,于是「另一个程序正在使用此文件」(两个编辑器的源码监视器同时重建同一个 `.dfs`、只读文件、
  杀软占用)直接把编辑器杀掉,`SavePackage failed for ...` 那条错误路径从来到不了。改为
  `SaveArgs.Error = GWarn`,失败回到构建错误。
- DFX7102 不再把 `SpawnParticlesInGrid` 当作按速率生成:它和 `SpawnBurst` 一样是每循环一次的
  burst(X·Y·Z),上限由循环决定。列表只留 `SpawnRate` / `SpawnPerUnit` / `SpawnPerFrame`。
- `dfx.ps1` 解析 `EngineAssociation` 时,注册表里没有该引擎就改查 Epic Games Launcher 的安装清单(`LauncherInstalled.dat`),launcher 安装的 `5.8` 不再需要手设 `UE_ENGINE_ROOT`。

### 文档

- `.dfm` Body 里调用 `DI<X>` 输入的函数(`Wind.SampleWind(Particles.Position, V, G)`)时,`out` 实参必须是
  **未初始化的局部变量**:`float G = 1.0;` 会让 CPU VM 编译报
  `out/inout parameters must be lvalues`(DFX6006)——hlslcc 先把带初值的局部常量折叠进实参再查 out
  形参。GPU 两种写法都过;按未初始化写,一份 Body 两端通。见 `Docs/language/dfm.md`。
  首个外部插件 DI(DreamWind 的 `UNiagaraDataInterfaceDreamWind`)经 `DI<DreamWind>` 反射解析、
  模块输入接线、`.dfs` 里 `User.Wind` 传参全线打通,无需 DreamFX 改动。
- `dream-fx-verify` 技能删掉「连上 `dream` MCP 服务时优先用它」一节:那一节指向的工具
  (`dream_build`、`dream_verify`、`dream_schema` 等)已不存在,构建、校验和查模块签名一律走 `dfx.ps1`。
  已经用 `sync-skills.ps1` 发布过技能的工程,重新发布一次(`-Check` 会报出副本过期)。

## 1.0.0 — 2026-08-13

首个正式版本。文本源码(`.dfs` / `.dfe` / `.dfm`)→ 标准 Niagara 资产
(`UNiagaraSystem` / `UNiagaraEmitter` / `UNiagaraScript`),反方向的完整反编译,
以及一套把「每个声明都带测量」当作纪律的验证体系。

### 语言与生成

- `.dfs` 全量系统定义:user 参数(含 **DI 参数带 JSON 配置**)、system/emitter 六固定栈、
  **OnEvent 事件处理器**、**具名 Simulation Stage**(迭代源 / 绑定 / `ExecuteBehavior` /
  `NumIterations`·`Enabled` 值或参数双形态)、renderer 通用属性赋值与 `Bind`、
  Settings(含 `bFixedTickDelta`、系统级 `FixedBounds`)。
- 全部值模式:字面量 / linked / enum / 嵌套 dynamic input / `hlsl { }` /
  `curve { }`(带 `Interp` 与 **`Tangent=Auto|User|Break|None`**;可读形式表达不了的
  曲线 DI 自动退回逐字 JSON——便利没有资格丢数据)。
- 静态开关走 override pin(引擎 stack UI 的同一条路),两个家都覆盖;
  **链接形态按模块自身 DefaultBinding 解析**——相等即无操作,不等即 DFX5021,
  调用点没有链接机制,曾经的进程死已封死。
- `.dfe` 可复用 emitter 拷入;`.dfm` 模块/动态输入生成,**stock 引擎经反射后端同样可用**。
- `@版本` 真实选中;R7 溯源戳(源 hash + 生成器版本 + 模块版本 GUID)。

### 反编译与镜像

- 任意 NiagaraSystem → `.dfs`,逐字节幂等;表达不了的东西逐条写进文件头缺口注释,绝不静默。
- `Decompiled/<原目录>` 命名空间:导出即一等源码,存盘即重编,结构上碰不到原资产。
- 编辑器集成:菜单 / 右键 / 工具栏 / VSCode workspace / Adopt 接管(有丢失就拒绝)。

### 验证体系(四层)

- L1 `mirror-diff` 文本逐行;L2 镜像编译;L3 运行时等价(SimCache 固定步长逐帧粒子数,
  A-vs-A 自对照裁决可判定性);**资产级事实对比 `asset-diff`**(不经导出器的反射走查,
  含 `compiled` 事实族,两侧先强制编译)。corpus 55 条同时比「夹具建的资产」与
  「其导出重建的资产」——对称丢失自 2026-08-12 起不再隐形。
- CI 四步 lint → build → verify → corpus;`gen-diagnostics.ps1 -Check` 防文档漂移;
  143 个诊断码全带文件/行/列。

### 双引擎

- MoonEngine(源码 5.8.1)与 stock installed 5.8.1 **同一份源码零 `#if` 分叉**;
  MoonEngine 触面 3 条全记账。
- 1.0.0 发布轮在 stock 上根治四个长进程缺陷:UObject 计数 GC 门、收集与活编辑面的
  时序安全、无默认值 user 参数被引擎静默丢弃的兜底、迭代中创建对象的致命修改;
  外加宿主项目内容插件对齐要求(见 README「运行环境要求」)。

### 发布验证快照(2026-08-13,commit `4e23c55`)

| 门 | Moon(源码 5.8.1) | stock(installed 5.8.1) |
| --- | --- | --- |
| ci(lint→build→verify→corpus) | OK,55 verified / corpus 55 | —(corpus 55/55 单跑) |
| decompile-all | 45/45 | 24/24 |
| build -All -Force | 55/0/0 | 30/0/0(连续两跑) |
| mirror-diff | L1 45/45,L2 45/45 | L1 24/24,L2 24/24 |
| asset-diff | 6 same / 39 different(全部为已宣告族) | — |
| L3 运行时等价 | 45 对:7 exact / 0 phased / **0 differ** / 38 undecidable(无种子随机,自对照判) | — |
| 诊断文档 `-Check` | 绿 | — |

### 已知问题(1.0.0)

1. 嵌套动态输入节点上的**链接**宣言开关(深度>1)未防护——引擎缺陷可达但语料零命中;
   计划 1.0.x 扩守卫覆盖深度;
2. emitter 级 `FixedBounds` 未携带(系统级已带);
3. `bGpuAlwaysRunParticleUpdateScript` 未携带;
4. DI 配置为原样 JSON 承载(可读语法挂起);裸 `DI<T>` + 链接形态的默认实例残骸计数不稳
   (判据噪音而非数据丢失);
5. UE 5.8.1 refPath 导入回归——引擎 bug,已绕过(`NormalizeObjectReferences`),
   5.8.2 复测后拆除;
6. L4 画面对比为人工可选步骤(OBS 配方已验证,未脚本化);
7. 长尾照 README 未做栏(自定义 C++ stage 类、参数驱动迭代次数等,缺口头点名,语料无实例)。

宿主项目内容插件对齐(如 NiagaraFluids)是**环境要求**而非缺陷,见 README「运行环境要求」。
