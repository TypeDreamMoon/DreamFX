#pragma once

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"

namespace UE::DreamFX::Editor::PullReview
{
	// The owning review keeps these brushes alive for its entire Slate tree.
	struct FTheme
	{
		static FLinearColor RGB(const TCHAR* Value) { return FLinearColor::FromSRGBColor(FColor::FromHex(Value)); }

		const FLinearColor Base = RGB(TEXT("101319"));
		const FLinearColor Panel = RGB(TEXT("181C23"));
		const FLinearColor Raised = RGB(TEXT("212630"));
		const FLinearColor Line = RGB(TEXT("2C333E"));
		const FLinearColor Text = RGB(TEXT("E8EEF5"));
		const FLinearColor Muted = RGB(TEXT("95A2B3"));
		const FLinearColor Mint = RGB(TEXT("53E2C2"));
		const FLinearColor Amber = RGB(TEXT("FFBE68"));
		const FLinearColor Selected = RGB(TEXT("16332F"));
		const FLinearColor Caution = RGB(TEXT("35291E"));

		const FSlateFontInfo Title = FCoreStyle::GetDefaultFontStyle("Bold", 15);
		const FSlateFontInfo Body = FCoreStyle::GetDefaultFontStyle("Regular", 10);
		const FSlateFontInfo Strong = FCoreStyle::GetDefaultFontStyle("Bold", 10);
		const FSlateFontInfo Caption = FCoreStyle::GetDefaultFontStyle("Regular", 9);
		const FSlateFontInfo Label = FCoreStyle::GetDefaultFontStyle("Bold", 9);
		const FSlateRoundedBoxBrush Canvas{Base, 0.f};
		const FSlateRoundedBoxBrush Surface{Panel, 6.f};
		const FSlateRoundedBoxBrush Header{Raised, FVector4(6, 6, 0, 0)};
		const FSlateRoundedBoxBrush Tint{FLinearColor::White, 5.f};
		const FSlateRoundedBoxBrush Flat{FLinearColor::White, 0.f};

		FButtonStyle Primary;
		FButtonStyle Secondary;
		FCheckBoxStyle Check = FCoreStyle::Get().GetWidgetStyle<FCheckBoxStyle>("Checkbox");
		FSearchBoxStyle Search = FCoreStyle::Get().GetWidgetStyle<FSearchBoxStyle>("SearchBox");
		FTableRowStyle Row = FCoreStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
		FTableViewStyle List;

		FTheme()
		{
			Primary.SetNormal(FSlateRoundedBoxBrush(Mint, 5.f))
				.SetHovered(FSlateRoundedBoxBrush(RGB(TEXT("79F1D3")), 5.f))
				.SetPressed(FSlateRoundedBoxBrush(RGB(TEXT("38C7AB")), 5.f))
				.SetDisabled(FSlateRoundedBoxBrush(Raised, 5.f))
				.SetNormalForeground(Base).SetHoveredForeground(Base).SetPressedForeground(Base)
				.SetDisabledForeground(Muted).SetNormalPadding(0).SetPressedPadding(0);
			Secondary.SetNormal(FSlateRoundedBoxBrush(Raised, 5.f))
				.SetHovered(FSlateRoundedBoxBrush(Line, 5.f))
				.SetPressed(FSlateRoundedBoxBrush(Panel, 5.f))
				.SetNormalForeground(Text).SetHoveredForeground(Mint).SetPressedForeground(Mint)
				.SetNormalPadding(0).SetPressedPadding(0);

			const FSlateRoundedBoxBrush Focus(Base, 4.f, Mint, 1.f, FVector2f(18, 18));
			Check.SetBackgroundImage(FSlateRoundedBoxBrush(Base, 4.f, RGB(TEXT("556171")), 1.f, FVector2f(18, 18)))
				.SetBackgroundHoveredImage(Focus).SetBackgroundPressedImage(Focus);
			Check.CheckedImage.TintColor = Check.CheckedHoveredImage.TintColor = Check.CheckedPressedImage.TintColor = Mint;
			Check.UndeterminedImage.TintColor = Check.UndeterminedHoveredImage.TintColor = Check.UndeterminedPressedImage.TintColor = Mint;

			Search.TextBoxStyle.SetBackgroundImageNormal(FSlateRoundedBoxBrush(Panel, 5.f, Line, 1.f))
				.SetBackgroundImageHovered(FSlateRoundedBoxBrush(Panel, 5.f, Muted, 1.f))
				.SetBackgroundImageFocused(FSlateRoundedBoxBrush(Base, 5.f, Mint, 1.f))
				.SetForegroundColor(Text).SetFocusedForegroundColor(Text).SetFont(Body)
				.SetPadding(FMargin(9, 6));
			Search.SetActiveFont(Body);

			const FSlateRoundedBoxBrush Hover(Raised, 0.f);
			Row.SetEvenRowBackgroundBrush(*FAppStyle::GetNoBrush()).SetOddRowBackgroundBrush(*FAppStyle::GetNoBrush())
				.SetEvenRowBackgroundHoveredBrush(Hover).SetOddRowBackgroundHoveredBrush(Hover);
			List.SetBackgroundBrush(*FAppStyle::GetNoBrush());
		}
	};
}
