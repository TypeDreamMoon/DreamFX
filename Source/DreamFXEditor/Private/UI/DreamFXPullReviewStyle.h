#pragma once

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"

namespace UE::DreamFX::Editor::PullReview
{
	// The owning review keeps these brushes alive for its entire Slate tree.
	struct FTheme
	{
		const FSlateColor Base = FStyleColors::Background;
		const FSlateColor Panel = FStyleColors::Panel;
		const FSlateColor Raised = FStyleColors::Header;
		const FSlateColor Line = FStyleColors::InputOutline;
		const FSlateColor Text = FStyleColors::ForegroundHeader;
		const FSlateColor Muted = FStyleColors::Foreground;
		const FSlateColor Accent = FStyleColors::AccentBlue;
		const FSlateColor Warning = FStyleColors::Warning;
		const FSlateColor Selected = FStyleColors::SelectParent;
		const FSlateColor Caution = FStyleColors::Recessed;

		const FSlateFontInfo Title = FCoreStyle::GetDefaultFontStyle("Bold", 15);
		const FSlateFontInfo Body = FCoreStyle::GetDefaultFontStyle("Regular", 10);
		const FSlateFontInfo Strong = FCoreStyle::GetDefaultFontStyle("Bold", 10);
		const FSlateFontInfo Caption = FCoreStyle::GetDefaultFontStyle("Regular", 9);
		const FSlateFontInfo Label = FCoreStyle::GetDefaultFontStyle("Bold", 9);
		const FSlateRoundedBoxBrush Canvas{Base, 0.f};
		const FSlateRoundedBoxBrush Surface{Panel, 4.f};
		const FSlateRoundedBoxBrush Header{Raised, FVector4(4, 4, 0, 0)};
		const FSlateRoundedBoxBrush Tint{FLinearColor::White, 5.f};
		const FSlateRoundedBoxBrush Flat{FLinearColor::White, 0.f};

		FButtonStyle Primary;
		FButtonStyle Secondary;
		FCheckBoxStyle Check = FAppStyle::Get().GetWidgetStyle<FCheckBoxStyle>("Checkbox");
		FSearchBoxStyle Search = FAppStyle::Get().GetWidgetStyle<FSearchBoxStyle>("SearchBox");
		FTableRowStyle Row = FAppStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
		FTableViewStyle List;

		FTheme()
		{
			Primary = FAppStyle::Get().GetWidgetStyle<FButtonStyle>("PrimaryButton");
			Secondary = FAppStyle::Get().GetWidgetStyle<FButtonStyle>("Button");
			Primary.SetNormalPadding(0).SetPressedPadding(0);
			Secondary.SetNormalPadding(0).SetPressedPadding(0);
			Search.TextBoxStyle.SetFont(Body).SetPadding(FMargin(9, 6));
			Search.SetActiveFont(Body);

			const FSlateRoundedBoxBrush Hover(Raised, 0.f);
			Row.SetEvenRowBackgroundBrush(*FAppStyle::GetNoBrush()).SetOddRowBackgroundBrush(*FAppStyle::GetNoBrush())
				.SetEvenRowBackgroundHoveredBrush(Hover).SetOddRowBackgroundHoveredBrush(Hover);
			List.SetBackgroundBrush(*FAppStyle::GetNoBrush());
		}
	};
}
