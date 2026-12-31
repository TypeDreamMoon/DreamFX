#pragma once

#include "Rendering/DrawElements.h"
#include "Widgets/SLeafWidget.h"
#include "Workbench/DreamFXWorkbenchTheme.h"
#include "Workbench/SDreamFXPreview.h"

namespace UE::DreamFX::Editor::Workbench
{
	/** Scrub in continuous time. Commands on the transport remain exact 1/60 second steps. */
	class STimeline final : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(STimeline) {}
			SLATE_ARGUMENT(TSharedPtr<SDreamFXPreview>, Stage)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args)
		{
			Owner = Args._Stage;
			ForceVolatile(true);
			SetCursor(EMouseCursor::ResizeLeftRight);
			SetClipping(EWidgetClipping::ClipToBounds);
		}
		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(138, 38); }
		virtual bool SupportsKeyboardFocus() const override { return true; }
		virtual FReply OnMouseButtonDown(const FGeometry& Geo, const FPointerEvent& Event) override
		{
			if (Event.GetEffectingButton() != EKeys::LeftMouseButton) { return FReply::Unhandled(); }
			Scrub(Geo, Event);
			return FReply::Handled().CaptureMouse(SharedThis(this)).SetUserFocus(SharedThis(this));
		}
		virtual FReply OnMouseMove(const FGeometry& Geo, const FPointerEvent& Event) override
		{
			if (!HasMouseCapture()) { return FReply::Unhandled(); }
			Scrub(Geo, Event);
			return FReply::Handled();
		}
		virtual FReply OnMouseButtonUp(const FGeometry& Geo, const FPointerEvent& Event) override
		{
			if (Event.GetEffectingButton() != EKeys::LeftMouseButton || !HasMouseCapture()) { return FReply::Unhandled(); }
			Scrub(Geo, Event);
			return FReply::Handled().ReleaseMouseCapture();
		}

		virtual FReply OnKeyDown(const FGeometry&, const FKeyEvent& Event) override
		{
			const auto View = Owner.Pin();
			if (!View || Event.GetModifierKeys().AnyModifiersDown()) { return FReply::Unhandled(); }
			const FKey Key = Event.GetKey();
			if (Key == EKeys::Left || Key == EKeys::Right) { View->Seek(View->Position() + (Key == EKeys::Left ? -1.f : 1.f) / 60.f); }
			else if (Key == EKeys::SpaceBar) { if (!Event.IsRepeat()) { View->Play(!View->Playing()); } }
			else if (Key == EKeys::Home) { View->Seek(0); }
			else if (Key == EKeys::End) { View->Seek(View->PlaybackDuration()); }
			else { return FReply::Unhandled(); }
			return FReply::Handled();
		}

		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geo, const FSlateRect&,
			FSlateWindowElementList& List, int32 Layer, const FWidgetStyle&, bool) const override
		{
			const auto View = Owner.Pin();
			if (!View || Geo.GetLocalSize().X < 48) { return Layer; }
			const float End = FMath::Max(.001f, View->PlaybackDuration());
			const float Width = Geo.GetLocalSize().X - 2.f * Margin;
			const float X = Margin + Width * FMath::Clamp(View->Position()/End, 0.f, 1.f);
			auto Rect = [&](float L, float T, float W, float H, const FLinearColor& Tint, int32 Z)
			{
				if (W > 0)
				{
					FSlateDrawElement::MakeBox(List, Layer + Z, Geo.ToPaintGeometry(FVector2f(W,H), FSlateLayoutTransform(FVector2f(L,T))),
						&Skin().Flat, ESlateDrawEffect::None, Tint);
				}
			};
			const float Need = End * 56.f / Width;
			const float Decade = FMath::Pow(10.f, FMath::FloorToFloat(FMath::LogX(10.f, Need)));
			const float Unit = Need / Decade;
			const float Major = Decade * (Unit <= 1 ? 1 : Unit <= 2 ? 2 : Unit <= 5 ? 5 : 10);
			const FSlateFontInfo Font = FTheme::Font(8);
			const FLinearColor Axis = FStyleColors::Hover.GetSpecifiedColor();
			const FLinearColor Progress = FStyleColors::PrimaryHover.GetSpecifiedColor();
			Rect(Margin, 30, Width, 3, Axis, 0);
			Rect(Margin, 30, X-Margin, 3, Progress, 1);
			for (int32 I = 0; I <= FMath::FloorToInt(End * 5.f / Major + .0001f); ++I)
			{
				const float Time = I * Major * .2f;
				const float Left = Margin + Width * Time / End;
				const bool bMajor = I % 5 == 0;
				Rect(Left, bMajor ? 17.f : 23.f, 1.f, bMajor ? 10.f : 4.f, Left <= X ? Progress : Axis, 1);
				if (bMajor)
				{
					const FString Caption = FString::Printf(TEXT("%.*fs"), Major >= 1 ? 0 : Major >= .1f ? 1 : 2, Time);
					const float LabelX = FMath::Clamp(Left - 6.f, 0.f, Width - 12.f);
					FSlateDrawElement::MakeText(List, Layer+2, Geo.ToPaintGeometry(FVector2f(44,16), FSlateLayoutTransform(FVector2f(LabelX,0))),
						Caption, Font, ESlateDrawEffect::None, Skin().Muted.GetSpecifiedColor());
				}
			}
			Rect(X-1, 16.f, 2.f, 18.f, Progress, 3);
			FSlateDrawElement::MakeBox(List, Layer+4, Geo.ToPaintGeometry(FVector2f(10,10), FSlateLayoutTransform(FVector2f(X-5,26))),
				&Skin().Badge, ESlateDrawEffect::None, Progress);
			return Layer+4;
		}
	private:
		void Scrub(const FGeometry& Geo, const FPointerEvent& Event)
		{
			if (const auto View = Owner.Pin())
			{
				const float X = Geo.AbsoluteToLocal(Event.GetScreenSpacePosition()).X;
				const float Width = FMath::Max(1.f, float(Geo.GetLocalSize().X) - 2.f * Margin);
				View->Seek(View->PlaybackDuration() * FMath::Clamp((X - Margin) / Width, 0.f, 1.f));
				Invalidate(EInvalidateWidgetReason::Paint);
			}
		}
		static constexpr float Margin = 9.f;
		TWeakPtr<SDreamFXPreview> Owner;
	};
}
