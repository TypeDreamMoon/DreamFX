#include "Workbench/SDreamFXReview.h"

#include "Dom/JsonObject.h"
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
		Layout();
	}

	void SDreamFXReview::SetLanguage(bool bInChinese)
	{
		if (bChinese != bInChinese) { bChinese = bInChinese; Layout(); }
	}

	void SDreamFXReview::Open()
	{
		if (!Report && Error.IsEmpty()) { Capabilities(); }
	}

	void SDreamFXReview::Capabilities()
	{
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("capabilities"));
		const auto Result = MakeShared<FJsonObject>();
		Report.Reset();
		Error.Reset();
		if (RunNativeAction(Request, Result, Error)) { Report = Result; }
		Layout();
	}

	TSharedRef<SWidget> SDreamFXReview::ReportView()
	{
		if (!Report)
		{
			return SNew(STextBlock).AutoWrapText(true).Text(FText::FromString(Error)).ColorAndOpacity(Skin().Warning);
		}
		FString Details;
		FJsonSerializer::Serialize(Report.ToSharedRef(), TJsonWriterFactory<>::Create(&Details));
		const auto Backend = Report->GetObjectField(TEXT("backend"));
		const FString Summary = Report->GetStringField(TEXT("engineVersion")) + TEXT("   ·   ")
			+ Report->GetStringField(TEXT("rhi")) + TEXT("\n")
			+ WB("编辑", "Edit").ToString() + TEXT("   ") + Backend->GetStringField(TEXT("edit"))
			+ TEXT("    /    ") + WB("图", "Graph").ToString() + TEXT("   ") + Backend->GetStringField(TEXT("graph"));
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(STextBlock).Tag("CheckSummary").AutoWrapText(true).Text(FText::FromString(Summary))
				.Font(FTheme::Font(10, true)).ColorAndOpacity(Skin().Text)
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,8)
			[
				SNew(STextBlock).Font(FTheme::Font(9)).AutoWrapText(true).ColorAndOpacity(Skin().Muted)
				.Text(WB("当前编辑器能力。未运行编译或画面验证。", "Editor capabilities. No compile or frame validation ran."))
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
				]
				+ SVerticalBox::Slot().FillHeight(1)[ReportView()]
			]
		];
	}
}

#undef WB
