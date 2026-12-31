#include "Native/DreamFXGraphsInternal.h"

#include "EdGraph/EdGraphNode.h"
#include "NiagaraScript.h"
#include "NiagaraDataInterface.h"
#include "NiagaraNodeInput.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::ScratchGraphs
{
	FString Difference(const FValue& Expected, const FValue& Actual, const FString& Path)
	{
		if (!Expected || !Actual || Expected->Type != Actual->Type) { return Path; }
		if (Expected->Type == EJson::Object)
		{
			for (const auto& Pair : Expected->AsObject()->Values)
			{
				const FString Mismatch = Difference(Pair.Value, Actual->AsObject()->TryGetField(Pair.Key), Path + TEXT(".") + Pair.Key);
				if (!Mismatch.IsEmpty()) { return Mismatch; }
			}
			if (Expected->AsObject()->Values.Num() != Actual->AsObject()->Values.Num()) { return Path + TEXT(".fieldCount"); }
			return FString();
		}
		if (Expected->Type == EJson::Array)
		{
			const auto& A = Expected->AsArray();
			const auto& B = Actual->AsArray();
			if (A.Num() != B.Num()) { return Path + TEXT(".length"); }
			for (int32 I = 0; I < A.Num(); ++I)
			{
				const FString Mismatch = Difference(A[I], B[I], Path + FString::Printf(TEXT("[%d]"), I));
				if (!Mismatch.IsEmpty()) { return Mismatch; }
			}
			return FString();
		}
		return FJsonValue::CompareEqual(*Expected, *Actual) ? FString() : Path;
	}

	FString Compact(const FObject& Object)
	{
		FString Text;
		const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
		FJsonSerializer::Serialize(Object, Writer);
		return Text;
	}

	// Use exact paths. A subclass may have its own serializer or need PostLoad fix-ups.
	bool Supported(const FString& ClassPath)
	{
		static const TSet<FString> Paths = {
			TEXT("/Script/NiagaraEditor.NiagaraNodeInput"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeParameterMapGet"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeParameterMapSet"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeCustomHlsl"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeOutput"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeOp"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeFunctionCall"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeIf"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeStaticSwitch"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeSelect"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeConvert"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeUsageSelector"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeSimTargetSelector"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeParameterMapFor"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeParameterMapForWithContinue"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeParameterMapForIndex"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeReadDataSet"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeWriteDataSet"),
			TEXT("/Script/NiagaraEditor.NiagaraNodeOutputTag")
		};
		return Paths.Contains(ClassPath);
	}

	bool SupportsInterface(const FString& ClassPath)
	{
		static const TSet<FString> Classes = {
			TEXT("/Script/Niagara.NiagaraDataInterfaceCurve"),
			TEXT("/Script/Niagara.NiagaraDataInterfaceVectorCurve"),
			TEXT("/Script/Niagara.NiagaraDataInterfaceColorCurve"),
			TEXT("/Script/Niagara.NiagaraDataInterfaceArrayFloat"),
			TEXT("/Script/Niagara.NiagaraDataInterfaceArrayInt32")
		};
		return Classes.Contains(ClassPath);
	}

	UScriptStruct* VersionSchema(const UNiagaraScript& Script)
	{
		const FArrayProperty* Versions = FindFProperty<FArrayProperty>(Script.GetClass(), TEXT("VersionData"));
		const FStructProperty* Inner = Versions ? CastField<FStructProperty>(Versions->Inner) : nullptr;
		return Inner && Inner->Struct->GetStructureSize() == sizeof(FVersionedNiagaraScriptData)
			? Inner->Struct.Get() : nullptr;
	}

	bool Include(const FProperty& Property)
	{
		if (Property.HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated | CPF_SkipSerialization)
			|| Property.GetOwnerStruct() == UEdGraphNode::StaticClass())
		{
			return false;
		}

		// Node presentation is separate. Never restore cache state, editor messages, machine paths
		// or executable upgrade scripts from an exchange document.
		static const TSet<FName> Skip = {
			TEXT("ChangeId"), TEXT("CachedChangeId"), TEXT("PreviousScriptVersion"),
			TEXT("MessageStore"), TEXT("StackMessages"), TEXT("PythonUpgradeScriptWarnings"),
			TEXT("bIsShaderCodeShown"), TEXT("bIsWiringShown"), TEXT("ExpandedItems"),
			TEXT("SourceFile"), TEXT("SourceLine"), TEXT("Source"), TEXT("LastGeneratedVMId"),
			TEXT("ConversionScriptExecution"), TEXT("ConversionScriptAsset"), TEXT("ConversionUtility"),
			TEXT("bUsePythonScriptConversion"), TEXT("PythonConversionScript"), TEXT("PythonUpdateScript"),
			TEXT("ScriptAsset"), TEXT("UpdateScriptExecution"), TEXT("UpdateUtilityClass"),
			TEXT("CachedChangeIdHash"), TEXT("AbsoluteIncludeFilePaths")
		};
		return !Skip.Contains(Property.GetFName()) && !Property.GetName().EndsWith(TEXT("_DEPRECATED"));
	}

	void FReadContext::Gap(const FString& Why)
	{
		Gaps.Add(Json(Location + TEXT(": ") + Why));
	}

	FString FReadContext::Guid(const FGuid& Value) const
	{
		if (!Value.IsValid()) { return FString(); }
		if (const FString* Token = Tokens.Find(Value)) { return *Token; }
		return Value.ToString(EGuidFormats::Digits); // e.g. a selected external script version
	}

	FString FReadContext::Reference(const UObject* Value)
	{
		if (!Value) { return FString(); }
		if (const UNiagaraScript* Script = Cast<UNiagaraScript>(Value))
		{
			if (const FString* Identity = Scripts.Find(Script)) { return *Identity; }
		}
		if (!Value->IsAsset() && !Value->GetOutermost()->GetName().StartsWith(TEXT("/Script/")))
		{
			Gap(FString::Printf(TEXT("unresolved private %s reference, inspect its owner and keep the original"),
				*Value->GetClass()->GetName()));
			return TEXT("unresolved:") + Value->GetClass()->GetName();
		}
		return Value->GetPathName();
	}

	FObject FReadContext::Fields(const UStruct& Schema, const void* Data)
	{
		const FObject Result = MakeShared<FJsonObject>();
		for (TFieldIterator<FProperty> It(&Schema); It; ++It)
		{
			if (!Include(**It)) { continue; }
			if (It->ArrayDim != 1)
			{
				Gap(It->GetName() + TEXT(" uses a fixed-size array. Keep the original."));
				continue;
			}
			if (&Schema == UNiagaraNodeInput::StaticClass() && It->GetFName() == TEXT("DataInterface"))
			{
				const auto* Object = CastField<FObjectPropertyBase>(*It);
				const auto* Interface = Object ? Cast<UNiagaraDataInterface>(Object->GetObjectPropertyValue_InContainer(Data)) : nullptr;
				if (Interface && Interface->GetOuter() == Data && SupportsInterface(Interface->GetClass()->GetPathName()))
				{
					const auto* Default = Interface->GetClass()->GetDefaultObject<UNiagaraDataInterface>();
					bool bDefault = Interface->Equals(Default);
					for (TFieldIterator<FProperty> Setting(Interface->GetClass()); Setting && bDefault; ++Setting)
					{
						if (Setting->HasAnyPropertyFlags(CPF_Edit) && !Setting->Identical_InContainer(Interface, Default))
						{
							bDefault = false;
						}
					}
					if (bDefault)
					{
						Result->SetStringField(It->GetName(), TEXT("defaultDI:") + Interface->GetClass()->GetPathName());
						continue;
					}
					Gap(TEXT("non-default data interface instance, keep the original input"));
				}
			}
			const void* Address = Schema.IsA<UClass>() ? It->ContainerPtrToValuePtr<void>(static_cast<const UObject*>(Data))
				: It->ContainerPtrToValuePtr<void>(Data);
			Result->SetField(It->GetName(), Field(**It, Address));
		}
		return Result;
	}

	FValue FReadContext::Field(const FProperty& Property, const void* Data)
	{
		if (const FStructProperty* Struct = CastField<FStructProperty>(&Property))
		{
			const FName Type = Struct->Struct->GetFName();
			if (Type == TEXT("Guid")) { return Json(Guid(*static_cast<const FGuid*>(Data))); }
			if (Type == TEXT("NiagaraTypeDefinitionHandle") || Type == TEXT("NiagaraTypeDefinition"))
			{
				const FNiagaraTypeDefinition& Def = Type == TEXT("NiagaraTypeDefinitionHandle")
					? **static_cast<const FNiagaraTypeDefinitionHandle*>(Data)
					: *static_cast<const FNiagaraTypeDefinition*>(Data);
				const FObject Portable = MakeShared<FJsonObject>();
				const UObject* ClassOrStruct = Def.IsEnum() ? static_cast<UObject*>(Def.GetEnum()) : Def.GetStruct();
				Portable->SetStringField(TEXT("path"), Reference(ClassOrStruct));
				Portable->SetNumberField(TEXT("flags"), Def.GetFlags());
				return Json(Portable);
			}
			return Json(Fields(*Struct->Struct, Data));
		}
		if (const FObjectPropertyBase* Object = CastField<FObjectPropertyBase>(&Property))
		{
			return Json(Reference(Object->GetObjectPropertyValue(Data)));
		}
		if (const FArrayProperty* Array = CastField<FArrayProperty>(&Property))
		{
			FScriptArrayHelper Items(Array, Data);
			FArray Rows;
			for (int32 I = 0; I < Items.Num(); ++I) { Rows.Add(Field(*Array->Inner, Items.GetRawPtr(I))); }
			return MakeShared<FJsonValueArray>(Rows);
		}
		if (const FMapProperty* Map = CastField<FMapProperty>(&Property))
		{
			FScriptMapHelper Items(Map, Data);
			FArray Rows;
			for (int32 I = 0; I < Items.GetMaxIndex(); ++I)
			{
				if (!Items.IsValidIndex(I)) { continue; }
				const FObject Row = MakeShared<FJsonObject>();
				Row->SetField(TEXT("key"), Field(*Map->KeyProp, Items.GetKeyPtr(I)));
				Row->SetField(TEXT("value"), Field(*Map->ValueProp, Items.GetValuePtr(I)));
				Rows.Add(Json(Row));
			}
			Rows.Sort([](const FValue& A, const FValue& B) { return Compact(A->AsObject().ToSharedRef()) < Compact(B->AsObject().ToSharedRef()); });
			return MakeShared<FJsonValueArray>(Rows);
		}
		if (const FBoolProperty* Flag = CastField<FBoolProperty>(&Property))
		{
			return MakeShared<FJsonValueBoolean>(Flag->GetPropertyValue(Data));
		}
		if (const FStrProperty* String = CastField<FStrProperty>(&Property)) { return Json(String->GetPropertyValue(Data)); }
		if (const FNameProperty* Name = CastField<FNameProperty>(&Property)) { return Json(Name->GetPropertyValue(Data).ToString()); }
		if (const FNumericProperty* Number = CastField<FNumericProperty>(&Property); Number && Number->IsFloatingPoint())
		{
			return Json(FString::Printf(TEXT("%.17g"), Number->GetFloatingPointPropertyValue(Data)));
		}
		if (CastField<FNumericProperty>(&Property) || CastField<FEnumProperty>(&Property) || CastField<FTextProperty>(&Property))
		{
			FString Text;
			Property.ExportTextItem_Direct(Text, Data, nullptr, nullptr, PPF_None);
			return Json(Text);
		}
		Gap(TEXT("cannot encode ") + Property.GetName() + TEXT(" as a portable field, keep the original"));
		return MakeShared<FJsonValueNull>();
	}
}
