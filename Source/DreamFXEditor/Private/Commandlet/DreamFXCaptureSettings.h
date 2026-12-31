#pragma once

#include "CoreMinimal.h"
#include "Algo/AllOf.h"
#include "Dom/JsonObject.h"
#include "Misc/DefaultValueHelper.h"

namespace UE::DreamFX::Capture
{
	struct FSettings
	{
		FString Asset;
		int32 Frames = 30;
		int32 Warmup = 0;
		int32 Stride = 1;
		double Step = 1.0 / 30.0;
		int32 Width = 640;
		int32 Height = 360;
		FVector Center = FVector::ZeroVector;
		double Distance = 600;
		double Yaw = 180;
		double Pitch = -10;
		double FOV = 45;
		FString Background = TEXT("101018");
		TOptional<int32> Seed;

		int32 TickForFrame(int32 Index) const { return Warmup + 1 + Index * Stride; }

		FString Parse(const TMap<FString, FString>& Args)
		{
			Asset = Args.FindRef(TEXT("asset"));
			if (!Asset.StartsWith(TEXT("/")))
			{
				return TEXT("Expected -Asset=/Mount/Folder/NS_Name");
			}

			auto Integer = [&Args](const TCHAR* Key, int32& Field, int32 Min, int32 Max)
			{
				const FString* Raw = Args.Find(Key);
				if (!Raw)
				{
					return true;
				}
				if (Raw->IsEmpty() || Raw->Len() > 10 || !Algo::AllOf(*Raw, [](TCHAR Char) { return FChar::IsDigit(Char); }))
				{
					return false;
				}
				const int64 Value = FCString::Atoi64(**Raw);
				if (Value < Min || Value > Max)
				{
					return false;
				}
				Field = static_cast<int32>(Value);
				return true;
			};
			auto Number = [&Args](const TCHAR* Key, double& Field, double Min, double Max)
			{
				const FString* Raw = Args.Find(Key);
				return !Raw || (FDefaultValueHelper::ParseDouble(*Raw, Field) && Field >= Min && Field <= Max);
			};
			if (!Integer(TEXT("frames"), Frames, 1, 10000) || !Integer(TEXT("warmup"), Warmup, 0, 99999)
				|| !Integer(TEXT("stride"), Stride, 1, 10000) || TickForFrame(Frames - 1) > 100000
				|| !Number(TEXT("step"), Step, 0.0001, 1.0))
			{
				return TEXT("Invalid Frames, Warmup, Stride or Step. Maximum 100000 simulation ticks.");
			}
			if (!Integer(TEXT("width"), Width, 16, 8192) || !Integer(TEXT("height"), Height, 16, 8192)
				|| Width * Height > 16777216)
			{
				return TEXT("Expected dimensions in [16,8192] up to 16777216 pixels.");
			}
			if (!Number(TEXT("distance"), Distance, 1, 1.e8) || !Number(TEXT("yaw"), Yaw, -360, 360)
				|| !Number(TEXT("pitch"), Pitch, -90, 90) || !Number(TEXT("fov"), FOV, 1, 175))
			{
				return TEXT("Invalid Distance, Yaw, Pitch or FOV.");
			}
			if (const FString* Raw = Args.Find(TEXT("center")))
			{
				TArray<FString> Parts;
				Raw->ParseIntoArray(Parts, TEXT(","), false);
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					if (Parts.Num() != 3 || !FDefaultValueHelper::ParseDouble(Parts[Axis], Center[Axis])
						|| !FMath::IsFinite(Center[Axis]) || FMath::Abs(Center[Axis]) > 1.e8)
					{
						return TEXT("Expected -Center=X,Y,Z in centimetres.");
					}
				}
			}
			if (const FString* Raw = Args.Find(TEXT("background")))
			{
				if (Raw->Len() != 6 || !Algo::AllOf(*Raw, [](TCHAR Char) { return FChar::IsHexDigit(Char); }))
				{
					return TEXT("Expected -Background=RRGGBB.");
				}
				Background = Raw->ToUpper();
			}
			if (Args.Contains(TEXT("seed")))
			{
				int32 Value;
				if (!Integer(TEXT("seed"), Value, 0, MAX_int32))
				{
					return TEXT("Expected a nonnegative 32-bit Seed.");
				}
				Seed = Value;
			}
			return {};
		}

		void Describe(FJsonObject& Out) const
		{
			Out.SetStringField(TEXT("asset"), Asset);
			Out.SetNumberField(TEXT("width"), Width);
			Out.SetNumberField(TEXT("height"), Height);
			Out.SetNumberField(TEXT("warmup"), Warmup);
			Out.SetNumberField(TEXT("stride"), Stride);
			Out.SetNumberField(TEXT("step"), Step);
			Out.SetNumberField(TEXT("distance"), Distance);
			Out.SetNumberField(TEXT("yaw"), Yaw);
			Out.SetNumberField(TEXT("pitch"), Pitch);
			Out.SetNumberField(TEXT("fov"), FOV);
			Out.SetStringField(TEXT("background"), Background);
			Out.SetArrayField(TEXT("center"), {MakeShared<FJsonValueNumber>(Center.X),
				MakeShared<FJsonValueNumber>(Center.Y), MakeShared<FJsonValueNumber>(Center.Z)});
			if (Seed.IsSet())
			{
				Out.SetNumberField(TEXT("seed"), Seed.GetValue());
			}
			else
			{
				Out.SetField(TEXT("seed"), MakeShared<FJsonValueNull>());
			}
		}
	};
}
