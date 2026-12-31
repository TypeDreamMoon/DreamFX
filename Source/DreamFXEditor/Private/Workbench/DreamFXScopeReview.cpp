#include "Workbench/SDreamFXReview.h"

#include "Dom/JsonObject.h"
#include "Generation/DreamFXProvenance.h"
#include "Native/DreamFXNativeService.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Workbench/DreamFXWorkbenchTheme.h"

#define WB(Chinese, English) Tr(TEXT(Chinese), TEXT(English))

namespace UE::DreamFX::Editor
{
	using namespace Workbench;

	bool SDreamFXReview::SendScope(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result)
	{
		Selection.Problem.Reset();
		if (!bProjectAsset || !Target.IsValid() || Selection.Location.IsEmpty()
			|| (Selection.bSource ? !FProvenance::IsSourceLocationCurrent(Target.Get(), Selection.Location)
				: Target->GetPathName() != Selection.Location))
		{
			Selection.Problem = WB("目标已更改，请重新加载系统。", "Target changed. Reload the system.").ToString();
			return false;
		}
		Request->SetStringField(Selection.bSource ? TEXT("source") : TEXT("asset"), Selection.Location);
		if (!RunNativeAction(Request, Result, Selection.Problem))
		{
			if (Result->HasField(TEXT("candidates")))
			{
				FString Candidates;
				FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Candidates));
				Selection.Problem += TEXT("\n") + Candidates;
			}
			return false;
		}
		return true;
	}

	void SDreamFXReview::Outline(bool bSource, int32 Offset)
	{
		Selection = {};
		Selection.bSource = bSource;
		Selection.Location = bSource ? SourceFile : GetPathNameSafe(Target.Get());
		Selection.Offset = Offset;
		bShowScopes = true;
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("outline"));
		Request->SetNumberField(TEXT("offset"), Offset);
		const auto Result = MakeShared<FJsonObject>();
		if (SendScope(Request, Result)) { Selection.Page = Result; }
		Layout();
	}

	void SDreamFXReview::ReadScope(const FString& Path, const FString& Revision)
	{
		Selection.Detail.Reset();
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("readScope"));
		Request->SetStringField(TEXT("scope"), Path);
		const auto Result = MakeShared<FJsonObject>();
		if (SendScope(Request, Result))
		{
			FString Canonical, Current, Package;
			if (Revision.IsEmpty() || !Result->TryGetStringField(TEXT("scope"), Canonical) || Canonical != Path
				|| !Result->TryGetStringField(TEXT("revision"), Current) || Current != Revision
				|| (Selection.bSource && (!Result->TryGetStringField(TEXT("package"), Package)
					|| Package != Target->GetOutermost()->GetName())))
			{
				Selection.Problem = WB("声明或目标已更改，请重新读取大纲。", "Declaration or target changed. Refresh the outline.").ToString();
			}
			else { Selection.Detail = Result; }
		}
		Layout();
	}

	TSharedRef<SWidget> SDreamFXReview::ScopeView()
	{
		auto& T = Skin();
		auto View = SNew(SVerticalBox);
		const FText Location = FText::FromString(Selection.Location);
		View->AddSlot().AutoHeight().Padding(0,0,0,6)
		[
			SNew(STextBlock).Text(Location).ToolTipText(Location).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			.Font(FTheme::Font(9)).ColorAndOpacity(T.Muted)
		];
		if (!Selection.Problem.IsEmpty())
		{
			View->AddSlot().FillHeight(1)
			[
				SNew(SMultiLineEditableTextBox).Tag("ScopeProblem").Text(FText::FromString(Selection.Problem))
				.IsReadOnly(true).AutoWrapText(true).Font(FTheme::Font(9)).ReadOnlyForegroundColor(T.Warning)
			];
		}
		else if (Selection.Page)
		{
			View->AddSlot().FillHeight(1)[Selection.Detail ? ScopeDetails() : ScopeList()];
		}
		return View;
	}

	TSharedRef<SWidget> SDreamFXReview::ScopeList()
	{
		auto& T = Skin();
		const auto& Page = Selection.Page;
		const auto& Items = Page->GetArrayField(TEXT("scopes"));
		auto List = SNew(SScrollBox).ScrollBarThickness(FVector2D(5, 5));
		for (const auto& Value : Items)
		{
			const auto Row = Value->AsObject();
			const FString Path = Row->GetStringField(TEXT("scope"));
			const FString Revision = Row->GetStringField(TEXT("revision"));
			const FString Name = Row->GetStringField(TEXT("name")) + TEXT("    ·    ") + Row->GetStringField(TEXT("kind"));
			FString Summary;
			Row->TryGetStringField(TEXT("summary"), Summary);
			List->AddSlot().Padding(0,0,3,3)
			[
				SNew(SButton).Tag("ScopeRow").ButtonStyle(&T.Subtle).ContentPadding(FMargin(8,5)).HAlign(HAlign_Fill)
				.ToolTipText(FText::FromString(Summary.IsEmpty() ? Path : Path + TEXT("\n") + Summary))
				.OnClicked_Lambda([this, Path, Revision]
				{
					ReadScope(Path, Revision);
					return FReply::Handled();
				})
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()[ Label(FText::FromString(Name), T.Text, 10, true) ]
					+ SVerticalBox::Slot().AutoHeight().Padding(0,3,0,0)
					[ SNew(STextBlock).Tag("ScopePath").Text(FText::FromString(Path)).ColorAndOpacity(T.Muted)
						.Font(FTheme::Font(9)).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ]
				]
			];
		}
		int32 Next = 0;
		Page->TryGetNumberField(TEXT("nextOffset"), Next);
		const FString Range = FString::Printf(TEXT("%d–%d / %d"), Selection.Offset + 1, Selection.Offset + Items.Num(),
			Page->GetIntegerField(TEXT("total")));
		const FText Mode = Selection.bSource ? WB("磁盘源码", "Source file") :
			Page->GetBoolField(TEXT("dirty")) ? WB("未保存资产", "Unsaved asset") : WB("内存资产", "Loaded asset");
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,6)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
				[ Label(FText::FromString(Mode.ToString() + TEXT("    ") + Range), T.Text, 10, true) ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ Press("FirstScopes", NAME_None, WB("首页", "First"), [this]{ Outline(Selection.bSource); }, T.Plain, Selection.Offset > 0, 26) ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ Press("NextScopes", "Next", WB("下页", "Next"), [this, Next]{ Outline(Selection.bSource, Next); }, T.Plain, Next > Selection.Offset, 26) ]
			]
			+ SVerticalBox::Slot().FillHeight(1)[List]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,6,0,0)
			[ Label(WB("选择声明以读取完整内容", "Select a row to read its full scope"), T.Muted, 9) ];
	}

	TSharedRef<SWidget> SDreamFXReview::ScopeDetails()
	{
		auto& T = Skin();
		const auto& Detail = Selection.Detail;
		FString Evidence;
		FJsonSerializer::Serialize(Detail.ToSharedRef(), TJsonWriterFactory<>::Create(&Evidence));
		FString Text;
		if (Selection.bSource && Detail->TryGetStringField(TEXT("text"), Text)) { Evidence = Text + TEXT("\n\n") + Evidence; }
		const FText Scope = FText::FromString(Detail->GetStringField(TEXT("scope")));
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,6)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[ Press("BackToOutline", "Prev", WB("大纲", "Outline"), [this]{ Outline(Selection.bSource, Selection.Offset); }, T.Plain) ]
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(6,0,0,0)
				[ SNew(STextBlock).Text(Scope).ToolTipText(Scope).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					.ColorAndOpacity(T.Text).Font(FTheme::Font(10, true)) ]
			]
			+ SVerticalBox::Slot().FillHeight(1)
			[ SNew(SMultiLineEditableTextBox).Tag("ScopeDetails").IsReadOnly(true).AutoWrapText(true)
				.Font(FTheme::Font(9)).Text(FText::FromString(Evidence)) ];
	}
}

#undef WB
