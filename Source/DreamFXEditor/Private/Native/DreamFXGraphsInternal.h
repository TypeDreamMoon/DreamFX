#pragma once

#include "Native/DreamFXGraphs.h"
#include "Dom/JsonValue.h"

namespace UE::DreamFX::Editor::ScratchGraphs
{
	using FObject = TSharedRef<FJsonObject>;
	using FValue = TSharedPtr<FJsonValue>;
	using FArray = TArray<FValue>;

	inline FValue Json(const FObject& Object) { return MakeShared<FJsonValueObject>(Object); }
	inline FValue Json(const FString& Text) { return MakeShared<FJsonValueString>(Text); }

	FString Compact(const FObject& Object);
	bool Supported(const FString& ClassPath);
	bool Include(const FProperty& Property);
	UScriptStruct* VersionSchema(const UNiagaraScript& Script);

	/** Native GUIDs are useful join keys inside a graph, never used to sort nodes or compare copies. */
	struct FReadContext
	{
		TMap<FGuid, FString> Tokens;
		TMap<const UNiagaraScript*, FString> Scripts;
		FArray Gaps;
		FString Location;

		void Gap(const FString& Why);
		FString Guid(const FGuid& Value) const;
		FString Reference(const UObject* Value);
		FValue Field(const FProperty& Property, const void* Data);
		FObject Fields(const UStruct& Schema, const void* Data);
	};

	bool RestoreGraphs(const FObject& Request, const FObject& Result, FString& Error);
}
