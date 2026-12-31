#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Misc/EngineVersionComparison.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "Policies/CondensedJsonPrintPolicy.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
namespace UE::DreamFX::Editor::Support
{
	using FObject = TSharedRef<FJsonObject>;
	using FValues = TArray<TSharedPtr<FJsonValue>>;

	struct FPlan
	{
		FObject Snapshot = MakeShared<FJsonObject>();
		TFunction<UObject*(UPackage*, FName, FString&)> Instantiate;
	};

	inline bool Fail(FString& Error, const FString& Reason)
	{
		Error = Reason;
		return false;
	}

	inline bool Fields(const FObject& Json, std::initializer_list<const TCHAR*> Allowed, FString& Error)
	{
		for (const auto& Pair : Json->Values)
		{
			bool bKnown = false;
			for (const TCHAR* Key : Allowed)
			{
				bKnown |= FString(*Pair.Key).Equals(Key, ESearchCase::CaseSensitive);
			}
			if (!bKnown)
			{
				return Fail(Error, TEXT("Unsupported field: ") + FString(*Pair.Key));
			}
		}
		return true;
	}

	inline bool String(const FObject& Json, const TCHAR* Key, FString& Out)
	{
		return Json->HasTypedField<EJson::String>(Key) && Json->TryGetStringField(Key, Out);
	}

	inline bool InRange(double Value, int64 Min, int64 Max)
	{
		return Value >= double(Min) && Value <= double(Max) && Value == double(int64(Value));
	}

	inline bool IsFloat(double Value)
	{
		return FMath::IsFinite(Value) && FMath::Abs(Value) <= MAX_flt && (Value == 0 || float(Value) != 0);
	}

	inline FString Canonical(const FObject& Snapshot)
	{
		FString Text;
		const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Snapshot, Writer);
		return Text;
	}

	bool ValidPath(const FString& Path, bool bCreate);
	UObject* LoadExact(const FString& Path, FString& Error);
	bool InspectEffect(UObject* Asset, const FObject& Snapshot, FString& Error);
	bool PlanEffect(const FObject& Declaration, FPlan& Plan, FString& Error);
}
#endif
