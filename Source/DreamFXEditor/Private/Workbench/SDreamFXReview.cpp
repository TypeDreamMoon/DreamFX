#include "Workbench/SDreamFXReview.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Dom/JsonObject.h"
#include "Generation/DreamFXProvenance.h"
#include "Misc/MessageDialog.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Native/DreamFXNativeService.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Workbench/DreamFXWorkbenchTheme.h"

#define WB(Chinese, English) Tr(TEXT(Chinese), TEXT(English))

namespace UE::DreamFX::Editor
{
	using namespace Workbench;

	FText SDreamFXReview::Tr(const TCHAR* Chinese, const TCHAR* English) const
	{
		return FText::FromString(bChinese ? Chinese : English);
	}

	void SDreamFXReview::Construct(const FArguments& Args)
	{
		OnClose = Args._OnClose;
		OnResult = Args._OnResult;
		Layout();
	}

	void SDreamFXReview::SetLanguage(bool bInChinese)
	{
		if (bChinese != bInChinese) { bChinese = bInChinese; Layout(); }
	}

	void SDreamFXReview::Open()
	{
		if (Selection.Receipt || (Selection.Detail && Selection.Original != Selection.Proposed)) { bShowScopes = true; Layout(); }
		else if (!bShowScopes && !Report && Error.IsEmpty()) { Capabilities(); }
	}

	bool SDreamFXReview::ConfirmSwitch() const
	{
		if (bBusy) { return false; }
		if (Selection.Receipt && Selection.bNativeTransaction && Selection.Receipt->GetBoolField(TEXT("pendingSave"))
			&& Target.IsValid() && Target->GetOutermost()->IsDirty())
		{
			return FMessageDialog::Open(EAppMsgType::YesNo,
				WB("资产仍有未保存的改动。离开后请在 Niagara 中保存，继续？",
					"The asset is still dirty. Leave this review and handle saving in Niagara?")) == EAppReturnType::Yes;
		}
		return Selection.Original.Equals(Selection.Proposed, ESearchCase::CaseSensitive) ||
			FMessageDialog::Open(EAppMsgType::YesNo, WB("放弃未应用的局部改动？", "Discard the unapplied scope edit?")) == EAppReturnType::Yes;
	}

	void SDreamFXReview::SetTarget(UNiagaraSystem* System, bool bTemplate, const TSharedPtr<FWorkbenchTuning>& InTuning)
	{
		Target = System;
		Tuning = InTuning;
		bProjectAsset = !bTemplate && Target.IsValid() && !System->HasAnyFlags(RF_Transient);
		SourceFile.Reset();
		FProvenanceStamp Stamp;
		if (bProjectAsset && FProvenance::Read(System, Stamp)) { FProvenance::ResolveSourceFile(Stamp, SourceFile); }
		Selection = {};
		bShowScopes = false;
		if (Report && Report->HasField(TEXT("cpuVm"))) { Report.Reset(); }
		Error.Reset();
		Layout();
	}

