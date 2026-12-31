#pragma once

#include "Native/DreamFXGraphs.h"
#include "Dom/JsonValue.h"
#include "UObject/StrongObjectPtr.h"
#include "Misc/SecureHash.h"

namespace UE::DreamFX::Editor::ScratchGraphs
{
	using FObject = TSharedRef<FJsonObject>;
	using FValue = TSharedPtr<FJsonValue>;
	using FArray = TArray<FValue>;

	inline FValue Json(const FObject& Object) { return MakeShared<FJsonValueObject>(Object); }
	inline FValue Json(const FString& Text) { return MakeShared<FJsonValueString>(Text); }

	FString Difference(const FValue& Expected, const FValue& Actual, const FString& Path = TEXT("graph"));
	FString Compact(const FObject& Object);
	bool Supported(const FString& ClassPath);
	bool SupportsInterface(const FString& ClassPath);
	void BindingTokens(const UNiagaraGraph& Graph, const FString& Identity, TMap<FGuid, FString>& Out);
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

	bool Inspect(UNiagaraScript& Script, const FString& Owner, FReadContext& Context,
		const FObject& Result, FString& Error, bool bOutline, bool bLayout);

	struct FScriptScope
	{
		explicit FScriptScope(const TMap<FString, UNiagaraScript*>& InScripts);
		~FScriptScope();

		FScriptScope(const FScriptScope&) = delete;
		FScriptScope& operator=(const FScriptScope&) = delete;
		const TMap<FString, UNiagaraScript*>& Scripts;
		bool bActive = false;
	};

	struct FDependencies
	{
		struct FEntry
		{
			TWeakObjectPtr<const UObject> Object;
			FString Filename;
			FMD5Hash Bytes;
		};
		TMap<FString, FEntry> Entries;
		bool Capture(const UObject& Object, FString& Error);
		bool Verify(FString& Error) const;
	};

	struct FWriteContext
	{
		FDependencies* Dependencies = nullptr;
		TMap<FString, FGuid> Tokens;
		TSet<const UObject*> RegisteredTypes;
		bool IsRegistered(const UObject* Type);
		TMap<FString, UNiagaraScript*> Scripts;
		FString Error;

		bool Fail(const FString& Reason);
		bool Guid(const FString& Token, FGuid& Value);
		bool Reference(const FString& Path, UObject*& Value);
		bool Field(const FProperty& Property, void* Data, const FValue& Value);
		bool Fields(const UStruct& Schema, void* Data, const FObject& Object);
		bool Populate(UNiagaraScript& Script, const FObject& Document);
		bool Check(UNiagaraScript& Script, const FObject& Document);
	};

	using FScriptTable = TMap<FString, UNiagaraScript*>;
	bool BuildConsumer(const FString& Source, const FScriptTable& Scripts,
		TStrongObjectPtr<UNiagaraSystem>& Output, FDependencies* Dependencies, FString& Error);
	bool ExportConsumer(UNiagaraSystem& System, const FObject& Result, FString& Error);
	bool CheckReferences(UNiagaraSystem& System, FString& Error);
	/** Synchronous private compile with cleanup limited to copies owned by this call. */
	void Compile(UNiagaraScript& Script);
	bool RestoreGraphs(const FObject& Request, const FObject& Result, FString& Error);
}
