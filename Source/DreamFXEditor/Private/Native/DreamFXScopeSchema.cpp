#include "Native/DreamFXScopeSchema.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Dom/JsonObject.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXValueLowering.h"
#include "Native/DreamFXNativeSnapshot.h"
#include "Native/DreamFXScopesInternal.h"
#include "Misc/PackageName.h"
#include "NiagaraScript.h"
#include "UObject/Package.h"
#include "NiagaraSystem.h"
#include "Schema/DreamFXSettings.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor::ScopeSchema
{
	using FObject = TSharedRef<FJsonObject>;
	using FRows = TArray<TSharedPtr<FJsonValue>>;

	static bool Settings(bool bSystem, const FString& Filter, const FObject& Result, FString& Error)
	{
		const auto Query = MakeShared<FJsonObject>();
		Query->SetStringField(TEXT("action"), TEXT("settingsSchema"));
		Query->SetStringField(TEXT("scope"), bSystem ? TEXT("system") : TEXT("emitter"));
		const auto Inventory = MakeShared<FJsonObject>();
		if (!RunSettingsAction(Query, Inventory, Error)) { return false; }
		FRows Fields;
		for (const auto& Field : Inventory->GetArrayField(TEXT("fields")))
		{
			FString Name;
			if (Field->AsObject()->TryGetStringField(TEXT("name"), Name) && (Filter.IsEmpty() || Name == Filter)) { Fields.Add(Field); }
		}
		if (Fields.IsEmpty()) { Error = TEXT("This setting is not represented by the active engine's field registry."); return false; }
		Result->SetStringField(TEXT("provider"), TEXT("nativeProperties"));
		Result->SetArrayField(TEXT("fields"), Fields);
		Result->SetBoolField(TEXT("canPreviewEdit"), false);
		return true;
	}

	// Values are evidence for the current read. They do not grant a second write
	// path. A missing declaration and an omitted native field have different meanings.
	static void SourceValues(const SourceScopes::FSnapshot& State, const SourceScopes::FEntry& Scope, const FObject& Result)
	{
		const bool bSingle = Scope.Kind == TEXT("setting");
		const FString Prefix = Scope.Path == TEXT("/") ? TEXT("/setting/") : Scope.Path + TEXT("/setting/");
		TMap<FName, const SourceScopes::FEntry*> Declared;
		for (const auto& Entry : State.Entries)
		{
			if (Entry.Kind != TEXT("setting") || (bSingle ? &Entry != &Scope
				: !Entry.Path.Equals(Prefix + Entry.Name, ESearchCase::CaseSensitive))) { continue; }
			const FName Name(*Entry.Name);
			if (Entry.bAmbiguous || Declared.Contains(Name)) { Declared.Add(Name, nullptr); }
			else { Declared.Add(Name, &Entry); }
		}
		for (const auto& Field : Result->GetArrayField(TEXT("fields")))
		{
			const auto& Row = Field->AsObject();
			const auto* Found = Declared.Find(FName(*Row->GetStringField(TEXT("name"))));
			if (!Found) { Row->SetStringField(TEXT("valueState"), TEXT("undeclared")); continue; }
			if (!*Found) { Row->SetStringField(TEXT("valueState"), TEXT("ambiguous")); continue; }
			const auto& Entry = **Found;
			const FString& Contents = State.TextFor(Entry.File);
			if (!Entry.Value || Entry.Value->StartOffset < Entry.Start || Entry.Value->EndOffset > Entry.End
				|| Entry.Value->EndOffset <= Entry.Value->StartOffset || Entry.End > Contents.Len())
			{
				Row->SetStringField(TEXT("valueState"), TEXT("unavailable"));
				continue;
			}
			const auto& V = *Entry.Value;
			Row->SetStringField(TEXT("valueState"), State.bBuffer && State.Source.Path == Entry.File ? TEXT("buffer") : TEXT("source"));
			Row->SetStringField(TEXT("value"), Contents.Mid(V.StartOffset, V.EndOffset - V.StartOffset));
			Row->SetStringField(TEXT("declaration"), Entry.File);
			Row->SetNumberField(TEXT("line"), Entry.Location.Line);
			Row->SetStringField(TEXT("valueScope"), Entry.Path);
		}
	}

	static void AssetValues(const NativeScopes::FEntry& Scope, const FObject& Result)
	{
		const TSharedPtr<FJsonObject>* Properties = nullptr;
		Scope.Detail->TryGetObjectField(TEXT("settings"), Properties);
		for (const auto& Field : Result->GetArrayField(TEXT("fields")))
		{
			const auto& Row = Field->AsObject();
			const FString Path = Row->GetStringField(TEXT("path"));
			FString Value;
			bool bEnabled = false;
			if (Path == TEXT("bIsEnabled") && Scope.Detail->TryGetBoolField(TEXT("enabled"), bEnabled))
			{
				Value = bEnabled ? TEXT("True") : TEXT("False");
			}
			else if (!Properties || !*Properties || !(*Properties)->TryGetStringField(Path, Value))
			{
				// A compound native value is one ExportText string. Do not parse it
				// as a guessed JSON tree or substitute a class default for a subfield.
				Row->SetStringField(TEXT("valueState"), TEXT("unavailable"));
				continue;
			}
			Row->SetStringField(TEXT("valueState"), TEXT("asset"));
			Row->SetStringField(TEXT("value"), Value);
			Row->SetStringField(TEXT("valueScope"), Scope.Path);
		}
	}

	struct FQuery
	{
		FString Emitter, Module, Input;
		FName Script;
		bool bNative = false;
		bool bLiteral = false;
		bool bShared = false;

		bool Read(UNiagaraSystem* System, const FObject& Result, FString& Error) const
		{
			FStackAddress Address(System);
			if (!Emitter.IsEmpty()) { Address = Address.WithEmitter(FName(*Emitter)); }
			Address = Address.WithScript(Script);
			TArray<FString> Issues;
			FScriptStackInfo Stack;
			if (Script.IsNone() || !FNiagaraAdapter::GetScriptStackInfo(Address, Stack, Issues))
			{
				Error = TEXT("Could not read the active stack. ") + FString::Join(Issues, TEXT(" | "));
				return false;
			}
			const FModuleInfo* Active = nullptr;
			for (const FModuleInfo& Row : Stack.Modules)
			{
				if (Row.ModuleName != FName(*Module)) { continue; }
				if (Active) { Error = TEXT("More than one module matches this call. Give each instance a distinct alias."); return false; }
				Active = &Row;
			}
			if (!Active || !Active->Script || Active->bIsSetParameters)
			{
				Error = TEXT("Missing or unresolvable module at this scope. Check its exact alias, script version and enabled plugins.");
				return false;
			}
			Result->SetStringField(TEXT("provider"), bNative ? TEXT("isolatedAsset") : TEXT("compiledSource"));
			Result->SetStringField(TEXT("module"), Active->ModuleName.ToString());
			Result->SetStringField(TEXT("script"), Active->Script->IsAsset() ? Active->Script->GetPathName() : TEXT("private"));
			Result->SetBoolField(TEXT("enabled"), Active->bEnabled);
			Result->SetBoolField(TEXT("usesIndex"), false);

			FRows Rows;
			const FString Key = NormalizeInputIdentifier(Input);
			int32 Matches = 0;
			bool bCanPreview = false;
			for (const auto& Pin : Active->Inputs)
			{
				const auto Field = MakeShared<FJsonObject>();
				const FString Name = Pin.Name.ToString();
				const bool bMatch = !Input.IsEmpty() && (bNative ? Name == Input : NormalizeInputIdentifier(Name) == Key);
				const FString Type = FValueLowering::DescribeDeclaredType(Pin.Type);
				Field->SetStringField(TEXT("name"), Name);
				Field->SetStringField(TEXT("identifier"), ToInputIdentifier(Pin.Name));
				Field->SetStringField(TEXT("type"), Type);
				Field->SetBoolField(TEXT("visible"), Pin.bVisible);
				Field->SetBoolField(TEXT("editableInNiagara"), Pin.bEditable);
				Field->SetBoolField(TEXT("dynamic"), Pin.bDynamic);
				const bool bSwitch = Pin.bStaticSwitch || Pin.Type.IsStatic();
				Field->SetBoolField(TEXT("staticSwitch"), bSwitch);
				if (const UEnum* Enum = Pin.Type.GetEnum())
				{
					FRows Values;
					for (int32 I = 0; I < Enum->NumEnums() - 1; ++I)
					{
						if (Enum->HasMetaData(TEXT("Hidden"), I)) { continue; }
						const FString Token = FValueLowering::EnumEntryToSourceToken(Enum, I);
						if (!Token.IsEmpty()) { Values.Add(MakeShared<FJsonValueString>(Token)); }
					}
					Field->SetArrayField(TEXT("choices"), Values);
				}
				bool bReadableLiteral = false;
				if ((bMatch || bSwitch) && Pin.bVisible && !Pin.bDynamic)
				{
					FInputValue Actual;
					Issues.Reset();
					if (FNiagaraAdapter::GetInput(Address.WithModule(Active->ModuleName).WithInput(Pin.Name), Actual, Issues))
					{
						FString Value;
						if (Actual.Mode == EInputValueMode::Enum && Actual.EnumType)
						{
							Value = FValueLowering::EnumEntryToSourceToken(Actual.EnumType, Actual.EnumEntryName);
						}
						else if (Actual.Mode == EInputValueMode::Literal)
						{
							bReadableLiteral = FValueLowering::LiteralToSource(Actual, Pin.Type, Value);
						}
						if (!Value.IsEmpty()) { Field->SetStringField(TEXT("value"), Value); }
						else { Field->SetStringField(TEXT("valueUnavailable"), TEXT("Linked, implicit or not a portable literal.")); }
					}
					else { Field->SetStringField(TEXT("valueUnavailable"), FString::Join(Issues, TEXT(" | "))); }
				}
				if (bMatch)
				{
					++Matches;
					Field->SetBoolField(TEXT("selected"), true);
					bCanPreview = bLiteral && !bShared && bReadableLiteral && Active->bEnabled && Pin.bVisible
						&& Pin.bEditable && !Pin.bDynamic && !bSwitch;
				}
				Rows.Add(MakeShared<FJsonValueObject>(Field));
			}
			Result->SetArrayField(TEXT("inputs"), Rows);
			if (!Input.IsEmpty() && Matches != 1)
			{
				Error = Matches ? TEXT("Ambiguous input in the active schema.") : TEXT("Input absent with these static switches. Inspect the module.");
				return false;
			}
			Result->SetBoolField(TEXT("canPreviewEdit"), bCanPreview);
			return true;
		}
	};

	static bool Source(const FObject& Request, const FObject& Result, const FString& Path, FString& Error)
	{
		SourceScopes::FSnapshot State;
		if (!State.Read(Request, Error)) { return false; }
		const auto* Entry = State.Find(Path, Result, Error);
		if (!Entry) { return false; }
		Result->SetStringField(TEXT("revision"), State.Revision(Path));
		Result->SetStringField(TEXT("kind"), Entry->Kind);
		Result->SetStringField(TEXT("declaration"), Entry->File);
		Result->SetBoolField(TEXT("bufferOwned"), State.bBuffer);
		if (!State.ReadOnly.IsEmpty()) { Result->SetStringField(TEXT("diskBlocked"), State.ReadOnly); }
		if (Path == TEXT("/") || Entry->Kind == TEXT("emitter") || Entry->Kind == TEXT("setting"))
		{
			const bool bSystem = State.Raw.Kind == EDocumentKind::System
				&& (Path == TEXT("/") || Path.StartsWith(TEXT("/setting/")));
			if (!Settings(bSystem, Entry->Kind == TEXT("setting") ? Entry->Name : FString(), Result, Error)) { return false; }
			SourceValues(State, *Entry, Result);
			return true;
		}
		if (Entry->Kind != TEXT("input") && Entry->Kind != TEXT("module"))
		{
			Result->SetStringField(TEXT("provider"), TEXT("declaration"));
			Result->SetStringField(TEXT("type"), Entry->Type);
			Result->SetBoolField(TEXT("canPreviewEdit"), Entry->bCandidate && (State.bBuffer || State.ReadOnly.IsEmpty()));
			return true;
		}
		if (State.Raw.Kind != EDocumentKind::System || Entry->Stack == EStackKind::EventHandler || Entry->Stack == EStackKind::SimulationStage)
		{
			Error = TEXT("An ordinary system stack is required. Use readScope for a shared emitter, event or stage.");
			return false;
		}
		FGenerateOptions Options;
		Options.bTemplatePreview = Options.bStrictVersions = true;
		Options.bSave = false;
		FDiagnosticSink Diagnostics;
		const FGenerateResult Built = FGenerator::Generate(State.Raw, Options, Diagnostics);
		if (!Built.bSucceeded || !Built.System || Built.System->GetOutermost() != GetTransientPackage() || Diagnostics.HasErrors())
		{
			Error = TEXT("Cannot evaluate this module's static switches. ") + Diagnostics.FormatAll();
			return false;
		}
		TStrongObjectPtr<UNiagaraSystem> Scratch(Built.System);
		FQuery Query;
		Query.Emitter = Entry->Emitter;
		Query.Module = Entry->Module;
		Query.Script = FNiagaraAdapter::ScriptNameForStack(Entry->Stack);
		if (Entry->Kind == TEXT("input")) { Query.Input = Entry->Name; }
		Query.bLiteral = Entry->bCandidate;
		Query.bShared = !State.bBuffer && !State.ReadOnly.IsEmpty();
		if (!Query.Read(Scratch.Get(), Result, Error)) { return false; }
		if (!State.Source.IsCurrent()) { Error = TEXT("Source changed during inspection. Read the scope again."); return false; }
		return true;
	}

	static bool Asset(const FObject& Request, const FObject& Result, const FString& Path, FString& Error)
	{
		FString Address;
		if (!Request->TryGetStringField(TEXT("asset"), Address) || !FPackageName::IsValidObjectPath(Address)
			|| Address.Contains(TEXT(":")) || !Address.Contains(TEXT(".")))
		{
			Error = TEXT("Specify the complete system object path.");
			return false;
		}
		auto* System = FindObject<UNiagaraSystem>(nullptr, *Address);
		if (!System && FPackageName::DoesPackageExist(FPackageName::ObjectPathToPackageName(Address)))
		{
			System = LoadObject<UNiagaraSystem>(nullptr, *Address, nullptr, LOAD_NoRedirects | LOAD_NoWarn);
		}
		if (!IsValid(System) || System->IsTemplate() || System->GetPathName() != Address || !System->IsAsset())
		{
			Error = TEXT("No exact system asset at ") + Address;
			return false;
		}
		NativeScopes::FSnapshot State;
		State.Capture(*System);
		const NativeScopes::FEntry *Entry = nullptr, *Module = nullptr, *Stack = nullptr;
		FQuery Query;
		Query.bNative = true;
		for (const auto& Row : State.Entries)
		{
			if (Path == Row.Path)
			{
				if (Entry) { Error = TEXT("Ambiguous scope. Read the outline again."); return false; }
				Entry = &Row;
			}
			if (Path != Row.Path && !Path.StartsWith(Row.Path + TEXT("/"))) { continue; }
			if (Row.Kind == TEXT("emitter")) { Query.Emitter = Row.Name; }
			else if (Row.Kind == TEXT("module")) { Module = &Row; }
			else if (Row.Kind == TEXT("stack")) { Stack = &Row; }
		}
		if (!Entry) { Error = TEXT("No exact scope on the live asset. Read the outline again."); return false; }
		Result->SetStringField(TEXT("revision"), State.Revision(Path));
		Result->SetStringField(TEXT("kind"), Entry->Kind);
		Result->SetBoolField(TEXT("managed"), State.bManaged);
		Result->SetBoolField(TEXT("dirty"), State.bDirty);
		if (!State.Blocker.IsEmpty()) { Result->SetStringField(TEXT("readOnlyReason"), State.Blocker); }
		if (Entry->Kind == TEXT("system") || Entry->Kind == TEXT("settings") || Entry->Kind == TEXT("emitter"))
		{
			const auto* Values = Entry;
			if (Entry->Kind == TEXT("system"))
			{
				Values = State.Entries.FindByPredicate([](const auto& Item) { return Item.Path == TEXT("system/settings"); });
				if (!Values) { Error = TEXT("No system settings snapshot."); return false; }
			}
			if (!Settings(Entry->Kind != TEXT("emitter"), FString(), Result, Error)) { return false; }
			AssetValues(*Values, Result);
			return true;
		}
		if (!Module)
		{
			Result->SetStringField(TEXT("provider"), TEXT("assetFacts"));
			Result->SetObjectField(TEXT("detail"), Entry->Detail);
			Result->SetBoolField(TEXT("canPreviewEdit"), false);
			return true;
		}
		if (!Stack || !Stack->StackScript || Stack->StackScript->GetUsageId().IsValid())
		{
			Error = TEXT("An ordinary stack with an unambiguous script identity is required.");
			return false;
		}
		Query.Script = StaticEnum<ENiagaraScriptUsage>()->GetNameByValue(int64(Stack->StackScript->GetUsage()));
		Query.Module = Module->Name;
		Query.bLiteral = !!Entry->Script && State.Blocker.IsEmpty() && !State.bManaged;
		if (Entry != Module) { Query.Input = Entry->Name; }
		TStrongObjectPtr<UNiagaraSystem> Copy(DuplicateObject<UNiagaraSystem>(System, GetTransientPackage()));
		if (!Copy) { Error = TEXT("Cannot isolate the system for a read-only inspection."); return false; }
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Copy->SetFlags(RF_Transient);
		if (!Query.Read(Copy.Get(), Result, Error)) { return false; }
		if (State.bDirty != System->GetOutermost()->IsDirty()) { Error = TEXT("Asset dirty state changed while reading."); return false; }
		return true;
	}
}

bool UE::DreamFX::Editor::RunScopeSchemaAction(const TSharedRef<FJsonObject>& Request,
	const TSharedRef<FJsonObject>& Result, FString& Error)
{
	FString Scope;
	if (!Request->HasTypedField<EJson::String>(TEXT("scope")) || !Request->TryGetStringField(TEXT("scope"), Scope) || Scope.IsEmpty())
	{
		Error = TEXT("Use an exact scope from outline.");
		return false;
	}
	Result->SetStringField(TEXT("scope"), Scope);
	return Request->HasField(TEXT("source")) ? ScopeSchema::Source(Request, Result, Scope, Error)
		: ScopeSchema::Asset(Request, Result, Scope, Error);
}
