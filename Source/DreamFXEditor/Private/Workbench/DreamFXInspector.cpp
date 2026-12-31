#include "Workbench/SDreamFXWorkbench.h"

#include "DreamFXParser.h"
#include "Misc/MessageDialog.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Colors/SColorPicker.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SOverlay.h"
#include "Workbench/DreamFXWorkbenchTheme.h"
#include "Workbench/SDreamFXPreview.h"

#define WB(Chinese, English) Tr(TEXT(Chinese), TEXT(English))

namespace UE::DreamFX::Editor
{
	using namespace Workbench;

	TSharedRef<SWidget> SDreamFXWorkbench::Inspector()
	{
		auto& T = Skin();
		auto Reset = Press("ResetAll", "Reset", WB("全部重置", "Reset all"), [this]
		{
			for (auto& Row : Tuning->Parameters) { ResetRow(Row); }
			bChangedOnly = false;
		}, T.Plain, TAttribute<bool>::CreateLambda([this]{ return Tuning->CountChanges() > 0; }));
		auto Publish = Press("Apply", "Check", WB("应用到源码", "Apply to source"), [this]{ Apply(); }, T.Action,
			TAttribute<bool>::CreateLambda([this]{ return !bDraft && HasPreview() &&
				Tuning->ReadOnlyReason.IsEmpty() && Tuning->CountChanges() > 0; }), 35);
		Publish->SetVisibility(TAttribute<EVisibility>::CreateLambda([this]{ return bDraft ? EVisibility::Collapsed : EVisibility::Visible; }));
		return SNew(SBorder).BorderImage(&T.SoftRound).BorderBackgroundColor(T.Surface).Padding(FMargin(16, 14))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 12)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[ Glyph("Sliders", 17, T.Accent) ]
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(8,0)
				[ Label(WB("参数调节", "Parameters"), T.Text, 12, true) ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[
					SNew(SButton).Tag("ChangedOnly").ButtonStyle(&T.Plain).ContentPadding(0)
					.ToolTipText(WB("只看已修改的参数", "Show only edited parameters"))
					.OnClicked_Lambda([this]{ bChangedOnly = !bChangedOnly; return FReply::Handled(); })
					[
						SNew(SBorder).BorderImage(&T.Badge).Padding(FMargin(8,5))
						.BorderBackgroundColor_Lambda([this]{ return bChangedOnly ? Skin().Selection : Skin().Raised; })
						[
							SNew(STextBlock).Font(FTheme::Font(9, true))
							.Text_Lambda([this]
							{
								return FText::Format(WB("已修改  {0}", "Edited  {0}"), FText::AsNumber(Tuning->CountChanges()));
							})
							.ColorAndOpacity_Lambda([this]{ return bChangedOnly || Tuning->CountChanges() ? Skin().Accent : Skin().Muted; })
						]
					]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,12)
			[
				SNew(SBox).HeightOverride(34)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[ SAssignNew(Filter, SEditableTextBox).Tag("Filter").Style(&T.Search).Text(FText::FromString(Query))
						.HintText(WB("搜索参数或类型", "Find a parameter or type"))
						.OnTextChanged_Lambda([this](const FText& Value){ Query = Value.ToString().TrimStartAndEnd(); }) ]
					+ SOverlay::Slot().HAlign(HAlign_Left).VAlign(VAlign_Center).Padding(10,0)
					[ SNew(SImage).Image(T.Icon("Search")).ColorAndOpacity(T.Muted).DesiredSizeOverride(FVector2D(14,14))
						.Visibility(EVisibility::HitTestInvisible) ]
					+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Center).Padding(2,0)
					[
						SNew(SButton).Tag("ClearQuery").ButtonStyle(&T.Plain).ContentPadding(6)
						.Visibility_Lambda([this]{ return Query.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
						.OnClicked_Lambda([this] { Filter->SetText(FText::GetEmpty()); Query.Reset(); return FReply::Handled(); })
						[ Glyph("Close", 14, T.Muted) ]
					]
				]
			]
			+ SVerticalBox::Slot().FillHeight(1)
			[
				SNew(SOverlay)
				+ SOverlay::Slot()[ SAssignNew(Rows, SScrollBox).ScrollBarThickness(FVector2D(4,4)) ]
				+ SOverlay::Slot().HAlign(HAlign_Center).VAlign(VAlign_Center)
				[
					SNew(SVerticalBox).Visibility_Lambda([this]
					{
						return Tuning->Parameters.ContainsByPredicate([this](const FTuningParameter& Row){ return Visible(Row); })
							? EVisibility::Collapsed : EVisibility::Visible;
					})
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0,8)
					[ Glyph("Sliders", 27, T.Muted) ]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center)
					[
						SNew(STextBlock).ColorAndOpacity(T.Soft).Font(FTheme::Font(10))
						.Text_Lambda([this]{ return Tuning->Parameters.IsEmpty() ? WB("此系统没有公开参数","No exposed parameters") :
							WB("没有匹配的参数","No matches"); })
					]
					+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Center).Padding(0,10)
					[
						SNew(SButton).ButtonStyle(&T.Subtle).ContentPadding(FMargin(10,6))
						.Visibility_Lambda([this]{ return Tuning->Parameters.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible; })
						.OnClicked_Lambda([this] { bChangedOnly = false; Filter->SetText(FText::GetEmpty()); Query.Reset(); return FReply::Handled(); })
						[ Label(WB("清除筛选", "Clear filters"), T.Accent, 9, true) ]
					]
				]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 11)
			[
				SNew(SBox).HeightOverride(1)[ SNew(SImage).Image(&T.Flat).ColorAndOpacity(T.Edge) ]
			]
			+ SVerticalBox::Slot().AutoHeight()
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)[Reset]
				+ SHorizontalBox::Slot().FillWidth(1).HAlign(HAlign_Right).VAlign(VAlign_Center)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()[Publish]
					+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Center)
					[ SNew(STextBlock).Font(FTheme::Font(9)).ColorAndOpacity(T.Muted)
						.Text(WB("创建时保留调整", "Kept on create"))
						.Visibility_Lambda([this]{return bDraft ? EVisibility::Visible : EVisibility::Collapsed;}) ]
				]
			]
		];
	}

	bool SDreamFXWorkbench::Visible(const FTuningParameter& Row) const
	{
		return (!bChangedOnly || Row.Changed()) && (Query.IsEmpty() || Row.Name.ToString().Contains(Query)
			|| Row.Type.Contains(Query) || Groups.FindRef(Row.Name).Contains(Query));
	}

	void SDreamFXWorkbench::BuildRows()
	{
		Rows->ClearChildren();
		Rows->ScrollToStart();
		Groups.Reset();
		Descriptions.Reset();
		if (!Tuning->Source.Text.IsEmpty())
		{
			FDocument Doc;
			FDiagnosticSink Diagnostics;
			if (FParser::ParseText(Tuning->Source.Text, Tuning->Source.Path, Doc, Diagnostics))
			{
				for (const FParameterDecl& P : Doc.Parameters)
				{
					const FName Key(*(FString(TEXT("User.")) + P.Name));
					auto Read = [&](const TCHAR* NameKey, TMap<FName, FString>& Out)
					{
						const FAttribute* Field = P.FindAttribute(NameKey);
						if (Field && Field->Value && !Field->Value->Text.IsEmpty()) { Out.Add(Key, Field->Value->Text); }
					};
					Read(TEXT("Group"), Groups);
					Read(TEXT("Description"), Descriptions);
				}
			}
		}
		TArray<FString> Sections;
		for (const auto& Row : Tuning->Parameters) { Sections.AddUnique(Groups.FindRef(Row.Name)); }
		for (const FString& Section : Sections)
		{
			if (Sections.Num() > 1 || !Section.IsEmpty())
			{
				Rows->AddSlot().Padding(0,10,0,6)
				[
					SNew(STextBlock).Text(Section.IsEmpty() ? WB("其他", "Other") : FText::FromString(Section)).Font(FTheme::Font(9, true))
					.ColorAndOpacity(Skin().Accent).Visibility_Lambda([this, Section]
					{
						return Tuning->Parameters.ContainsByPredicate([&](const FTuningParameter& Item)
						{
							return Groups.FindRef(Item.Name) == Section && Visible(Item);
						}) ? EVisibility::Visible : EVisibility::Collapsed;
					})
				];
			}
			for (auto& Row : Tuning->Parameters)
			{
				if (Groups.FindRef(Row.Name) == Section) { Rows->AddSlot()[ParameterRow(Row)]; }
			}
		}
	}

	void SDreamFXWorkbench::PickColor(FTuningParameter& Row)
	{
		if (Row.Value.Num() != 4) { return; }
		const auto Session = Tuning;
		const auto Before = Row.Value;
		const FLinearColor Initial(Before[0], Before[1], Before[2], Before[3]);
		FColorPickerArgs Args;
		Args.InitialColor = Initial;
		Args.ParentWidget = SharedThis(this);
		Args.bUseAlpha = true;
		Args.bClampValue = false;
		Args.OnColorCommitted = FOnLinearColorValueChanged::CreateSPLambda(this, [this, &Row, Session](FLinearColor Color)
		{
			if (Session != Tuning || !FMath::IsFinite(Color.R) || !FMath::IsFinite(Color.G) ||
				!FMath::IsFinite(Color.B) || !FMath::IsFinite(Color.A)) { return; }
			Row.Value = { Color.R, Color.G, Color.B, Color.A };
			Preview->Update(Row);
		});
		Args.OnColorPickerCancelled = FOnColorPickerCancelled::CreateSPLambda(this, [this, &Row, Session, Before](FLinearColor)
		{
			if (Session == Tuning) { Row.Value = Before; Preview->Update(Row); }
		});
		OpenColorPicker(Args);
	}

	TSharedRef<SWidget> SDreamFXWorkbench::ParameterRow(FTuningParameter& Row)
	{
		const auto Session = Tuning;
		auto& T = Skin();
		const bool bInteger = Row.Type == TEXT("int");
		const bool bColor = Row.Type == TEXT("Color") && Row.Value.Num() == 4;
		const FString Bare = Row.Name.ToString().RightChop(5);
		const FText Tip = FText::FromString(Row.Name.ToString() + TEXT("   ·   ") + Row.Type +
			(Descriptions.Contains(Row.Name) ? TEXT("\n") + Descriptions.FindRef(Row.Name) : FString()));
		auto Controls = SNew(SHorizontalBox);
		if (Row.Value.IsEmpty())
		{
			Controls->AddSlot()[ Label(WB("只读", "Read only"), T.Muted, 9) ];
		}
		else if (Row.Type == TEXT("bool"))
		{
			Controls->AddSlot().AutoWidth()
			[ SNew(SCheckBox).Tag(Row.Name)
				.IsChecked_Lambda([Session, &Row] { return Row.Value[0] ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
				.OnCheckStateChanged_Lambda([this, Session, &Row](ECheckBoxState Value)
				{
					if (Tuning == Session)
					{
						Row.Value[0] = Value == ECheckBoxState::Checked;
						Preview->Update(Row);
					}
				}) ];
		}
		else
		{
			if (bColor)
			{
				Controls->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0,0,5,0)
				[
					SNew(SButton).Tag("ColorPicker").ButtonStyle(&T.Plain).ContentPadding(0)
					.ToolTipText(WB("打开 HDR 取色器","Open HDR color picker"))
					.OnClicked_Lambda([this, Session, &Row] { if (Session == Tuning) { PickColor(Row); } return FReply::Handled(); })
					[
						SNew(SColorBlock).Size(FVector2D(31, 28)).CornerRadius(FVector4(4,4,4,4))
						.ShowBackgroundForAlpha(true)
						.Color_Lambda([Session, &Row] { return FLinearColor(Row.Value[0], Row.Value[1], Row.Value[2], Row.Value[3]); })
					]
				];
			}
			for (int32 I = 0; I < Row.Value.Num(); ++I)
			{
				const double Range = FMath::Max(1., FMath::Abs(Row.Default[I]) * 2.5);
				const auto Update = [this, Session, &Row, I, bInteger](double Value)
				{
					if (Tuning != Session || !FMath::IsFinite(Value) || FMath::Abs(Value) > MAX_flt) { return; }
					const double Clamped = bInteger ? FMath::Clamp(FMath::RoundToDouble(Value),
						double(MIN_int32), double(MAX_int32)) : double(float(Value));
					if (Row.Value[I] != Clamped) { Row.Value[I] = Clamped; Preview->Update(Row); }
				};
				auto Box = SNew(SSpinBox<double>).Tag(Row.Name).Style(&T.Number)
					.MinValue(bInteger ? double(MIN_int32) : -double(MAX_flt))
					.MaxValue(bInteger ? double(MAX_int32) : double(MAX_flt))
					.MinSliderValue(-Range).MaxSliderValue(Range).Delta(bInteger ? 1. : .001)
					.MinFractionalDigits(0).MaxFractionalDigits(bInteger ? 0 : 4)
					.Font(FTheme::Font(10)).Justification(ETextJustify::Center)
					.Value_Lambda([Session, &Row, I]{ return Row.Value[I]; })
					.OnValueChanged_Lambda(Update);
				if (Row.Value.Num() == 1)
				{
					const double Min = Row.Default[I] > 0 ? 0. : -Range;
					Controls->AddSlot().FillWidth(1).VAlign(VAlign_Center).Padding(0,0,12,0)
					[
						SNew(SSlider).Style(&T.Track)
						.Value_Lambda([Session, &Row, I, Range, Min]{ return float(FMath::Clamp((Row.Value[I]-Min)/(Range-Min),0.,1.)); })
						.OnValueChanged_Lambda([Update, Min, Range](float Value){ Update(FMath::Lerp(Min, Range, double(Value))); })
					];
					Controls->AddSlot().AutoWidth()
					[ SNew(SBox).WidthOverride(81).HeightOverride(28)[Box] ];
				}
				else
				{
					const TCHAR* Channel = bColor ? TEXT("RGBA") : TEXT("XYZW");
					const FSlateColor Colors[] = { FStyleColors::AccentRed, FStyleColors::AccentGreen, FStyleColors::AccentBlue, T.Muted };
					Controls->AddSlot().FillWidth(1).Padding(I ? 3 : 0,0,0,0)
					[
						SNew(SBorder).BorderImage(&T.Round).BorderBackgroundColor(T.Low).Padding(0)
						[
							SNew(SHorizontalBox)
							+ SHorizontalBox::Slot().AutoWidth().Padding(5,0,0,0).VAlign(VAlign_Center)
							[ Label(FText::FromString(FString::Chr(Channel[I])), Colors[I], 8, true) ]
							+ SHorizontalBox::Slot().FillWidth(1)[SNew(SBox).HeightOverride(28)[ Box ]]
						]
					];
				}
			}
		}
		auto Reset = Press("ResetRow", "Revert", FText::GetEmpty(), [this, Session, &Row]
			{ if (Session == Tuning) { ResetRow(Row); } }, T.Plain, true, 22);
		Reset->SetVisibility(TAttribute<EVisibility>::CreateLambda([Session, &Row]
			{ return Row.Changed() ? EVisibility::Visible : EVisibility::Hidden; }));
		Reset->SetToolTipText(WB("恢复此参数默认值","Restore the default value"));
		return SNew(SVerticalBox)
			.Visibility_Lambda([this, Session, &Row]{ return Session == Tuning && Visible(Row) ? EVisibility::Visible : EVisibility::Collapsed; })
			+ SVerticalBox::Slot().AutoHeight().Padding(0,5,0,4)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center)
				[ SNew(STextBlock).Text(FText::FromString(Bare)).ToolTipText(Tip)
					.Font(FTheme::Font(10, true)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
					.ColorAndOpacity_Lambda([Session, &Row]{ return Row.Changed() ? Skin().Accent : Skin().Text; }) ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(5,0)
				[ Reset ]
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
				[ Label(FText::FromString(Row.Type), T.Muted, 9) ]
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0,0,0,11)[Controls]
			+ SVerticalBox::Slot().AutoHeight()
			[ SNew(SBox).HeightOverride(1)[SNew(SImage).Image(&T.Flat).ColorAndOpacity(T.Edge)] ];
	}

	void SDreamFXWorkbench::ResetRow(FTuningParameter& Row)
	{
		if (!Row.Changed()) { return; }
		Row.Value = Row.Default;
		Preview->Update(Row);
	}

	void SDreamFXWorkbench::Apply()
	{
		if (bDraft || !Tuning->CountChanges() || !Tuning->ReadOnlyReason.IsEmpty()) { return; }
		FString Backup, Error, Summary;
		for (const FTuningParameter& Row : Tuning->Parameters)
		{
			if (!Row.Changed()) { continue; }
			Summary += TEXT("\n") + Row.Name.ToString();
			for (int32 I = 0; I < Row.Value.Num(); ++I)
			{
				if (Row.Value[I] != Row.Default[I])
				{
					Summary += FString::Printf(TEXT("    [%d] %.9g → %.9g"), I, Row.Default[I], Row.Value[I]);
				}
			}
		}
		if (FMessageDialog::Open(EAppMsgType::YesNo,
			FText::Format(WB("应用以下更改并重新构建 {0}？\n{1}\n\n原始文件将备份到 Saved/DreamFX/Workbench。",
				"Apply these edits to {0} and rebuild?\n{1}\n\nA backup will be saved under Saved/DreamFX/Workbench."),
				FText::FromString(Tuning->Source.Path), FText::FromString(Summary))) != EAppReturnType::Yes) { return; }
		if (!Tuning->Apply(Original.Get(), Backup, Error))
		{
			if (!Tuning->Source.IsCurrent())
			{
				Tuning->ReadOnlyReason = WB("源码发生变化，请检查后重新加载。", "Source changed. Inspect it before reloading.").ToString();
			}
			Message(Error, true);
			return;
		}
		Tuning->ReadOnlyReason = WB("源码和资产已保存，请重新加载。", "Source and asset saved. Reload to refresh.").ToString();
		Message(Tuning->ReadOnlyReason + TEXT("    ") + Backup);
	}
}

#undef WB
