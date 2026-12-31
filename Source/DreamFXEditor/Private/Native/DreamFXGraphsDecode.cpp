#include "Native/DreamFXGraphsInternal.h"
#include "Native/DreamFXPackageRevision.h"

#include "Misc/PackageName.h"
#include "NiagaraScript.h"
#include "NiagaraTypeRegistry.h"
#include "NiagaraDataInterface.h"
#include "NiagaraNodeInput.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::ScratchGraphs
{
	static bool Snapshot(const UObject& Object, FDependencies::FEntry& Entry, FString& Error)
	{
		const UPackage* Package = Object.GetOutermost();
		if (Package->IsDirty())
		{
			Error = TEXT("Save the dirty external dependency before restoring: ") + Object.GetPathName();
			return false;
		}
		if (!Object.IsAsset() || !FPackageName::DoesPackageExist(Package->GetName(), &Entry.Filename))
		{
			Error = TEXT("Unsaved external dependency: ") + Object.GetPathName();
			return false;
		}
		if (!HasCurrentSavedPackage(Package, Error))
		{
			Error = Object.GetPathName() + TEXT(": ") + Error;
			return false;
		}
		Entry.Object = &Object;
		Entry.Bytes = FMD5Hash::HashFile(*Entry.Filename);
		if (!Entry.Bytes.IsValid()) { Error = TEXT("Unreadable dependency: ") + Object.GetPathName(); return false; }
		return true;
	}

	bool FDependencies::Capture(const UObject& Object, FString& Error)
	{
		const FString Path = Object.GetPathName();
		if (Path.StartsWith(TEXT("/Script/"))) { return true; }
		if (const FEntry* Known = Entries.Find(Path))
		{
			if (Known->Object.Get() == &Object) { return true; }
			Error = TEXT("Dependency replaced while staging: ") + Path;
			return false;
		}
		FEntry Entry;
		if (!Snapshot(Object, Entry, Error)) { return false; }
		Entries.Add(Path, MoveTemp(Entry));
		return true;
	}

	bool FDependencies::Verify(FString& Error) const
	{
		for (const auto& Pair : Entries)
		{
			const auto* Object = Pair.Value.Object.Get();
			if (!Object || Object->GetPathName() != Pair.Key)
			{
				Error = TEXT("External dependency moved or unloaded during restore: ") + Pair.Key;
				return false;
			}
			FEntry Current;
			if (!Snapshot(*Object, Current, Error)) { return false; }
			if (Current.Filename != Pair.Value.Filename || Current.Bytes != Pair.Value.Bytes)
			{
				Error = TEXT("External dependency changed during restore: ") + Pair.Key;
				return false;
			}
		}
		return true;
	}

	bool FWriteContext::IsRegistered(const UObject* Type)
	{
		if (!Type) { return false; }
		if (RegisteredTypes.IsEmpty())
		{
			for (const FNiagaraTypeDefinition& Def : FNiagaraTypeRegistry::GetRegisteredTypes())
			{
				RegisteredTypes.Add(Def.IsEnum() ? static_cast<UObject*>(Def.GetEnum()) : Def.GetStruct());
			}
		}
		return RegisteredTypes.Contains(Type);
	}

	bool FWriteContext::Fail(const FString& Reason)
	{
		if (Error.IsEmpty()) { Error = Reason; }
		return false;
	}

	bool FWriteContext::Guid(const FString& Token, FGuid& Value)
	{
		if (Token.IsEmpty()) { Value.Invalidate(); return true; }
		if (Token.StartsWith(TEXT("@")))
		{
			if (Token.StartsWith(TEXT("@dep/")) && !Tokens.Contains(Token))
			{
				return Fail(TEXT("Unknown private variable binding ") + Token);
			}
			FGuid& Local = Tokens.FindOrAdd(Token);
			if (!Local.IsValid()) { Local = FGuid::NewGuid(); }
			Value = Local;
			return true;
		}
		return FGuid::ParseExact(Token, EGuidFormats::Digits, Value) || Fail(TEXT("Malformed graph identifier."));
	}

	bool FWriteContext::Reference(const FString& Path, UObject*& Value)
	{
		Value = nullptr;
		if (Path.IsEmpty()) { return true; }
		if (Path.StartsWith(TEXT("private:")))
		{
			Value = Scripts.FindRef(Path);
			return Value != nullptr || Fail(TEXT("Missing or out-of-scope script ") + Path);
		}
		if (Path.Contains(TEXT(":")) || !FPackageName::IsValidObjectPath(Path))
		{
			return Fail(TEXT("Expected a mounted asset or script class, found ") + Path);
		}
		if (Path.StartsWith(TEXT("/Script/")))
		{
			Value = FindObject<UObject>(nullptr, *Path);
		}
		else
		{
			Value = LoadObject<UObject>(nullptr, *Path);
			if (Value && !Value->IsAsset()) { Value = nullptr; }
		}
		if (!Value || Value->GetPathName() != Path) { return Fail(TEXT("Cannot resolve exact dependency ") + Path); }
		return !Dependencies || Dependencies->Capture(*Value, Error);
	}

	// Rebuild only reflected fields of a specifically admitted node, script settings, pin type or
	// variable. Do not import object text or dynamically choose a class from arbitrary input.
	bool FWriteContext::Fields(const UStruct& Schema, void* Data, const FObject& Object)
	{
		int32 Count = 0;
		for (TFieldIterator<FProperty> It(&Schema); It; ++It)
		{
			if (!Include(**It)) { continue; }
			const FValue Value = Object->TryGetField(It->GetName());
			if (&Schema == UNiagaraNodeInput::StaticClass() && It->GetFName() == TEXT("DataInterface") && Value
				&& Value->Type == EJson::String && Value->AsString().StartsWith(TEXT("defaultDI:")))
			{
				auto* Input = static_cast<UNiagaraNodeInput*>(Data);
				const FString Path = Value->AsString().RightChop(10);
				const auto* InterfaceField = CastField<FObjectPropertyBase>(*It);
				UClass* Class = SupportsInterface(Path) ? FindObject<UClass>(nullptr, *Path) : nullptr;
				if (!InterfaceField || !Class || Class != Input->Input.GetType().GetClass()
					|| Class->HasAnyClassFlags(CLASS_Abstract) || !Class->IsChildOf(UNiagaraDataInterface::StaticClass()))
				{
					return Fail(TEXT("Unsupported or mismatched data interface input ") + Path);
				}
				auto* Instance = NewObject<UNiagaraDataInterface>(Input, Class, NAME_None, RF_Transactional);
				InterfaceField->SetObjectPropertyValue_InContainer(Input, Instance);
				++Count;
				continue;
			}
			void* Address = Schema.IsA<UClass>() ? It->ContainerPtrToValuePtr<void>(static_cast<UObject*>(Data))
				: It->ContainerPtrToValuePtr<void>(Data);
			if (!Value || It->ArrayDim != 1 || !Field(**It, Address, Value))
			{
				Error = Schema.GetName() + TEXT(".") + It->GetName() + TEXT(": ")
					+ (Error.IsEmpty() ? FString(TEXT("missing or invalid property")) : Error);
				return false;
			}
			++Count;
		}
		return Count == Object->Values.Num() || Fail(TEXT("Unexpected fields on ") + Schema.GetName());
	}

	bool FWriteContext::Field(const FProperty& Property, void* Data, const FValue& Value)
	{
		if (!Value) { return false; }
		if (const FStructProperty* Struct = CastField<FStructProperty>(&Property))
		{
			const FName Type = Struct->Struct->GetFName();
			if (Type == TEXT("Guid"))
			{
				return Value->Type == EJson::String && Guid(Value->AsString(), *static_cast<FGuid*>(Data));
			}
			if (Value->Type != EJson::Object) { return false; }
			const FObject Object = Value->AsObject().ToSharedRef();
			if (Type == TEXT("NiagaraTypeDefinitionHandle") || Type == TEXT("NiagaraTypeDefinition"))
			{
				FString Path;
				uint8 Flags = 0;
				UObject* Definition = nullptr;
				if (!Object->TryGetStringField(TEXT("path"), Path) || !Object->TryGetNumberField(TEXT("flags"), Flags)
					|| Flags > 3 || !Reference(Path, Definition))
				{
					return Fail(TEXT("Invalid Niagara type or flags."));
				}
				if (Definition && !IsRegistered(Definition))
				{
					return Fail(TEXT("Unregistered Niagara type ") + Path);
				}
				FNiagaraTypeDefinition Def;
				if (UScriptStruct* ScriptStruct = Cast<UScriptStruct>(Definition))
				{
					Def = FNiagaraTypeDefinition(ScriptStruct, FNiagaraTypeDefinition::EAllowUnfriendlyStruct::Allow);
				}
				else if (UEnum* Enum = Cast<UEnum>(Definition)) { Def = FNiagaraTypeDefinition(Enum); }
				else if (UClass* Class = Cast<UClass>(Definition)) { Def = FNiagaraTypeDefinition(Class); }
				else if (Definition || Flags) { return Fail(TEXT("Expected a struct, enum or class.")); }
				Def.SetFlags(static_cast<FNiagaraTypeDefinition::FTypeFlags>(Flags));
				if (Type == TEXT("NiagaraTypeDefinitionHandle"))
				{
					*static_cast<FNiagaraTypeDefinitionHandle*>(Data) = FNiagaraTypeDefinitionHandle(Def);
				}
				else { *static_cast<FNiagaraTypeDefinition*>(Data) = Def; }
				return true;
			}
			if (!Fields(*Struct->Struct, Data, Object)) { return false; }
			if (Type == TEXT("NiagaraVariable"))
			{
				const auto& Variable = *static_cast<const FNiagaraVariable*>(Data);
				const FArray* Bytes = nullptr;
				if (!Object->TryGetArrayField(TEXT("VarData"), Bytes) || (Bytes->Num()
					&& (!Variable.GetType().IsValid() || Bytes->Num() != Variable.GetSizeInBytes())))
				{
					return Fail(TEXT("Variable data does not match the declared type."));
				}
			}
			return true;
		}
		if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(&Property))
		{
			UObject* Resolved = nullptr;
			if (Value->Type != EJson::String || !Reference(Value->AsString(), Resolved)) { return false; }
			if (Resolved && (!Resolved->IsA(Object->PropertyClass)
				|| (Property.HasAnyPropertyFlags(CPF_InstancedReference) && !Resolved->IsAsset())))
			{
				return Fail(TEXT("Mismatched or instanced object reference."));
			}
			Object->SetObjectPropertyValue(Data, Resolved);
			return true;
		}
		if (const FArrayProperty* Array = CastField<FArrayProperty>(&Property))
		{
			if (Value->Type != EJson::Array || Value->AsArray().Num() > 65536) { return false; }
			const FArray& Rows = Value->AsArray();
			FScriptArrayHelper Items(Array, Data);
			Items.Resize(Rows.Num());
			for (int32 I = 0; I < Rows.Num(); ++I)
			{
				if (!Field(*Array->Inner, Items.GetRawPtr(I), Rows[I])) { return false; }
			}
			return true;
		}
		if (const FMapProperty* Map = CastField<FMapProperty>(&Property))
		{
			if (Value->Type != EJson::Array || Value->AsArray().Num() > 65536) { return false; }
			FScriptMapHelper Items(Map, Data);
			Items.EmptyValues();
			for (const FValue& Row : Value->AsArray())
			{
				if (!Row || Row->Type != EJson::Object) { return false; }
				const auto& Pair = Row->AsObject();
				const int32 Index = Items.AddDefaultValue_Invalid_NeedsRehash();
				if (!Field(*Map->KeyProp, Items.GetKeyPtr(Index), Pair->TryGetField(TEXT("key")))
					|| !Field(*Map->ValueProp, Items.GetValuePtr(Index), Pair->TryGetField(TEXT("value"))))
				{
					Items.EmptyValues();
					return false;
				}
			}
			Items.Rehash();
			return true;
		}
		if (const FBoolProperty* Flag = CastField<FBoolProperty>(&Property))
		{
			if (Value->Type != EJson::Boolean) { return false; }
			Flag->SetPropertyValue(Data, Value->AsBool());
			return true;
		}
		if (Value->Type != EJson::String) { return false; }
		const FString Text = Value->AsString();
		if (const FStrProperty* String = CastField<FStrProperty>(&Property))
		{
			String->SetPropertyValue(Data, Text);
			return true;
		}
		if (const FNameProperty* Name = CastField<FNameProperty>(&Property))
		{
			if (Text.Len() >= NAME_SIZE) { return false; }
			Name->SetPropertyValue(Data, FName(*Text));
			return true;
		}
		if (CastField<FTextProperty>(&Property) && Text.IsEmpty())
		{
			*static_cast<FText*>(Data) = FText::GetEmpty();
			return true;
		}
		if (CastField<FNumericProperty>(&Property) || CastField<FEnumProperty>(&Property) || CastField<FTextProperty>(&Property))
		{
			const TCHAR* End = Property.ImportText_Direct(*Text, Data, nullptr, PPF_DuplicateVerbatim);
			return End && *End == 0;
		}
		return false;
	}
}
