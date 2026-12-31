#include "Workbench/SDreamFXReview.h"

#include "Dom/JsonObject.h"
#include "Generation/DreamFXProvenance.h"
#include "Misc/Paths.h"
#include "Native/DreamFXNativeService.h"
#include "Native/DreamFXScopesInternal.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Workbench/DreamFXTuning.h"
#include "Widgets/Layout/SBorder.h"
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
		if (!ConfirmSwitch()) { return; }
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
		if (bBusy || Selection.Detail) { return; }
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
			else
			{
				Selection.Detail = Result;
				if (Selection.bSource && Result->GetBoolField(TEXT("local")) && Result->GetBoolField(TEXT("literalCandidate"))
					&& !Result->HasField(TEXT("diskBlocked")))
				{
					Result->TryGetStringField(TEXT("value"), Selection.Original);
				}
				else if (!Selection.bSource && !Result->GetBoolField(TEXT("managed")) && Result->GetBoolField(TEXT("editable")))
				{
					Result->GetObjectField(TEXT("detail"))->TryGetStringField(TEXT("value"), Selection.Original);
				}
				Selection.Proposed = Selection.Original;
			}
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
		if (!Selection.Problem.IsEmpty() && !Selection.Detail)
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

	void SDreamFXReview::InspectFields()
	{
		if (bBusy || !Selection.Detail || Selection.Proposal || Selection.Receipt) { return; }
		if (Selection.Schema)
		{
			Selection.Schema.Reset();
			Layout();
			return;
		}
		const FString Path = Selection.Detail->GetStringField(TEXT("scope"));
		const auto Query = MakeShared<FJsonObject>();
		Query->SetStringField(TEXT("action"), TEXT("schema"));
		Query->SetStringField(TEXT("scope"), Path);
		const auto Reply = MakeShared<FJsonObject>();
		{
			TGuardValue<bool> Guard(bBusy, true);
			if (SendScope(Query, Reply))
			{
				FString Revision;
				if (!Reply->TryGetStringField(TEXT("revision"), Revision)
					|| Revision != Selection.Detail->GetStringField(TEXT("revision")))
				{
					Selection.Problem = WB("所选内容已更改，请重新读取大纲。", "Selection changed. Read the outline again.").ToString();
				}
				else if (!Reply->HasField(TEXT("inputs")) && !Reply->HasField(TEXT("fields")))
				{
					Selection.Problem = WB("此声明没有可列出的属性。", "No fields for this declaration.").ToString();
				}
				else { Selection.Schema = Reply; }
			}
		}
		Layout();
	}

	TSharedRef<SWidget> SDreamFXReview::FieldList()
	{
		auto& T = Skin();
		const bool bInputs = Selection.Schema->HasField(TEXT("inputs"));
		const auto& Fields = Selection.Schema->GetArrayField(bInputs ? TEXT("inputs") : TEXT("fields"));
		TSharedRef<SScrollBox> Rows = SNew(SScrollBox).Tag("ScopeFieldList");
		TArray<TPair<FString, TWeakPtr<SWidget>>> SearchRows;
		int32 Shown = 0;
		for (const auto& Item : Fields)
		{
			const auto& Row = Item->AsObject();
			const FString Name = Row->GetStringField(TEXT("name"));
			const bool bVisible = !bInputs || Row->GetBoolField(TEXT("visible"));
			const bool bStatic = bInputs && Row->GetBoolField(TEXT("staticSwitch"));
			const bool bSelected = Row->HasField(TEXT("selected")) && Row->GetBoolField(TEXT("selected"));
			FString Type;
			Row->TryGetStringField(bInputs ? TEXT("type") : TEXT("kind"), Type);
			FString Value, Origin, Access, Hint;
			Row->TryGetStringField(TEXT("value"), Value);
			Row->TryGetStringField(TEXT("valueState"), Origin);
			Row->TryGetStringField(TEXT("reason"), Hint);
			if (bInputs)
			{
				if (!bVisible) { Value = WB("当前隐藏", "Hidden").ToString(); }
				else if (Row->GetBoolField(TEXT("dynamic"))) { Value = WB("动态输入", "Dynamic").ToString(); }
				if (bStatic) { Access = WB("静态开关", "Static switch").ToString(); }
			}
			else
			{
				const bool bExport = Row->GetBoolField(TEXT("canExport")), bGenerate = Row->GetBoolField(TEXT("canGenerate"));
				Access = (bExport && bGenerate ? WB("可导出和生成", "Export and build") : bExport ? WB("仅导出", "Export only")
					: bGenerate ? WB("仅生成", "Build only") : WB("不可用", "Unavailable")).ToString();
				if (Origin == TEXT("undeclared")) { Value = WB("未声明", "Undeclared").ToString(); }
				else if (Origin == TEXT("ambiguous")) { Value = WB("声明不唯一", "Ambiguous").ToString(); }
				else if (Origin == TEXT("unavailable")) { Value = WB("无快照值", "Unresolved").ToString(); }
				FString Path;
				if (Row->TryGetStringField(TEXT("path"), Path)) { Hint = Hint.IsEmpty() ? Path : Path + TEXT("\n") + Hint; }
				FString Declaration;
				int32 Line = 0;
				if (Row->TryGetStringField(TEXT("declaration"), Declaration) && Row->TryGetNumberField(TEXT("line"), Line))
				{
					Hint += TEXT("\n") + Declaration + FString::Printf(TEXT("  ·  %d"), Line);
				}
			}
			const TArray<TSharedPtr<FJsonValue>>* Choices = nullptr;
			if (Row->TryGetArrayField(TEXT("choices"), Choices) || Row->TryGetArrayField(TEXT("nativeTokens"), Choices))
			{
				for (const auto& Choice : *Choices) { Hint += (Hint.IsEmpty() ? TEXT("") : TEXT("  ·  ")) + Choice->AsString(); }
			}
			const FString Summary = Type + (Access.IsEmpty() ? FString() : TEXT("    ·    ") + Access);
			const FString Tip = Name + TEXT("\n") + Summary + (Value.IsEmpty() ? FString() : TEXT("\n") + Value)
				+ (Hint.IsEmpty() ? FString() : TEXT("\n") + Hint);
			const bool bPresent = bInputs ? bVisible : Row->HasField(TEXT("value"));
			const FString SingleLine = Value.Replace(TEXT("\r"), TEXT(" ")).Replace(TEXT("\n"), TEXT(" "));
			const auto ItemView = SNew(SBorder).BorderImage(bSelected ? &T.ActiveCard : &T.Card).Padding(FMargin(9,6))
				.ToolTipText(FText::FromString(Tip))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().FillWidth(.60f).VAlign(VAlign_Center)
						[ SNew(STextBlock).Tag("FieldName").Text(FText::FromString(Name)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
							.Font(FTheme::Font(10, true)).ColorAndOpacity(!bVisible ? T.Muted : bSelected || bStatic ? T.Accent : T.Text) ]
						+ SHorizontalBox::Slot().FillWidth(.40f).VAlign(VAlign_Center).Padding(6,0,0,0)
						[ SNew(STextBlock).Tag("FieldValue").Text(FText::FromString(SingleLine)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
							.Justification(ETextJustify::Right).Font(FTheme::Font(10, bPresent))
							.ColorAndOpacity(Origin == TEXT("ambiguous") ? T.Warning : bPresent ? T.Accent : T.Muted) ]
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(0,2,0,0)
					[ SNew(STextBlock).Text(FText::FromString(Summary)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
						.Font(FTheme::Font(9)).ColorAndOpacity(T.Soft) ]
				];
			Rows->AddSlot().Padding(0,0,3,4)[ ItemView ];
			SearchRows.Emplace(Tip, TWeakPtr<SWidget>(ItemView));
			Shown += bVisible;
		}
		const FText Description = bInputs
			? FText::Format(WB("{0} / {1} 项输入可见", "{0} of {1} inputs visible"), FText::AsNumber(Shown), FText::AsNumber(Fields.Num()))
			: Selection.bSource ? WB("源码声明", "Declared in source") : WB("当前资产快照", "Live asset snapshot");
		const auto MatchCount = SNew(STextBlock).Tag("FieldMatchCount").Font(FTheme::Font(9))
			.ColorAndOpacity(T.Soft).Text(FText::AsNumber(Fields.Num()));
		const auto Empty = SNew(STextBlock).Tag("NoFieldMatches").ColorAndOpacity(T.Muted).Font(FTheme::Font(10))
			.Text(WB("没有匹配的字段", "No matching fields")).Visibility(Fields.IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed);
		const auto Search = SNew(SSearchBox).Tag("FieldSearch").DelayChangeNotificationsWhileTyping(false)
			.HintText(WB("搜索字段、类型或值", "Find a field, type or value"))
			.OnTextChanged_Lambda([Rows, MatchCount, Empty, Items = MoveTemp(SearchRows)](const FText& Text)
			{
				const FString Filter = Text.ToString().TrimStartAndEnd();
				int32 Matches = 0;
				for (const auto& Pair : Items)
				{
					if (const auto Item = Pair.Value.Pin())
					{
						const bool bMatch = Filter.IsEmpty() || Pair.Key.Contains(Filter, ESearchCase::IgnoreCase);
						Item->SetVisibility(bMatch ? EVisibility::Visible : EVisibility::Collapsed);
						Matches += bMatch;
					}
				}
				MatchCount->SetText(FText::AsNumber(Matches));
				Empty->SetVisibility(Matches ? EVisibility::Collapsed : EVisibility::Visible);
				Rows->ScrollToStart();
			});
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight()[ Search ]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,6,6,6)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1)[ Label(Description, T.Soft, 9, true) ]
				+ SHorizontalBox::Slot().AutoWidth()[ MatchCount ]
			]
			+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0,4)[ Empty ]
			+ SVerticalBox::Slot().FillHeight(1)[ Rows ];
	}

	TSharedRef<SWidget> SDreamFXReview::ChangeSummary()
	{
		auto& T = Skin();
		const auto& Proposal = Selection.Proposal;
		const FString TargetName = Selection.bSource ? FPaths::GetCleanFilename(Selection.Location)
			: Target.IsValid() ? Target->GetName() : Selection.Location;
		const FText Destination = Selection.bSource ? WB("源码文件", "Source file")
			: Selection.bNativeTransaction ? WB("内存中的原件", "Live asset") : WB("临时副本", "Temporary copy");
		const auto Body = SNew(SVerticalBox).Tag("ChangeSummary");
		auto Row = [&](const FText& Key, const FText& Value, const FSlateColor& Color)
		{
			Body->AddSlot().AutoHeight().Padding(0, 4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(.33f).VAlign(VAlign_Center)
				[ Label(Key, T.Muted, 9) ]
				+ SHorizontalBox::Slot().FillWidth(.67f).VAlign(VAlign_Center)
				[ SNew(STextBlock).Text(Value).ToolTipText(Value).ColorAndOpacity(Color)
					.Font(FTheme::Font(10, true)).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ]
			];
		};
		Body->AddSlot().AutoHeight().Padding(0,0,0,9)
		[
			SNew(SBorder).BorderImage(&T.SoftRound).BorderBackgroundColor(T.Raised).Padding(FMargin(11,10))
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[ Glyph("Check", 16.f, T.Accent) ]
				+ SHorizontalBox::Slot().FillWidth(1).Padding(8,0,0,0).VAlign(VAlign_Center)
				[ Label(WB("副本验证通过", "Validated on a copy"), T.Text, 10, true) ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[ Label(WB("未写入", "Unsaved"), T.Muted, 9) ]
			]
		];
		const FText Difference = FText::FromString(Proposal->GetStringField(TEXT("oldValue")) + TEXT("   →   ")
			+ Proposal->GetStringField(TEXT("newValue")));
		FString Name;
		Selection.Detail->TryGetStringField(TEXT("name"), Name);
		Body->AddSlot().AutoHeight().Padding(0,0,0,8)
		[
			SNew(SBorder).BorderImage(&T.Card).Padding(FMargin(12,10))
			[
				SNew(SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot().FillWidth(1)
					[ Label(FText::FromString(Name), T.Text, 10, true) ]
					+ SHorizontalBox::Slot().AutoWidth()
					[ Label(WB("当前值  →  预演值", "Current  →  Proposed"), T.Muted, 9) ]
				]
				+ SVerticalBox::Slot().AutoHeight().Padding(0,5,0,0)
				[ SNew(STextBlock).Tag("ReviewDiff").Text(Difference).ToolTipText(Difference)
					.AutoWrapText(true).ColorAndOpacity(T.Accent).Font(FTheme::Font(15, true)) ]
			]
		];
		Row(WB("更改范围", "Destination"), Destination, T.Text);
		Row(WB("目标", "Target"), FText::FromString(TargetName), T.Soft);
		FString Type;
		if (Proposal->TryGetStringField(TEXT("type"), Type) || Selection.Detail->TryGetStringField(TEXT("type"), Type))
		{
			Row(WB("参数类型", "Value type"), FText::FromString(Type), T.Text);
		}
		int32 Line = 0;
		if (Selection.Detail->TryGetNumberField(TEXT("line"), Line))
		{
			Row(WB("所在行", "Source line"), FText::AsNumber(Line), T.Text);
		}
		auto References = [&](const TCHAR* Field, const FText& Caption)
		{
			const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
			if (!Proposal->TryGetArrayField(Field, Items)) { return; }
			TArray<FString> Names;
			for (const auto& Item : *Items)
			{
				FString Path;
				if (Item && Item->TryGetString(Path) && !Path.IsEmpty()) { Names.Add(Path); }
			}
			if (Names.Num() != Items->Num() || Names.IsEmpty()) { Row(Caption, FText::AsNumber(Items->Num()), T.Soft); return; }
			const FString Preview = FString::Join(Names, TEXT("\n"));
			const FString Short = FPaths::GetCleanFilename(Names[0]);
			const FString Display = Names.Num() == 1 ? Short : FString::Printf(TEXT("%s   +%d"), *Short, Names.Num() - 1);
			Body->AddSlot().AutoHeight().Padding(0,4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(.33f).VAlign(VAlign_Center)[ Label(Caption, T.Muted, 9) ]
				+ SHorizontalBox::Slot().FillWidth(.67f).VAlign(VAlign_Center)
				[ SNew(STextBlock).Text(FText::FromString(Display)).ToolTipText(FText::FromString(Preview))
					.ColorAndOpacity(T.Soft).Font(FTheme::Font(10, true)).OverflowPolicy(ETextOverflowPolicy::Ellipsis) ]
			];
		};
		References(TEXT("dependencies"), WB("依赖项", "Dependencies"));
		References(TEXT("consumers"), WB("引用方", "Consumers"));
		const FString Revision = Selection.Detail->GetStringField(TEXT("revision"));
		Row(WB("读取版本", "Revision"), FText::FromString(Revision.Left(12)), T.Soft);
		const auto View = SNew(SScrollBox);
		View->AddSlot().Padding(1,0,6,0)[ Body ];
		return View;
	}

	TSharedRef<SWidget> SDreamFXReview::ScopeDetails()
	{
		auto& T = Skin();
		const auto& Detail = Selection.Detail;
		FString Evidence;
		const auto& Snapshot = Selection.Receipt ? Selection.Receipt : Selection.Proposal ? Selection.Proposal : Detail;
		FJsonSerializer::Serialize(Snapshot.ToSharedRef(), TJsonWriterFactory<>::Create(&Evidence));
		FString Text;
		if (Selection.bSource && !Selection.Receipt && !Selection.Proposal && Detail->TryGetStringField(TEXT("text"), Text))
		{
			Evidence = Text + TEXT("\n\n") + Evidence;
		}
		if (!Selection.Problem.IsEmpty()) { Evidence = Selection.Problem + TEXT("\n\n") + Evidence; }
		const FText Scope = FText::FromString(Detail->GetStringField(TEXT("scope")));
		FString Kind;
		Detail->TryGetStringField(TEXT("kind"), Kind);
		const bool bFields = !Selection.Receipt && !Selection.Proposal && (Kind == TEXT("module") || Kind == TEXT("input")
			|| Kind == TEXT("emitter") || Kind == TEXT("system") || Kind == TEXT("setting") || Kind == TEXT("settings")
			|| Scope.ToString() == TEXT("/"));
		const bool bCanSummarize = Selection.Proposal && !Selection.Receipt && Selection.Problem.IsEmpty();
		const TSharedRef<SWidget> Contents = Selection.Schema ? FieldList()
			: bCanSummarize && !Selection.bRawProposal ? ChangeSummary() : StaticCastSharedRef<SWidget>(
			SNew(SMultiLineEditableTextBox).Tag("ScopeDetails").IsReadOnly(true).AutoWrapText(true)
				.Font(FTheme::Font(9)).Text(FText::FromString(Evidence)));
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,6)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[ Press("BackToOutline", "Prev", WB("大纲", "Outline"), [this]{ Outline(Selection.bSource, Selection.Offset); }, T.Plain) ]
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(6,0,0,0)
				[ SNew(STextBlock).Text(Scope).ToolTipText(Scope).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					.ColorAndOpacity(T.Text).Font(FTheme::Font(10, true)) ]
				+ SHorizontalBox::Slot().AutoWidth().Padding(4,0,0,0)
				[ SNew(SBox).Visibility(bFields ? EVisibility::Visible : EVisibility::Collapsed)
					[ Press("InspectFields", NAME_None, Selection.Schema ? WB("详情", "Details") : WB("字段", "Fields"),
						[this]{ InspectFields(); }, T.Subtle, !bBusy, 26) ] ]
				+ SHorizontalBox::Slot().AutoWidth()
				[ SNew(SBox).Visibility(bCanSummarize ? EVisibility::Visible : EVisibility::Collapsed)
					[ Press("ProposalDetails", NAME_None, Selection.bRawProposal ? WB("摘要", "Summary") : WB("详情", "Details"),
						[this]{ Selection.bRawProposal = !Selection.bRawProposal; Layout(); }, T.Subtle, !bBusy, 26) ] ]
			]
			+ SVerticalBox::Slot().FillHeight(1)[Contents]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,8,0,0)
			[ SNew(SBox).Visibility(Selection.Schema ? EVisibility::Collapsed : EVisibility::Visible)[EditValue()] ];
	}

	TSharedRef<FJsonObject> SDreamFXReview::ValueRequest(const TCHAR* Action) const
	{
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), Action);
		Request->SetStringField(TEXT("scope"), Selection.Detail->GetStringField(TEXT("scope")));
		Request->SetStringField(TEXT("revision"), Selection.Detail->GetStringField(TEXT("revision")));
		Request->SetStringField(TEXT("value"), Selection.Proposed);
		if (!Selection.bSource)
		{
			Request->SetStringField(TEXT("target"), Selection.bNativeTransaction ? TEXT("native") : TEXT("transient"));
		}
		return Request;
	}

	void SDreamFXReview::PreviewValue()
	{
		if (bBusy || !Selection.Detail || Selection.Original.IsEmpty() || Selection.Proposal) { return; }
		TGuardValue<bool> Guard(bBusy, true);
		const auto Result = MakeShared<FJsonObject>();
		if (SendScope(ValueRequest(TEXT("previewEdit")), Result))
		{
			FString Id, Old, Changed;
			if (!Result->TryGetStringField(TEXT("reviewId"), Id) || Id.IsEmpty()
				|| !Result->TryGetStringField(TEXT("oldValue"), Old) || Old != Selection.Original
				|| !Result->TryGetStringField(TEXT("newValue"), Changed) || Changed.IsEmpty())
			{
				Selection.Problem = WB("缺少完整差异，请重读。", "Incomplete review. Read the scope again.").ToString();
			}
			else { Selection.Proposal = Result; Selection.bRawProposal = false; }
		}
		Layout();
	}

	TSharedRef<SWidget> SDreamFXReview::EditValue()
	{
		auto& T = Skin();
		if (Selection.Receipt) { return EditResult(); }
		if (Selection.Original.IsEmpty())
		{
			return Label(WB("此声明只读", "Read-only declaration"), T.Muted, 9);
		}
		auto View = SNew(SVerticalBox);
		if (Selection.Proposal)
		{
			if (Selection.bRawProposal || !Selection.Problem.IsEmpty())
			{
				const FText Diff = FText::FromString(Selection.Original + TEXT("   →   ")
					+ Selection.Proposal->GetStringField(TEXT("newValue")));
				View->AddSlot().AutoHeight().Padding(0,0,0,6)
				[ SNew(STextBlock).Tag("ReviewDiff").Text(Diff).AutoWrapText(true).ColorAndOpacity(T.Text).Font(FTheme::Font(10, true)) ];
			}
			auto Actions = SNew(SHorizontalBox);
			Actions->AddSlot().FillWidth(1)
			[ Press("ReviseValue", "Edit", WB("继续编辑", "Revise"), [this]{ Selection.Proposal.Reset(); Layout(); }, T.Subtle) ];
			FText Caption = WB("保存到 .dfs", "Save to .dfs");
			if (!Selection.bSource)
			{
				Caption = Selection.bNativeTransaction ? WB("应用到资产", "Apply to asset") : WB("应用到副本", "Apply to copy");
			}
			{
				View->AddSlot().AutoHeight().Padding(0,0,0,6)
				[
					SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(T.Warning).Font(FTheme::Font(9))
					.Text_Lambda([this]
					{
						if (!CanPublish()) { return WB("请先处理未应用的预览参数。", "Resolve preview overrides in Parameters first."); }
						if (Selection.bSource)
						{
							return WB("仅保存此项到磁盘。请先处理外部编辑器的未保存文本。",
								"Save one value to disk. Resolve unsaved external text first.");
						}
						return Selection.bNativeTransaction ?
							WB("仅更改内存中的原件，稍后单独保存。", "Edit the live original. Save separately.") :
							WB("仅更改临时预览副本。", "Change the private preview only.");
					})
				];
				Actions->AddSlot().FillWidth(1).Padding(5,0,0,0)
				[ Press("PublishValue", "Check", Caption, [this]{ PublishValue(); }, T.Action,
					TAttribute<bool>::CreateLambda([this]{ return CanPublish(); })) ];
			}
			View->AddSlot().AutoHeight()[Actions];
			return View;
		}
		if (!Selection.Problem.IsEmpty())
		{
			View->AddSlot().AutoHeight().Padding(0,0,0,6)
			[ Label(WB("操作失败，详情见上方。", "Action failed. See details above."), T.Warning, 9) ];
		}
		if (!Selection.bSource)
		{
			View->AddSlot().AutoHeight().Padding(0,0,0,6)
			[
				SNew(SCheckBox).Tag("NativeTransaction")
				.IsChecked(Selection.bNativeTransaction ? ECheckBoxState::Checked : ECheckBoxState::Unchecked)
				.OnCheckStateChanged_Lambda([this](ECheckBoxState State){ Selection.bNativeTransaction = State == ECheckBoxState::Checked; })
				[ Label(WB("允许原生事务（默认仅临时副本）", "Allow native transaction (default is copy only)"), T.Text, 9) ]
			];
		}
		View->AddSlot().AutoHeight()
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1)
			[ SNew(SEditableTextBox).Tag("ScopeValue").Style(&T.Edit).Text(FText::FromString(Selection.Proposed))
				.OnTextChanged_Lambda([this](const FText& Value)
				{
					if (!bBusy && !Selection.Proposal) { Selection.Proposed = Value.ToString(); }
				}) ]
			+ SHorizontalBox::Slot().AutoWidth()
			[ Press("DiscardValue", "Revert", FText::GetEmpty(), [this]
			{
				Selection.Proposed = Selection.Original;
				Selection.Problem.Reset();
				Selection.bNativeTransaction = false;
				Layout();
			}, T.Plain) ]
			+ SHorizontalBox::Slot().AutoWidth().Padding(5,0,0,0)
			[ Press("PreviewValue", "Find", WB("预演", "Review edit"), [this]{ PreviewValue(); }, T.Action) ]
		];
		return View;
	}

	bool SDreamFXReview::CanPublish() const
	{
		const auto Session = Tuning.Pin();
		return !bBusy && Session && Session->CountChanges() == 0 && Target.IsValid();
	}

	void SDreamFXReview::PublishValue()
	{
		if (!CanPublish() || !Selection.Detail || !Selection.Proposal || Selection.Receipt) { return; }
		const auto Request = ValueRequest(TEXT("applyEdit"));
		Request->SetStringField(TEXT("reviewId"), Selection.Proposal->GetStringField(TEXT("reviewId")));
		Request->SetArrayField(TEXT("selected"), { MakeShared<FJsonValueString>(Request->GetStringField(TEXT("scope"))) });
		// A failed or interrupted attempt also invalidates the UI's approval.
		Selection.Proposal.Reset();
		AcceptResult(Request);
	}

	void SDreamFXReview::AcceptResult(const TSharedRef<FJsonObject>& Request)
	{
		TGuardValue<bool> Guard(bBusy, true);
		const auto Result = MakeShared<FJsonObject>();
		if (SendScope(Request, Result))
		{
			Selection.Receipt = Result;
			Selection.Original.Reset();
			Selection.Proposed.Reset();
			Report.Reset();
			UNiagaraSystem* Draft = nullptr;
			if (!Selection.bSource && !Selection.bNativeTransaction)
			{
				FString Path;
				if (Result->TryGetStringField(TEXT("draftAsset"), Path) && !Path.IsEmpty())
				{
					Draft = FindObject<UNiagaraSystem>(nullptr, *Path);
				}
				if (!IsValid(Draft) || Draft->GetOuter() != GetTransientPackage() || !Draft->HasAnyFlags(RF_Transient)
					|| Draft->HasAnyFlags(RF_Public | RF_Standalone) || Draft == Target.Get())
				{
					Draft = nullptr;
					Selection.Problem = WB("找不到已验证的预览副本。", "The validated draft is unavailable.").ToString();
				}
			}
			if (const auto Session = Tuning.Pin())
			{
				Session->ReadOnlyReason = Draft ?
					WB("正在预览临时副本。重新加载可恢复原件。", "Viewing a draft. Reload to return to the original.").ToString() :
					WB("局部编辑后请重新加载。", "Reload after the scope edit.").ToString();
			}
			OnResult.ExecuteIfBound(Draft);
		}
		else
		{
			// Preserve conflict paths and recovery instructions, including backup names.
			FString Evidence;
			FJsonSerializer::Serialize(Result, TJsonWriterFactory<>::Create(&Evidence));
			Selection.Problem += TEXT("\n") + Evidence;
		}
		Layout();
	}

	void SDreamFXReview::RestoreSource(bool bUndo)
	{
		const auto& Receipt = Selection.Receipt;
		if (!CanPublish() || !Selection.bSource || !Receipt || Selection.bBuilt || !Selection.Problem.IsEmpty()) { return; }
		const FString Action = bUndo ? TEXT("undoEdit") : TEXT("redoEdit");
		if (Receipt->GetStringField(TEXT("nextAction")) != Action) { return; }
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), Action);
		for (const TCHAR* Key : { TEXT("scope"), TEXT("reviewId"), TEXT("revision") })
		{
			Request->SetStringField(Key, Receipt->GetStringField(Key));
		}
		Request->SetArrayField(TEXT("selected"), { MakeShared<FJsonValueString>(Receipt->GetStringField(TEXT("scope"))) });
		AcceptResult(Request);
	}

	void SDreamFXReview::BuildSource()
	{
		const auto& Receipt = Selection.Receipt;
		if (!CanPublish() || !Selection.bSource || !Selection.Detail || !Receipt || !Receipt->GetBoolField(TEXT("needsBuild"))
			|| Selection.bBuilt || !Selection.Problem.IsEmpty()) { return; }
		TGuardValue<bool> Guard(bBusy, true);
		const FString Scope = Receipt->GetStringField(TEXT("scope"));
		const FString Revision = Receipt->GetStringField(TEXT("revision"));
		const FString Package = Receipt->GetStringField(TEXT("package"));
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("source"), Selection.Location);
		// Use the exact source bytes that contributed to the revision. Reopening the path
		// after validation could compile a replacement file with a different destination.
		SourceScopes::FSnapshot State;
		if (!IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage()
			|| Scope.IsEmpty() || Revision.IsEmpty() || Package.IsEmpty() || !Receipt->GetBoolField(TEXT("sourceWritten"))
			|| !FPaths::IsSamePath(Receipt->GetStringField(TEXT("source")), Selection.Location)
			|| Scope != Selection.Detail->GetStringField(TEXT("scope")) || Package != Selection.Detail->GetStringField(TEXT("package"))
			|| !State.Read(Request, Selection.Problem) || !State.Find(Scope, MakeShared<FJsonObject>(), Selection.Problem)
			|| !State.ReadOnly.IsEmpty() || State.bBuffer || State.bDirty || State.System != Target
			|| !FPaths::IsSamePath(State.Source.Path, Selection.Location) || State.Package != Package || State.Revision(Scope) != Revision)
		{
			if (Selection.Problem.IsEmpty())
			{
				Selection.Problem = WB("构建前目标有变，请重新审查。", "Target changed before the build. Review again.").ToString()
					+ TEXT(" ") + State.ReadOnly;
			}
		}
		else
		{
			Selection.bBuilt = FWorkbenchTuning::BuildReviewed(Target.Get(), State.Source, Package, Selection.Problem);
			Receipt->SetBoolField(TEXT("assetBuilt"), Selection.bBuilt);
			if (Selection.bBuilt)
			{
				Receipt->SetBoolField(TEXT("assetSaved"), true);
				Receipt->SetBoolField(TEXT("needsBuild"), false);
				Receipt->RemoveField(TEXT("nextAction"));
			}
		}
		Layout();
	}

	void SDreamFXReview::SaveNative()
	{
		const auto& Receipt = Selection.Receipt;
		if (!CanPublish() || Selection.bSource || !Selection.bNativeTransaction || !Receipt
			|| !Selection.Problem.IsEmpty() || !Receipt->GetBoolField(TEXT("pendingSave"))
			|| Receipt->GetStringField(TEXT("asset")) != Selection.Location) { return; }
		const auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("saveSelected"));
		Request->SetStringField(TEXT("scope"), Receipt->GetStringField(TEXT("scope")));
		Request->SetStringField(TEXT("revision"), Receipt->GetStringField(TEXT("revision")));
		Request->SetArrayField(TEXT("selected"), { MakeShared<FJsonValueString>(Selection.Location) });
		AcceptResult(Request);
	}

	TSharedRef<SWidget> SDreamFXReview::NativeResult()
	{
		auto& T = Skin();
		if (!Selection.bNativeTransaction)
		{
			return Label(WB("已应用到临时副本，原件未更改。", "Applied to a temporary copy only."), T.Text, 10);
		}
		if (!Selection.Receipt->GetBoolField(TEXT("pendingSave")))
		{
			if (!Selection.Receipt->GetBoolField(TEXT("saved")) || Selection.Receipt->GetBoolField(TEXT("dirty")))
			{
				return Label(WB("未能确认保存，请检查资产。", "Save unconfirmed. Inspect the asset."), T.Warning, 10);
			}
			return Label(WB("资产已保存，请重新加载。", "Asset saved. Reload to refresh."), T.Text, 10);
		}
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,6)
			[
				SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(T.Warning).Font(FTheme::Font(9))
				.Text(WB("原件已更改，尚未保存。可在编辑器的撤销历史中检查此次重力修改。",
					"Original changed in memory. Check Edit Niagara Gravity in the editor undo history."))
			]
			+ SVerticalBox::Slot().AutoHeight()
			[ Press("SaveNative", "Check", WB("仅保存此资产", "Save this asset only"), [this]{ SaveNative(); }, T.Action,
				TAttribute<bool>::CreateLambda([this]{ return CanPublish(); })) ];
	}

	TSharedRef<SWidget> SDreamFXReview::EditResult()
	{
		auto& T = Skin();
		if (!Selection.Problem.IsEmpty()) { return Label(WB("操作失败，请查看详情。", "Action failed. Check details."), T.Warning, 9); }
		if (!Selection.bSource) { return NativeResult(); }
		if (Selection.bBuilt)
		{
			return SNew(STextBlock).Tag("BuildComplete").ColorAndOpacity(T.Text).Font(FTheme::Font(10))
				.Text(WB("资产已构建并保存，请重新加载。", "Asset built and saved. Reload to refresh."));
		}
		const bool bUndo = Selection.Receipt->GetStringField(TEXT("nextAction")) == TEXT("undoEdit");
		auto Actions = SNew(SHorizontalBox);
		auto Enabled = TAttribute<bool>::CreateLambda([this]{ return CanPublish(); });
		Actions->AddSlot().FillWidth(1)
		[ Press(bUndo ? "UndoSource" : "RedoSource", "Revert",
			bUndo ? WB("撤销源码", "Undo file edit") : WB("重做源码", "Redo file edit"),
			[this, bUndo]{ RestoreSource(bUndo); }, T.Subtle, Enabled) ];
		const bool bNeedsBuild = Selection.Receipt->GetBoolField(TEXT("needsBuild"));
		if (bNeedsBuild)
		{
			Actions->AddSlot().FillWidth(1).Padding(5,0,0,0)
			[ Press("BuildSource", "Check", WB("构建源码", "Build source"), [this]{ BuildSource(); }, T.Action, Enabled) ];
		}
		return SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,6)
			[ Label(bNeedsBuild ? WB("源码已保存，资产待构建。", "Source saved. Asset needs a build.") :
				WB("已恢复原始源码。", "Original source restored."), T.Text, 10, true) ]
			+ SVerticalBox::Slot().AutoHeight()[Actions];
	}
}

#undef WB
