#include "DreamFXMenus.h"

#include "DreamFXAssetCommands.h"

#include "ContentBrowserMenuContexts.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Misc/MessageDialog.h"
#include "NiagaraEmitter.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Toolkits/AssetEditorToolkitMenuContext.h"
#include "UI/DreamFXPullReview.h"
#include "Workbench/DreamFXWorkbench.h"

#define LOCTEXT_NAMESPACE "DreamFXMenus"

namespace UE::DreamFX::Editor
{
	namespace
	{
		const FName DreamFXMenuOwner(TEXT("DreamFXEditor"));

		FDelegateHandle GStartupCallbackHandle;
		bool bGMenusRegistered = false;

		FText DreamFXMenuText(const FText& Default, const TCHAR* Chinese)
		{
			return FInternationalization::Get().GetCurrentLanguage()->GetTwoLetterISOLanguageName() == TEXT("zh")
				? FText::AsCultureInvariant(Chinese) : Default;
		}

		FSlateIcon Icon(const TCHAR* Name)
		{
			return FSlateIcon(FAppStyle::GetAppStyleSetName(), Name);
		}

		// A refused first build may leave an asset without a provenance stamp.
		void AddBuildSafetyReview(FToolMenuSection& Section, TWeakObjectPtr<UNiagaraSystem> WeakSystem)
		{
			Section.AddMenuEntry(
				TEXT("DreamFX.ReviewBuildLosses"),
				DreamFXMenuText(LOCTEXT("ReviewLosses", "Latest Build Safety Report…"), TEXT("最新构建安全报告…")),
				DreamFXMenuText(LOCTEXT("ReviewLossesTooltip", "Read the most recent recorded build decision and proposed value losses for this system."),
					TEXT("查看此系统最近一次构建审查的决定和可能丢失的值。")),
				Icon(TEXT("Icons.Adjust")),
				FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
				{
					FDreamFXPullReview::Open(WeakSystem.Get(), true);
				})));
		}

		/**
		 * The DreamFX submenu for one system, in whichever of its two states applies.
		 *
		 * A generated asset and an imported one need opposite things: the first wants a way back to its
		 * text, the second wants a way *into* text. Showing both sets at once would offer *Adopt* on an
		 * asset that already has a source, which is the one command that must never run twice.
		 */
		void PopulateSystemMenu(UToolMenu* Menu, TWeakObjectPtr<UNiagaraSystem> WeakSystem)
		{
			UNiagaraSystem* System = WeakSystem.Get();
			if (System == nullptr)
			{
				return;
			}

			Menu->FindOrAddSection(TEXT("DreamFX.Preview")).AddMenuEntry(
				TEXT("DreamFX.SystemWorkbench"),
				DreamFXMenuText(LOCTEXT("SystemWorkbench", "Preview in DreamFX Workbench"), TEXT("在 DreamFX 工作台中预览")),
				DreamFXMenuText(LOCTEXT("SystemWorkbenchHint", "Tune exposed parameters on a temporary copy of this system."),
					TEXT("在系统的临时副本上调整公开参数，预览效果。")),
				Icon(TEXT("Icons.Adjust")),
				FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
				{
					FDreamFXWorkbench::Open(WeakSystem.Get());
				})));

			if (FDreamFXCommands::HasProvenance(System))
			{
				FToolMenuSection& Section = Menu->FindOrAddSection(
					TEXT("DreamFX.SourceActions"), DreamFXMenuText(LOCTEXT("SourceSection", "Source"), TEXT("源文件")));

				Section.AddMenuEntry(
					TEXT("DreamFX.OpenSource"),
					DreamFXMenuText(LOCTEXT("OpenSourceLabel", "Open Source"), TEXT("打开源码")),
					DreamFXMenuText(LOCTEXT("OpenSourceTooltip", "Open the .dfs this asset was generated from, in VSCode."),
						TEXT("在 VS Code 中打开生成此资产的 .dfs 源文件。")),
					Icon(TEXT("Icons.OpenInExternalEditor")),
					FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
					{
						FDreamFXCommands::OpenSource(WeakSystem.Get());
					})));

				Section.AddMenuEntry(
					TEXT("DreamFX.RebuildFromSource"),
					DreamFXMenuText(LOCTEXT("RebuildFromSourceLabel", "Rebuild from Source"), TEXT("从源文件重建")),
					DreamFXMenuText(LOCTEXT("RebuildFromSourceTooltip", "Rebuild this asset from its .dfs, as if the file had just been saved."),
						TEXT("使用 .dfs 重新构建此资产，效果与保存该文件相同。")),
					Icon(TEXT("Icons.Refresh")),
					FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
					{
						FDreamFXCommands::RebuildFromSource(WeakSystem.Get());
					})));

				// The reverse of Rebuild from Source. Both menus that show this submenu -- the Content
				// Browser's and the Niagara system editor's toolbar -- therefore get it from here.
				Section.AddMenuEntry(
					TEXT("DreamFX.PullIntoSource"),
					DreamFXMenuText(LOCTEXT("PullIntoSourceLabel", "Write Back to Source…"), TEXT("写回源文件…")),
					DreamFXMenuText(LOCTEXT("PullIntoSourceTooltip", "Compare the source and asset side by side, then choose which values to write into the .dfs."),
						TEXT("并排比较源文件和资产中的值，勾选要写回 .dfs 的项。")),
					Icon(TEXT("Icons.Save")),
					FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
					{
						FDreamFXPullReview::Open(WeakSystem.Get());
					})));

				AddBuildSafetyReview(Section, WeakSystem);
				Section.AddMenuEntry(
					TEXT("DreamFX.VerifyAsset"),
					DreamFXMenuText(LOCTEXT("VerifyAssetLabel", "Verify"), TEXT("验证")),
					DreamFXMenuText(LOCTEXT("VerifyAssetTooltip", "Check this asset against its .dfs without writing anything."),
						TEXT("对照 .dfs 检查此资产，不写入任何内容。")),
					Icon(TEXT("Icons.Adjust")),
					FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
					{
						FDreamFXCommands::VerifyAsset(WeakSystem.Get());
					})));
				return;
			}

			FToolMenuSection& Section = Menu->FindOrAddSection(
				TEXT("DreamFX.DecompileActions"), DreamFXMenuText(LOCTEXT("DecompileSection", "Decompiler"), TEXT("反编译")));

			AddBuildSafetyReview(Section, WeakSystem);
			Section.AddMenuEntry(
				TEXT("DreamFX.ExportDfs"),
				DreamFXMenuText(LOCTEXT("ExportDfsLabel", "Export .dfs"), TEXT("导出 .dfs")),
				DreamFXMenuText(LOCTEXT("ExportDfsTooltip", "Export this Niagara System to a DreamFXLang .dfs source file and open it. The asset is not modified; anything the language cannot express is listed at the top of the file."),
					TEXT("将此 Niagara 系统导出为 DreamFXLang 的 .dfs 源文件并打开。原资产保持不变，无法用源文件表达的内容会列在文件开头。")),
				Icon(TEXT("Icons.Save")),
				FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
				{
					FDreamFXCommands::ExportSystem(WeakSystem.Get());
				})));

			Section.AddMenuEntry(
				TEXT("DreamFX.Adopt"),
				DreamFXMenuText(LOCTEXT("AdoptLabel", "Adopt (take over as a DFX source)"), TEXT("用源文件接管资产（Adopt）")),
				DreamFXMenuText(LOCTEXT("AdoptTooltip", "Write this asset's source into the real DFX root, rebuild the asset from it, and verify the round trip. From then on the text is the source of truth. Refused when anything about the asset cannot be expressed, or when another .dfs already generates it."),
					TEXT("将源文件写入 DFX 源码根目录，重建资产并验证结果。此后以源文件为准。如果资产有无法表达的内容，或已有其他 .dfs 生成此资产，将拒绝接管。")),
				Icon(TEXT("Icons.Import")),
				FUIAction(FExecuteAction::CreateLambda([WeakSystem]()
				{
					FDreamFXCommands::AdoptSystem(WeakSystem.Get());
				})));
		}

		void AddSystemSubMenu(FToolMenuSection& Section, UNiagaraSystem* System)
		{
			Section.AddSubMenu(
				TEXT("DreamFX.SystemActions"),
				LOCTEXT("SystemActionsLabel", "DreamFX"),
				DreamFXMenuText(LOCTEXT("SystemActionsTooltip", "DreamFX actions for this Niagara System. Requires exactly one selected asset."),
					TEXT("查看此 Niagara 系统的 DreamFX 操作。仅限单选。")),
				FNewToolMenuDelegate::CreateStatic(&PopulateSystemMenu, TWeakObjectPtr<UNiagaraSystem>(System)),
				false,
				Icon(TEXT("Icons.Settings")));
		}

		/**
		 * The emitter submenu: one entry, because a standalone emitter has no round trip.
		 *
		 * A .dfe describes something that is copied into a system rather than something that generates
		 * an asset, so there is nothing to stamp with provenance, nothing to rebuild, and nothing to
		 * verify against -- Export is the whole surface.
		 */
		void PopulateEmitterMenu(UToolMenu* Menu, TWeakObjectPtr<UNiagaraEmitter> WeakEmitter)
		{
			if (!WeakEmitter.IsValid())
			{
				return;
			}

			FToolMenuSection& Section = Menu->FindOrAddSection(
				TEXT("DreamFX.DecompileActions"), DreamFXMenuText(LOCTEXT("DecompileSection", "Decompiler"), TEXT("反编译")));

			Section.AddMenuEntry(
				TEXT("DreamFX.ExportDfe"),
				DreamFXMenuText(LOCTEXT("ExportDfeLabel", "Export .dfe"), TEXT("导出 .dfe")),
				DreamFXMenuText(LOCTEXT("ExportDfeTooltip", "Export this emitter to a DreamFXLang .dfe source file and open it. The emitter is read through a throwaway host system, so what comes back is what it contributes when a system uses it."),
					TEXT("通过临时系统读取此发射器，将它在系统中实际提供的内容导出为 DreamFXLang 的 .dfe 源文件并打开。")),
				Icon(TEXT("Icons.Save")),
				FUIAction(FExecuteAction::CreateLambda([WeakEmitter]()
				{
					FDreamFXCommands::ExportEmitter(WeakEmitter.Get());
				})));
		}

		void PopulateEmitterAssetMenu(FToolMenuSection& InSection)
		{
			const UContentBrowserAssetContextMenuContext* Context =
				UContentBrowserAssetContextMenuContext::FindContextWithAssets(InSection);
			if (Context == nullptr || Context->SelectedAssets.Num() != 1)
			{
				return;
			}

			UNiagaraEmitter* Emitter = Cast<UNiagaraEmitter>(Context->SelectedAssets[0].GetAsset());
			if (Emitter == nullptr)
			{
				return;
			}

			InSection.AddSubMenu(
				TEXT("DreamFX.EmitterActions"),
				LOCTEXT("EmitterActionsLabel", "DreamFX"),
				DreamFXMenuText(LOCTEXT("EmitterActionsTooltip", "DreamFX actions for this Niagara Emitter. Requires exactly one selected asset."),
					TEXT("查看此 Niagara 发射器的 DreamFX 操作。仅限单选。")),
				FNewToolMenuDelegate::CreateStatic(&PopulateEmitterMenu, TWeakObjectPtr<UNiagaraEmitter>(Emitter)),
				false,
				Icon(TEXT("Icons.Settings")));
		}

		/**
		 * The DreamFX submenu for one standalone script -- the asset kind .dfm builds.
		 *
		 * Only the Source state exists: a .dfm-generated script is always generated (there is no
		 * script decompiler yet), so an unstamped script offers nothing. The three entries are the
		 * same UObject-based commands the system menu uses; the stamp recorded by the module
		 * generator is what OpenSource/Rebuild/Verify resolve against.
		 */
		void PopulateScriptMenu(UToolMenu* Menu, TWeakObjectPtr<UNiagaraScript> WeakScript)
		{
			UNiagaraScript* Script = WeakScript.Get();
			if (Script == nullptr || !FDreamFXCommands::HasProvenance(Script))
			{
				return;
			}

			FToolMenuSection& Section = Menu->FindOrAddSection(
				TEXT("DreamFX.SourceActions"), DreamFXMenuText(LOCTEXT("ScriptSourceSection", "Source"), TEXT("源文件")));

			Section.AddMenuEntry(
				TEXT("DreamFX.ScriptOpenSource"),
				DreamFXMenuText(LOCTEXT("ScriptOpenSourceLabel", "Open Source"), TEXT("打开源码")),
				DreamFXMenuText(LOCTEXT("ScriptOpenSourceTooltip", "Open the .dfm this script was generated from, in VSCode."),
					TEXT("在 VS Code 中打开生成此脚本的 .dfm 源文件。")),
				Icon(TEXT("Icons.OpenInExternalEditor")),
				FUIAction(FExecuteAction::CreateLambda([WeakScript]()
				{
					FDreamFXCommands::OpenSource(WeakScript.Get());
				})));

			Section.AddMenuEntry(
				TEXT("DreamFX.ScriptRebuildFromSource"),
				DreamFXMenuText(LOCTEXT("ScriptRebuildFromSourceLabel", "Rebuild from Source"), TEXT("从源文件重建")),
				DreamFXMenuText(LOCTEXT("ScriptRebuildFromSourceTooltip", "Rebuild this script from its .dfm, as if the file had just been saved."),
					TEXT("使用 .dfm 重新构建此脚本，效果与保存该文件相同。")),
				Icon(TEXT("Icons.Refresh")),
				FUIAction(FExecuteAction::CreateLambda([WeakScript]()
				{
					FDreamFXCommands::RebuildFromSource(WeakScript.Get());
				})));

			Section.AddMenuEntry(
				TEXT("DreamFX.ScriptVerifyAsset"),
				DreamFXMenuText(LOCTEXT("ScriptVerifyAssetLabel", "Verify"), TEXT("验证")),
				DreamFXMenuText(LOCTEXT("ScriptVerifyAssetTooltip", "Check this script against its .dfm without writing anything."),
					TEXT("对照 .dfm 检查此脚本，不写入任何内容。")),
				Icon(TEXT("Icons.Adjust")),
				FUIAction(FExecuteAction::CreateLambda([WeakScript]()
				{
					FDreamFXCommands::VerifyAsset(WeakScript.Get());
				})));
		}

		/** Content Browser right-click for standalone scripts (.dfm-built modules and dynamic inputs). */
		void PopulateScriptAssetMenu(FToolMenuSection& InSection)
		{
			const UContentBrowserAssetContextMenuContext* Context =
				UContentBrowserAssetContextMenuContext::FindContextWithAssets(InSection);
			if (Context == nullptr || Context->SelectedAssets.Num() != 1)
			{
				return;
			}

			// Unlike a system's, a script's submenu has only the Source state, so a script DreamFX did not
			// generate -- every stock module and dynamic input -- would get an entry that opens onto nothing.
			UNiagaraScript* Script = Cast<UNiagaraScript>(Context->SelectedAssets[0].GetAsset());
			if (Script == nullptr || !FDreamFXCommands::HasProvenance(Script))
			{
				return;
			}

			InSection.AddSubMenu(
				TEXT("DreamFX.ScriptActions"),
				LOCTEXT("ScriptActionsLabel", "DreamFX"),
				DreamFXMenuText(LOCTEXT("ScriptActionsTooltip", "DreamFX actions for this Niagara Script. Requires exactly one selected asset."),
					TEXT("查看此 Niagara 脚本的 DreamFX 操作。仅限单选。")),
				FNewToolMenuDelegate::CreateStatic(&PopulateScriptMenu, TWeakObjectPtr<UNiagaraScript>(Script)),
				false,
				Icon(TEXT("Icons.Settings")));
		}

		/** Content Browser right-click. Single selection only, same limit DreamShader ships. */
		void PopulateSystemAssetMenu(FToolMenuSection& InSection)
		{
			const UContentBrowserAssetContextMenuContext* Context =
				UContentBrowserAssetContextMenuContext::FindContextWithAssets(InSection);
			if (Context == nullptr || Context->SelectedAssets.Num() != 1)
			{
				return;
			}

			// GetAsset() loads the package. It is the only way to read provenance and decide which of
			// the two states applies, and by right-click time the asset is usually resident anyway.
			UNiagaraSystem* System = Cast<UNiagaraSystem>(Context->SelectedAssets[0].GetAsset());
			if (System == nullptr)
			{
				return;
			}

			AddSystemSubMenu(InSection, System);
		}

		/**
		 * Niagara system editor toolbar.
		 *
		 * `AssetEditor.Niagara.ToolBar` is shared: FNiagaraSystemToolkit, FNiagaraSimCacheToolkit,
		 * FNiagaraParameterDefinitionsToolkit, FNiagaraParameterCollectionToolkit and
		 * FNiagaraStatelessEmitterTemplateToolkit all return the toolkit name "Niagara". So the first
		 * step is to find a UNiagaraSystem among the edited objects and add nothing when there is none
		 * -- otherwise a DreamFX button appears on a sim cache, where every entry would misfire.
		 */
		void PopulateSystemEditorToolbar(FToolMenuSection& InSection)
		{
			const UAssetEditorToolkitMenuContext* Context = InSection.FindContext<UAssetEditorToolkitMenuContext>();
			if (Context == nullptr)
			{
				return;
			}

			UNiagaraSystem* System = nullptr;
			for (UObject* Object : Context->GetEditingObjects())
			{
				if (UNiagaraSystem* Candidate = Cast<UNiagaraSystem>(Object))
				{
					System = Candidate;
					break;
				}
			}

			if (System == nullptr)
			{
				return;
			}

			InSection.AddEntry(FToolMenuEntry::InitComboButton(
				TEXT("DreamFX.SystemToolbarMenu"),
				FUIAction(),
				FNewToolMenuChoice(FNewToolMenuDelegate::CreateStatic(
					&PopulateSystemMenu, TWeakObjectPtr<UNiagaraSystem>(System))),
				LOCTEXT("SystemToolbarLabel", "DreamFX"),
				DreamFXMenuText(LOCTEXT("SystemToolbarTooltip", "DreamFX actions for this Niagara System."),
					TEXT("查看此 Niagara 系统的 DreamFX 操作。")),
				Icon(TEXT("Icons.Settings"))));
		}

		/**
		 * Niagara script editor toolbar (`AssetEditor.NiagaraScriptEditor.ToolBar`) -- the editor
		 * that opens for a standalone UNiagaraScript, exactly the asset kind .dfm builds.
		 * Same combo-button shape as the system editor toolbar, and only on a script DreamFX generated:
		 * the menu behind it has nothing for any other, and that editor opens for every stock module.
		 */
		void PopulateScriptEditorToolbar(FToolMenuSection& InSection)
		{
			const UAssetEditorToolkitMenuContext* Context = InSection.FindContext<UAssetEditorToolkitMenuContext>();
			if (Context == nullptr)
			{
				return;
			}

			UNiagaraScript* Script = nullptr;
			for (UObject* Object : Context->GetEditingObjects())
			{
				if (UNiagaraScript* Candidate = Cast<UNiagaraScript>(Object))
				{
					Script = Candidate;
					break;
				}
			}

			if (Script == nullptr || !FDreamFXCommands::HasProvenance(Script))
			{
				return;
			}

			InSection.AddEntry(FToolMenuEntry::InitComboButton(
				TEXT("DreamFX.ScriptToolbarMenu"),
				FUIAction(),
				FNewToolMenuChoice(FNewToolMenuDelegate::CreateStatic(
					&PopulateScriptMenu, TWeakObjectPtr<UNiagaraScript>(Script))),
				LOCTEXT("ScriptToolbarLabel", "DreamFX"),
				DreamFXMenuText(LOCTEXT("ScriptToolbarTooltip", "DreamFX actions for this Niagara Script."),
					TEXT("查看此 Niagara 脚本的 DreamFX 操作。")),
				Icon(TEXT("Icons.Settings"))));
		}

		/**
		 * The Dream-family combo button, shared with DreamShader and DreamGUI. Each of the three
		 * plugins keeps its own copy of this function (shapes shared, packages not): every one
		 * tries to add the combo, a FindEntry check makes that idempotent, and the entry belongs
		 * to the owner name "DreamToolsShared" which no module ever unregisters -- otherwise
		 * unloading whichever plugin won the race would take the other plugins' door with it.
		 * The combo opens the shared menu "DreamTools.OpenInVSCode"; each plugin adds its own
		 * section there under its own owner.
		 */
		/**
		 * A whole-tree rebuild behind a confirmation: it sits one menu row under the workspace
		 * openers, and a mis-click costs minutes. Every rebuild entry in the Dream menu asks first.
		 */
		bool ConfirmRebuildAllDreamFX()
		{
			return FMessageDialog::Open(EAppMsgType::YesNo,
				DreamFXMenuText(LOCTEXT("RebuildAllConfirm",
					"Rebuild every DreamFX .dfs, .dfe and .dfm source file?\n\n"
					"This rebuilds all generated Niagara assets and can take several minutes on a large tree."),
					TEXT("要重建所有 DreamFX 源文件（.dfs、.dfe 和 .dfm）吗？\n\n此操作会重新构建所有生成的 Niagara 资产。项目较大时可能需要几分钟。")))
				== EAppReturnType::Yes;
		}

		void EnsureDreamToolsCombo()
		{
			UToolMenus* ToolMenus = UToolMenus::Get();
			const FName SharedMenuName(TEXT("DreamTools.Actions"));

			if (!ToolMenus->IsMenuRegistered(SharedMenuName))
			{
				FToolMenuOwnerScoped SharedOwner(TEXT("DreamToolsShared"));
				ToolMenus->RegisterMenu(SharedMenuName);
			}

			UToolMenu* Toolbar = ToolMenus->ExtendMenu(TEXT("LevelEditor.LevelEditorToolBar.AssetsToolBar"));
			if (Toolbar == nullptr)
			{
				return;
			}
			FToolMenuSection& Section = Toolbar->FindOrAddSection(TEXT("DreamTools"));
			if (Section.FindEntry(TEXT("DreamTools.OpenWorkspaceCombo")) != nullptr)
			{
				return;
			}

			FToolMenuOwnerScoped SharedOwner(TEXT("DreamToolsShared"));
			Section.AddEntry(FToolMenuEntry::InitComboButton(
				TEXT("DreamTools.OpenWorkspaceCombo"),
				FUIAction(),
				FNewToolMenuChoice(FOnGetContent::CreateLambda([]
				{
					return UToolMenus::Get()->GenerateWidget(TEXT("DreamTools.Actions"), FToolMenuContext());
				})),
				LOCTEXT("DreamToolsComboLabel", "Dream"),
				DreamFXMenuText(LOCTEXT("DreamToolsComboTooltip",
					"Dream-family language tools: open a source workspace in VSCode, or rebuild a whole source tree (DreamShader / DreamFX / DreamUI)."),
					TEXT("在 VS Code 中打开源码工作区，或按工具重建全部源文件（DreamShader、DreamFX 或 DreamUI）。")),
				Icon(TEXT("Icons.OpenInExternalEditor"))));
		}

		void RegisterMenusInternal()
		{
			if (bGMenusRegistered || IsEngineExitRequested() || GExitPurge || UToolMenus::Get() == nullptr)
			{
				return;
			}
			bGMenusRegistered = true;

			FToolMenuOwnerScoped MenuOwner(DreamFXMenuOwner);

			// --- Tools menu -------------------------------------------------------------------
			if (UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu(TEXT("LevelEditor.MainMenu.Tools")))
			{
				FToolMenuSection& Section = ToolsMenu->FindOrAddSection(TEXT("DreamFX"));
				Section.AddMenuEntry(
					TEXT("DreamFX.Workbench"),
					DreamFXMenuText(LOCTEXT("Workbench", "DreamFX Workbench"), TEXT("DreamFX 特效工作台")),
					DreamFXMenuText(LOCTEXT("WorkbenchHint", "Create from a template or preview a Niagara system with parameter overrides."),
						TEXT("从模板创建特效，或在 Niagara 系统的副本上调整参数并预览。")),
					Icon(TEXT("Icons.Adjust")),
					FUIAction(FExecuteAction::CreateLambda([] { FDreamFXWorkbench::Open(); })));
				Section.AddMenuEntry(
					TEXT("DreamFX.RebuildAll"),
					DreamFXMenuText(LOCTEXT("RebuildAllLabel", "Rebuild DFX"), TEXT("重建全部 DFX")),
					DreamFXMenuText(LOCTEXT("RebuildAllTooltip", "Rebuild every DreamFX .dfs, .dfe and .dfm source file, as if each had just been saved. Asks first."),
						TEXT("重建所有 DreamFX 源文件（.dfs、.dfe 和 .dfm），效果与逐一保存相同。执行前会请你确认。")),
					Icon(TEXT("Icons.Refresh")),
					FUIAction(FExecuteAction::CreateLambda([]
					{
						if (ConfirmRebuildAllDreamFX())
						{
							FDreamFXCommands::RebuildAll();
						}
					})));
				Section.AddMenuEntry(
					TEXT("DreamFX.VerifyAll"),
					DreamFXMenuText(LOCTEXT("VerifyAllLabel", "Verify DFX"), TEXT("验证全部 DFX")),
					DreamFXMenuText(LOCTEXT("VerifyAllTooltip", "Check every generated asset against its source without writing anything."),
						TEXT("对照源文件检查所有生成的资产，不写入任何内容。")),
					Icon(TEXT("Icons.Adjust")),
					FUIAction(FExecuteAction::CreateStatic(&FDreamFXCommands::VerifyAll)));
				Section.AddMenuEntry(
					TEXT("DreamFX.OpenWorkspace"),
					DreamFXMenuText(LOCTEXT("OpenWorkspaceLabel", "Open DreamFX Workspace (VSCode)"), TEXT("打开 DreamFX 工作区（VS Code）")),
					DreamFXMenuText(LOCTEXT("OpenWorkspaceTooltip", "Rewrite DreamFX.code-workspace in the project's DreamFX source directory from the current source roots and open it in VSCode, or Notepad if VSCode is unavailable."),
						TEXT("按当前源码根目录，在项目的 DreamFX 源码目录中重新生成 DreamFX.code-workspace，并用 VS Code 打开。若 VS Code 不可用，则用记事本打开。")),
					Icon(TEXT("Icons.OpenInExternalEditor")),
					FUIAction(FExecuteAction::CreateStatic(&FDreamFXCommands::OpenWorkspace)));
			}

			// --- Level Editor toolbar ---------------------------------------------------------
			// Both toolbar buttons moved into the Dream-family combo: three plugins, one button, and
			// the whole-tree rebuild now asks before it runs.
			EnsureDreamToolsCombo();
			if (UToolMenu* SharedMenu = UToolMenus::Get()->ExtendMenu(TEXT("DreamTools.Actions")))
			{
				FToolMenuSection& SharedSection = SharedMenu->FindOrAddSection(TEXT("DreamFX"),
					LOCTEXT("DreamFXSharedSectionLabel", "DreamFX"));
				SharedSection.AddMenuEntry(
					TEXT("DreamFX.OpenWorkspaceShared"),
					DreamFXMenuText(LOCTEXT("OpenWorkspaceSharedLabel", "DreamFX Workspace"), TEXT("DreamFX 工作区")),
					DreamFXMenuText(LOCTEXT("OpenWorkspaceToolbarTooltip", "Open the DreamFX source workspace in VSCode, or Notepad if VSCode is unavailable."),
						TEXT("用 VS Code 打开 DreamFX 源码工作区。若 VS Code 不可用，则用记事本打开。")),
					Icon(TEXT("Icons.OpenInExternalEditor")),
					FUIAction(FExecuteAction::CreateStatic(&FDreamFXCommands::OpenWorkspace)));
				SharedSection.AddMenuEntry(
					TEXT("DreamFX.RebuildAllShared"),
					DreamFXMenuText(LOCTEXT("RebuildAllSharedLabel", "Rebuild DFX"), TEXT("重建全部 DFX")),
					DreamFXMenuText(LOCTEXT("RebuildAllSharedTooltip", "Rebuild every DreamFX .dfs, .dfe and .dfm source file, as if each had just been saved. Asks first."),
						TEXT("重建所有 DreamFX 源文件（.dfs、.dfe 和 .dfm），效果与逐一保存相同。执行前会请你确认。")),
					Icon(TEXT("Icons.Refresh")),
					FUIAction(FExecuteAction::CreateLambda([]
					{
						if (ConfirmRebuildAllDreamFX())
						{
							FDreamFXCommands::RebuildAll();
						}
					})));
			}

			// --- Content Browser right-click --------------------------------------------------
			if (UToolMenu* SystemAssetMenu = UE::ContentBrowser::ExtendToolMenu_AssetContextMenu(
				UNiagaraSystem::StaticClass()))
			{
				FToolMenuSection& Section = SystemAssetMenu->FindOrAddSection(TEXT("GetAssetActions"));
				Section.AddDynamicEntry(
					TEXT("DreamFX.SystemAssetActions"),
					FNewToolMenuSectionDelegate::CreateStatic(&PopulateSystemAssetMenu));
			}

			if (UToolMenu* EmitterAssetMenu = UE::ContentBrowser::ExtendToolMenu_AssetContextMenu(
				UNiagaraEmitter::StaticClass()))
			{
				FToolMenuSection& Section = EmitterAssetMenu->FindOrAddSection(TEXT("GetAssetActions"));
				Section.AddDynamicEntry(
					TEXT("DreamFX.EmitterAssetActions"),
					FNewToolMenuSectionDelegate::CreateStatic(&PopulateEmitterAssetMenu));
			}

			if (UToolMenu* ScriptAssetMenu = UE::ContentBrowser::ExtendToolMenu_AssetContextMenu(
				UNiagaraScript::StaticClass()))
			{
				FToolMenuSection& Section = ScriptAssetMenu->FindOrAddSection(TEXT("GetAssetActions"));
				Section.AddDynamicEntry(
					TEXT("DreamFX.ScriptAssetActions"),
					FNewToolMenuSectionDelegate::CreateStatic(&PopulateScriptAssetMenu));
			}

			// --- Niagara system editor toolbar ------------------------------------------------
			if (UToolMenu* SystemEditorToolbar = UToolMenus::Get()->ExtendMenu(TEXT("AssetEditor.Niagara.ToolBar")))
			{
				FToolMenuSection& Section = SystemEditorToolbar->FindOrAddSection(TEXT("DreamFX"));
				Section.AddDynamicEntry(
					TEXT("DreamFX.SystemEditorToolbarActions"),
					FNewToolMenuSectionDelegate::CreateStatic(&PopulateSystemEditorToolbar));
			}

			// --- Niagara script editor toolbar ------------------------------------------------
			// The standalone UNiagaraScript editor: the asset kind .dfm builds.
			if (UToolMenu* ScriptEditorToolbar = UToolMenus::Get()->ExtendMenu(TEXT("AssetEditor.NiagaraScriptEditor.ToolBar")))
			{
				FToolMenuSection& Section = ScriptEditorToolbar->FindOrAddSection(TEXT("DreamFX"));
				Section.AddDynamicEntry(
					TEXT("DreamFX.ScriptEditorToolbarActions"),
					FNewToolMenuSectionDelegate::CreateStatic(&PopulateScriptEditorToolbar));
			}
		}
	}

	void FDreamFXMenus::Register()
	{
		// UToolMenus may not exist yet at module startup, and the menus it extends certainly do not.
		// The startup callback is the engine's own answer to that ordering.
		GStartupCallbackHandle = UToolMenus::RegisterStartupCallback(
			FSimpleMulticastDelegate::FDelegate::CreateStatic(&RegisterMenusInternal));
	}

	void FDreamFXMenus::Unregister()
	{
		if (GStartupCallbackHandle.IsValid())
		{
			UToolMenus::UnRegisterStartupCallback(GStartupCallbackHandle);
			GStartupCallbackHandle.Reset();
		}

		if (!IsEngineExitRequested() && !GExitPurge && UToolMenus::Get() != nullptr)
		{
			FDreamFXWorkbench::Shutdown();
			UToolMenus::Get()->UnregisterOwnerByName(DreamFXMenuOwner);
		}

		bGMenusRegistered = false;
	}
}

#undef LOCTEXT_NAMESPACE
