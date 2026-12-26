#pragma once

#include "Rendering/DrawElements.h"
#include "Widgets/SLeafWidget.h"
#include "Workbench/DreamFXWorkbenchTheme.h"

namespace UE::DreamFX::Editor::Workbench
{
	/** Lightweight, static illustrations. The viewport is the live Niagara preview. */
	class SLibraryArt final : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SLibraryArt) : _Index(0) {}
			SLATE_ARGUMENT(int32, Index)
		SLATE_END_ARGS()

		void Construct(const FArguments& Args)
		{
			Index = Args._Index;
			SetVisibility(EVisibility::HitTestInvisible);
			SetClipping(EWidgetClipping::ClipToBounds);
		}

		virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D(150, 88); }

		virtual int32 OnPaint(const FPaintArgs&, const FGeometry& Geo, const FSlateRect&,
			FSlateWindowElementList& List, int32 Layer, const FWidgetStyle& Style, bool) const override
		{
			const FVector2f Size = Geo.GetLocalSize();
			if (Size.X <= 0 || Size.Y <= 0) { return Layer; }
			// Only the illustrations use a fixed palette. The surrounding Slate chrome follows the editor.
			const auto Ink = [](const TCHAR* Hex) { return FLinearColor::FromSRGBColor(FColor::FromHex(Hex)); };
			const FLinearColor Hot = Index == 0 ? Ink(TEXT("FF913A")) :
				Index == 1 ? Ink(TEXT("35E6FF")) : Ink(TEXT("CCA1FF"));
			const FLinearColor Cool = Index == 0 ? Ink(TEXT("FF4835")) :
				Index == 1 ? Ink(TEXT("2574FF")) : Ink(TEXT("6A50FF"));
			const FLinearColor Inside = Index == 0 ? Ink(TEXT("321B17")) :
				Index == 1 ? Ink(TEXT("0D273A")) : Ink(TEXT("211931"));
			const FLinearColor Outside = Ink(TEXT("0B0E16"));
			const FVector2f Center = Size * .5f;
			const float Unit = FMath::Min(Size.X / 204.f, Size.Y / 86.f);
			auto Draw = [&](const FVector2f& A, const FVector2f& B, const FLinearColor& Tint, float Thickness, int32 Z = 1)
			{
				FSlateDrawElement::MakeLines(List, Layer + Z, Geo.ToPaintGeometry(),
					TArray<FVector2f>{Center + A * Unit, Center + B * Unit}, ESlateDrawEffect::None, Tint, true, Thickness * Unit);
			};
			auto Streak = [&](const TArray<FVector2f>& Trail, FLinearColor Color, float Width, int32 Z)
			{
				FSlateDrawElement::MakeLines(List, Layer + Z, Geo.ToPaintGeometry(), Trail, ESlateDrawEffect::None,
					Color, true, Width * Unit);
			};
			const auto Translucent = [](FLinearColor C, float Alpha) { C.A = Alpha; return C; };
			FSlateDrawElement::MakeGradient(List, Layer, Geo.ToPaintGeometry(),
				{FSlateGradientStop(FVector2f(0, 0), Outside), FSlateGradientStop(FVector2f(Center.X, 0), Inside),
				 FSlateGradientStop(FVector2f(Size.X, 0), Outside)}, Orient_Vertical, ESlateDrawEffect::None, FVector4f(5.f));
			FRandomStream Stream(3781 + Index);
			auto Spark = [&](FVector2f Point, FLinearColor Color, float Radius)
			{
				const FVector2f Axis(Radius, 0.f);
				Draw(Point - Axis, Point + Axis, Translucent(Color, .15f), 4.f * Radius, 2);
				Draw(Point - .42f * Axis, Point + .42f * Axis, Color, 1.1f * Radius, 4);
			};
			for (int32 I = 0; I < 44; ++I)
			{
				Spark(FVector2f(Stream.FRandRange(-89.f, 89.f), Stream.FRandRange(-37.f, 37.f)),
					Translucent(Hot, Stream.FRandRange(.2f, .65f)), Stream.FRandRange(.22f, .76f));
			}
			if (Index == 0)
			{
				for (int32 I = 0; I < 62; ++I)
				{
					const float Angle = Stream.FRandRange(-1.36f, 1.36f);
					const FVector2f D(FMath::Sin(Angle) * 1.23f, -FMath::Cos(Angle));
					const float Length = Stream.FRandRange(10.f, 65.f);
					const FVector2f Tail = FVector2f(0.f, 30.f) + D * (Length * Stream.FRandRange(.4f, .97f));
					const FVector2f Head = FVector2f(0.f, 30.f) + D * Length;
					Draw(Tail, Head, Translucent(Cool, .14f), 3.f);
					Draw(Tail, Head, Translucent(Hot, .68f), .7f, 2);
					Spark(Head, FMath::Lerp(Hot, FLinearColor::White, Stream.FRand() * .7f), Stream.FRandRange(.5f, 1.6f));
				}
			}
			else
			{
				for (int32 I = 0; I < (Index == 1 ? 5 : 4); ++I)
				{
					TArray<FVector2f> Points;
					const float Seed = I * .47f;
					for (int32 J = 0; J <= 112; ++J)
					{
						const float U = J / 112.f;
						const float A = U * UE_TWO_PI;
						FVector2f P;
						if (Index == 1)
						{
							const float Radius = (63.f - Seed * 9.f) * (1.f + .053f * FMath::Sin(5 * A + Seed));
							P = FVector2f(FMath::Cos(A) * Radius, FMath::Sin(A) * Radius * .34f + FMath::Sin(A * 5 + Seed) * 5.f);
						}
						else
						{
							const float Phase = A * 1.55f + (I % 2) * UE_PI + .5f * Seed;
							P = FVector2f(139.f * U - 69.5f + 6.f * FMath::Sin(Phase),
								20.f * FMath::Cos(Phase) + 15.f - 30.f * U);
						}
						Points.Add(Center + P * Unit);
						if (J % 6 == 0 && I < 2) { Spark(P, FMath::Lerp(Hot, FLinearColor::White, .72f), Stream.FRandRange(.35f, 1.4f)); }
					}
					Streak(Points, Translucent(Cool, .15f), I == 0 ? 11.f : 5.f, 1);
					Streak(Points, Translucent(Hot, .23f), 2.9f, 2);
					Streak(Points, Translucent(I < 2 ? Hot : Cool, I < 2 ? .98f : .7f), I < 2 ? 1.24f : .8f, 3);
				}
			}
			return Layer + 4;
		}

	private:
		int32 Index = 0;
	};
}
