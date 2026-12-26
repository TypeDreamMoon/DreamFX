#pragma once

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Brushes/SlateImageBrush.h"
#include "Interfaces/IPluginManager.h"
#include "Styling/CoreStyle.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::DreamFX::Editor::Workbench
{
	inline FLinearColor Ink(const TCHAR* Hex) { return FLinearColor::FromSRGBColor(FColor::FromHex(Hex)); }

	/** Local styling keeps the workbench independent of the current project's editor theme. */
	struct FTheme
	{
		const FLinearColor Canvas = Ink(TEXT("101319"));
		const FLinearColor Surface = Ink(TEXT("181C23"));
		const FLinearColor Raised = Ink(TEXT("212630"));
		const FLinearColor Edge = Ink(TEXT("303642"));
		const FLinearColor Text = Ink(TEXT("E8EEF5"));
		const FLinearColor Soft = Ink(TEXT("BBC6D6"));
		const FLinearColor Muted = Ink(TEXT("95A2B3"));
		const FLinearColor Mint = Ink(TEXT("53E2C2"));
		const FLinearColor Sea = Ink(TEXT("193731"));
		const FLinearColor Gold = Ink(TEXT("FFBE68"));
		const FLinearColor Hover = Ink(TEXT("2E3644"));
		const FLinearColor Low = Ink(TEXT("0F1219"));
		const FLinearColor Film = Ink(TEXT("090C13"));
		const FSlateRoundedBoxBrush Flat{FLinearColor::White, 0.f};
		const FSlateRoundedBoxBrush Round{FLinearColor::White, 5.f};
		const FSlateRoundedBoxBrush SoftRound{FLinearColor::White, 8.f};
		const FSlateRoundedBoxBrush Badge{FLinearColor::White, 13.f};
		const FSlateRoundedBoxBrush Card{Low, 7.f, Edge, 1.f};
		const FSlateRoundedBoxBrush ActiveCard{Sea, 7.f, Mint, 1.f};
		FButtonStyle Plain, Subtle, Action, Play, EdgeButton;
		FEditableTextBoxStyle Edit, Search;
		FSpinBoxStyle Number;
		FSliderStyle Track;
		TMap<FName, TSharedPtr<FSlateVectorImageBrush>> Glyphs;
		FString Root;

		FTheme()
		{
			const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
			if (Plugin) { Root = Plugin->GetBaseDir() / TEXT("Resources/Workbench/Icons"); }
			auto Configure = [&](FButtonStyle& Style, FLinearColor Normal, FLinearColor Hot, FLinearColor Pressed,
				FLinearColor Foreground, float Radius)
			{
				Style.SetNormal(FSlateRoundedBoxBrush(Normal, Radius))
					.SetHovered(FSlateRoundedBoxBrush(Hot, Radius))
					.SetPressed(FSlateRoundedBoxBrush(Pressed, Radius))
					.SetDisabled(FSlateRoundedBoxBrush(Normal == Mint ? Raised : Normal, Radius))
					.SetNormalForeground(Foreground).SetHoveredForeground(Foreground == Canvas ? Canvas : Text)
					.SetPressedForeground(Foreground).SetDisabledForeground(Muted)
					.SetNormalPadding(0).SetPressedPadding(0);
			};
			Configure(Plain, FLinearColor::Transparent, Hover, Edge, Soft, 5.f);
			Configure(Subtle, Raised, Hover, Edge, Text, 5.f);
			Configure(Action, Mint, Ink(TEXT("89F6D9")), Ink(TEXT("30CAB0")), Canvas, 6.f);
			Configure(Play, Mint, Ink(TEXT("89F6D9")), Ink(TEXT("30CAB0")), Canvas, 20.f);
			EdgeButton = Plain;
			EdgeButton.SetNormal(FSlateRoundedBoxBrush(Canvas, 6.f, Edge, 1.f));
			Edit = FCoreStyle::Get().GetWidgetStyle<FEditableTextBoxStyle>("NormalEditableTextBox");
			Edit.SetBackgroundImageNormal(FSlateRoundedBoxBrush(Low, 5.f, Edge, 1.f))
				.SetBackgroundImageHovered(FSlateRoundedBoxBrush(Canvas, 5.f, Muted, 1.f))
				.SetBackgroundImageFocused(FSlateRoundedBoxBrush(Canvas, 5.f, Mint, 1.f))
				.SetBackgroundImageReadOnly(FSlateRoundedBoxBrush(Canvas, 5.f))
				.SetPadding(FMargin(10, 6)).SetFont(Font(10)).SetForegroundColor(Text)
				.SetFocusedForegroundColor(Text).SetBackgroundColor(FLinearColor::White);
			Search = Edit;
			Search.SetPadding(FMargin(32, 6, 30, 6));
			Number = FCoreStyle::Get().GetWidgetStyle<FSpinBoxStyle>("SpinBox");
			Number.SetBackgroundBrush(FSlateRoundedBoxBrush(Low, 4.f))
				.SetHoveredBackgroundBrush(FSlateRoundedBoxBrush(Hover, 4.f))
				.SetActiveFillBrush(FSlateRoundedBoxBrush(Sea, 4.f))
				.SetHoveredFillBrush(FSlateRoundedBoxBrush(Ink(TEXT("26443F")), 4.f))
				.SetInactiveFillBrush(FSlateRoundedBoxBrush(FLinearColor::Transparent, 4.f))
				.SetArrowsImage(*FAppStyle::GetNoBrush()).SetTextPadding(FMargin(4, 2)).SetInsetPadding(0)
				.SetForegroundColor(Text);
			Number.ActiveBackgroundBrush = FSlateRoundedBoxBrush(Canvas, 4.f, Mint, 1.f);
			Track.SetNormalBarImage(FSlateRoundedBoxBrush(Ink(TEXT("3A4655")), 1.f))
				.SetHoveredBarImage(FSlateRoundedBoxBrush(Ink(TEXT("5A6B82")), 1.f))
				.SetNormalThumbImage(FSlateRoundedBoxBrush(Mint, 5.f, FVector2f(9.f, 9.f)))
				.SetHoveredThumbImage(FSlateRoundedBoxBrush(Text, 6.f, FVector2f(11.f, 11.f)))
				.SetBarThickness(2.f);
		}

		const FSlateBrush* Icon(FName Key)
		{
			TSharedPtr<FSlateVectorImageBrush>& Brush = Glyphs.FindOrAdd(Key);
			if (!Brush)
			{
				Brush = MakeShared<FSlateVectorImageBrush>(Root / (Key.ToString() + TEXT(".svg")), FVector2f(24.f, 24.f));
			}
			return Brush.Get();
		}

		static FSlateFontInfo Font(int32 Size, bool bStrong = false)
		{
			return FCoreStyle::GetDefaultFontStyle(bStrong ? "Bold" : "Regular", Size);
		}
	};

	inline FTheme& Skin()
	{
		static FTheme Theme;
		return Theme;
	}

	inline TSharedRef<STextBlock> Label(TAttribute<FText> Text, const FSlateColor& Color, int32 Size = 10, bool bStrong = false)
	{
		return SNew(STextBlock).Text(Text).Font(FTheme::Font(Size, bStrong)).ColorAndOpacity(Color)
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
	}

	inline TSharedRef<SWidget> Glyph(FName Key, float Size = 16.f, const FSlateColor& Color = FSlateColor::UseForeground())
	{
		return SNew(SBox).WidthOverride(Size).HeightOverride(Size)
		[ SNew(SImage).Image(Skin().Icon(Key)).ColorAndOpacity(Color) ];
	}

	inline TSharedRef<SButton> Press(FName Tag, FName Icon, const FText& Caption, TFunction<void()> Callback,
		const FButtonStyle& Style, TAttribute<bool> Enabled = true, float Height = 32.f)
	{
		TSharedRef<SHorizontalBox> Content = SNew(SHorizontalBox);
		if (!Icon.IsNone()) { Content->AddSlot().AutoWidth().VAlign(VAlign_Center)[Glyph(Icon, 16.f)]; }
		if (!Caption.IsEmpty())
		{
			Content->AddSlot().AutoWidth().Padding(Icon.IsNone() ? 0 : 6, 0, 0, 0).VAlign(VAlign_Center)
			[ Label(Caption, FSlateColor::UseForeground(), 10, true) ];
		}
		return SNew(SButton).Tag(Tag).ButtonStyle(&Style).ContentPadding(0).IsEnabled(Enabled)
			.HAlign(HAlign_Center).VAlign(VAlign_Center)
			.OnClicked_Lambda([Action = MoveTemp(Callback)] { Action(); return FReply::Handled(); })
			[ SNew(SBox).HeightOverride(Height).MinDesiredWidth(Height).HAlign(HAlign_Center).VAlign(VAlign_Center)
				.Padding(FMargin(Caption.IsEmpty() ? 0.f : 10.f, 0.f))[ Content ] ];
	}
}
