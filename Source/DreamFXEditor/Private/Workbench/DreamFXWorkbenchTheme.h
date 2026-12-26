#pragma once

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Brushes/SlateImageBrush.h"
#include "Interfaces/IPluginManager.h"
#include "Styling/CoreStyle.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::DreamFX::Editor::Workbench
{
	/** Keep table colors linked. Resolving them once at construction would freeze the editor theme. */
	struct FTheme
	{
		const FSlateColor Canvas = FStyleColors::Background;
		const FSlateColor Surface = FStyleColors::Panel;
		const FSlateColor Raised = FStyleColors::Header;
		const FSlateColor Edge = FStyleColors::InputOutline;
		const FSlateColor Text = FStyleColors::ForegroundHeader;
		const FSlateColor Soft = FStyleColors::Foreground;
		const FSlateColor Muted = FStyleColors::Foreground;
		const FSlateColor Accent = FStyleColors::AccentBlue;
		const FSlateColor Selection = FStyleColors::SelectParent;
		const FSlateColor Warning = FStyleColors::Warning;
		const FSlateColor Low = FStyleColors::Input;
		const FSlateRoundedBoxBrush Flat{FLinearColor::White, 0.f};
		const FSlateRoundedBoxBrush Round{FLinearColor::White, 4.f};
		const FSlateRoundedBoxBrush SoftRound{FLinearColor::White, 4.f};
		const FSlateRoundedBoxBrush Badge{FLinearColor::White, 13.f};
		const FSlateRoundedBoxBrush Card{Low, 4.f, Edge, 1.f};
		const FSlateRoundedBoxBrush ActiveCard{Selection, 4.f, FStyleColors::Select, 1.f};
		FButtonStyle Plain, Subtle, Action, Play;
		FEditableTextBoxStyle Edit, Search;
		FSpinBoxStyle Number;
		FSliderStyle Track;
		TMap<FName, TSharedPtr<FSlateVectorImageBrush>> Glyphs;
		FString Root;

		FTheme()
		{
			const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
			if (Plugin) { Root = Plugin->GetBaseDir() / TEXT("Resources/Workbench/Icons"); }
			const ISlateStyle& App = FAppStyle::Get();
			Plain = App.GetWidgetStyle<FButtonStyle>("SimpleButton");
			Subtle = App.GetWidgetStyle<FButtonStyle>("Button");
			Action = App.GetWidgetStyle<FButtonStyle>("PrimaryButton");
			for (FButtonStyle* Style : { &Plain, &Subtle, &Action })
			{
				Style->SetNormalPadding(0).SetPressedPadding(0);
			}
			Play = Action;
			Play.SetNormal(FSlateRoundedBoxBrush(FStyleColors::Primary, 20.f))
				.SetHovered(FSlateRoundedBoxBrush(FStyleColors::PrimaryHover, 20.f))
				.SetPressed(FSlateRoundedBoxBrush(FStyleColors::PrimaryPress, 20.f))
				.SetDisabled(FSlateRoundedBoxBrush(FStyleColors::Dropdown, 20.f));
			Edit = App.GetWidgetStyle<FEditableTextBoxStyle>("NormalEditableTextBox");
			Edit.SetPadding(FMargin(10, 6)).SetFont(Font(10));
			Search = Edit;
			Search.SetPadding(FMargin(32, 6, 30, 6));
			Number = App.GetWidgetStyle<FSpinBoxStyle>("SpinBox");
			Number.SetArrowsImage(*FAppStyle::GetNoBrush()).SetTextPadding(FMargin(4, 2)).SetInsetPadding(0)
				.SetInactiveFillBrush(*FAppStyle::GetNoBrush());
			Track = App.GetWidgetStyle<FSliderStyle>("Slider");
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