	void SDreamFXReview::Capabilities()
	{
		if (bBusy) { return; }
		bShowScopes = false;
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("capabilities"));
		const auto Result = MakeShared<FJsonObject>();
		Report.Reset();
		Error.Reset();
		if (RunNativeAction(Request, Result, Error)) { Report = Result; }
		Layout();
	}

	void SDreamFXReview::Compile(bool bStrictGpu)
	{
		if (bBusy) { return; }
		TGuardValue<bool> Guard(bBusy, true);
		bShowScopes = false;
		Report.Reset();
		Error.Reset();
		// Renderer binding refresh can dirty scripts. Never run it on the original or live viewport.
		TStrongObjectPtr<UNiagaraSystem> Copy(Target.IsValid()
			? DuplicateObject<UNiagaraSystem>(Target.Get(), GetTransientPackage()) : nullptr);
		if (!Copy)
		{
			Error = WB("无法创建临时系统。", "The system could not be copied.").ToString();
			Layout();
			return;
		}
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Copy->SetFlags(RF_Transient);
		FCompileStateInfo State;
		TArray<FString> Errors;
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			FNiagaraAdapter::RequestCompileAsync(Copy.Get(), true);
			if (!FNiagaraAdapter::WaitAndCollect(Copy.Get(), true, State, Errors, bStrictGpu)) { break; }
			TArray<FString> Stale;
			if (FNiagaraAdapter::VerifyCompiledStateCurrent(Copy.Get(), Stale)) { break; }
			// Give bindings the same second chance to converge as a source build.
			if (Pass == 1)
			{
				State.Validation.bSucceeded = false;
				State.Validation.CpuVm = ECompileCheck::Failed;
				Errors.Add(TEXT("Stale after renderer binding refresh: ") + FString::Join(Stale, TEXT(", ")));
			}
		}
		Report = State.Validation.ToJson();
		Report->SetStringField(TEXT("status"), State.StatusName);
		Report->SetStringField(TEXT("diagnostics"), FString::Join(Errors, TEXT("\n")));
		Layout();
	}

	FString SDreamFXReview::CompileSummary() const
	{
		auto Status = [this](const TCHAR* Field)
		{
			const FString Value = Report->GetStringField(Field);
			if (!bChinese) { return Value; }
			if (Value == TEXT("Passed")) { return FString(TEXT("通过")); }
			if (Value == TEXT("Failed")) { return FString(TEXT("失败")); }
			if (Value == TEXT("Pending")) { return FString(TEXT("等待中")); }
			if (Value == TEXT("TimedOut")) { return FString(TEXT("超时")); }
			if (Value == TEXT("Unavailable")) { return FString(TEXT("不可用")); }
			if (Value == TEXT("NotApplicable")) { return FString(TEXT("不适用")); }
			if (Value == TEXT("NotRun")) { return FString(TEXT("未执行")); }
			return Value;
		};
		return Report->GetStringField(TEXT("rhi")) + TEXT("   ·   ") + Report->GetStringField(TEXT("target"))
			+ TEXT("\nCPU VM   ") + Status(TEXT("cpuVm"))
			+ TEXT("\n") + WB("GPU 翻译", "GPU translation").ToString() + TEXT("   ") + Status(TEXT("gpuTranslation"))
			+ TEXT("\nShaderMap   ") + Status(TEXT("shaderMap"))
			+ TEXT("\n") + WB("材质", "Materials").ToString() + TEXT("   ") + Status(TEXT("materials"))
			+ TEXT("\n") + WB("画面验证", "Frame validation").ToString() + TEXT("   ") + Status(TEXT("frame"));
	}

	TSharedRef<SWidget> SDreamFXReview::ReportView()
	{
		if (!Report)
		{
			return SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(Error.IsEmpty() ? Skin().Muted : Skin().Warning)
				.Text(Error.IsEmpty() ? WB("请选择一项检查。", "Choose a check to run.") : FText::FromString(Error));
		}
		FString Details;
		FJsonSerializer::Serialize(Report.ToSharedRef(), TJsonWriterFactory<>::Create(&Details));
		const bool bCompile = Report->HasField(TEXT("cpuVm"));
		const bool bFailed = bCompile && !Report->GetBoolField(TEXT("succeeded"));
		FString Summary;
		FText Note;
		if (bCompile)
		{
			Summary = CompileSummary();
			const bool bStrict = Report->GetBoolField(TEXT("strictGpu"));
			Note = FText::Format(WB("{0}副本编译{1}。不含预览参数改动。", "{0}copy compile {1}. Preview overrides excluded."),
				bStrict ? WB("严格 GPU ", "Strict GPU ") : FText::GetEmpty(),
				bFailed ? WB("失败", "failed") : WB("通过", "passed"));
		}
		else
		{
			const auto Backend = Report->GetObjectField(TEXT("backend"));
			Summary = Report->GetStringField(TEXT("engineVersion")) + TEXT("   ·   ")
				+ Report->GetStringField(TEXT("rhi")) + TEXT("\n")
				+ WB("编辑", "Edit").ToString() + TEXT("   ") + Backend->GetStringField(TEXT("edit"))
				+ TEXT("    /    ") + WB("图", "Graph").ToString() + TEXT("   ") + Backend->GetStringField(TEXT("graph"));
			Note = WB("当前编辑器能力。未运行编译或画面验证。", "Editor capabilities. No compile or frame validation ran.");
		}
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(STextBlock).Tag("CheckSummary").AutoWrapText(true).Text(FText::FromString(Summary))
				.Font(FTheme::Font(10, true)).ColorAndOpacity(Skin().Text)
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,8)
			[
				SNew(STextBlock).Font(FTheme::Font(9)).AutoWrapText(true).ColorAndOpacity(bFailed ? Skin().Warning : Skin().Muted)
				.Text(Note)
			]
			+ SVerticalBox::Slot().FillHeight(1)
			[
				SNew(SMultiLineEditableTextBox).Tag("CheckDetails").IsReadOnly(true).AutoWrapText(true)
				.Font(FTheme::Font(9)).Text(FText::FromString(Details))
			];
	}

	void SDreamFXReview::Layout()
	{
		auto& T = Skin();
		ChildSlot
		[
			SNew(SBorder).BorderImage(&T.SoftRound).BorderBackgroundColor(T.Surface).Padding(FMargin(14, 12))
			.IsEnabled_Lambda([this]{ return !bBusy; })
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,10)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[ Glyph("Layers", 17, T.Accent) ]
					+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(8,0)
					[ Label(WB("审查", "Review"), T.Text, 12, true) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Press("CloseReview", "Sliders", WB("参数调节", "Parameters"), [this]{ OnClose.ExecuteIfBound(); }, T.Plain) ]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,12)
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().AutoWidth()
					[ Press("Capabilities", NAME_None, WB("编辑器能力", "Capabilities"), [this]{ Capabilities(); }, T.Subtle) ]
					+ SHorizontalBox::Slot().AutoWidth().Padding(5,0)
					[ Press("CompileCopy", NAME_None, WB("编译副本", "Compile copy"), [this]{ Compile(false); }, T.Subtle, Target.IsValid()) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Press("StrictGpu", NAME_None, WB("严格 GPU", "Strict GPU"), [this]{ Compile(true); }, T.Subtle, Target.IsValid()) ]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,10)
				[
					SNew(SHorizontalBox).Visibility(bProjectAsset ? EVisibility::Visible : EVisibility::Collapsed)
					+ SHorizontalBox::Slot().FillWidth(1).Padding(0,0,3,0)
					[ Press("SourceOutline", "Source", WB("源码大纲", "Source outline"), [this]{ Outline(true); }, T.Subtle, !SourceFile.IsEmpty()) ]
					+ SHorizontalBox::Slot().FillWidth(1).Padding(3,0,0,0)
					[ Press("AssetOutline", "Layers", WB("资产大纲", "Asset outline"), [this]{ Outline(false); }, T.Subtle) ]
				]
				+ SVerticalBox::Slot().FillHeight(1)[bShowScopes ? ScopeView() : ReportView()]
			]
		];
	}
}

#undef WB
