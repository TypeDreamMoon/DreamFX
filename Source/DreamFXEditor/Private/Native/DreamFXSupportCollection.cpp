#include "Native/DreamFXSupportCollection.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "AssetRegistry/ARFilter.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"

namespace UE::DreamFX::Editor::Support::Collection
{
	struct FType
	{
		const TCHAR* Token;
		const FNiagaraTypeDefinition& Native;
		int32 Components;
	};

	static TConstArrayView<FType> Types()
	{
		// Restrict byte access to native Niagara scalar and float tuples of verified size.
		static const FType Table[] = {
			{TEXT("bool"), FNiagaraTypeDefinition::GetBoolDef(), 1},
			{TEXT("int"), FNiagaraTypeDefinition::GetIntDef(), 1},
			{TEXT("float"), FNiagaraTypeDefinition::GetFloatDef(), 1},
			{TEXT("vec2"), FNiagaraTypeDefinition::GetVec2Def(), 2},
			{TEXT("vec3"), FNiagaraTypeDefinition::GetVec3Def(), 3},
			{TEXT("vec4"), FNiagaraTypeDefinition::GetVec4Def(), 4},
			{TEXT("color"), FNiagaraTypeDefinition::GetColorDef(), 4},
			{TEXT("quat"), FNiagaraTypeDefinition::GetQuatDef(), 4}
		};
		return MakeArrayView(Table);
	}

	static bool Identifier(const FString& Name)
	{
		if (Name.IsEmpty() || Name.Len() > 128 || Name.Equals(TEXT("None"), ESearchCase::IgnoreCase) ||
			FChar::IsDigit(Name[0])) { return false; }
		for (TCHAR C : Name)
		{
			if (C != TEXT('_') && !FChar::IsAlnum(C)) { return false; }
		}
		return true;
	}

	static bool SetValue(const FType& Type, const TSharedPtr<FJsonValue>& Value, FNiagaraVariable& Var)
	{
		if (!Value || Type.Native.GetSize() != Type.Components * int32(sizeof(float))) { return false; }
		if (Type.Native == FNiagaraTypeDefinition::GetBoolDef())
		{
			if (Value->Type != EJson::Boolean) { return false; }
			Var.SetValue(FNiagaraBool(Value->AsBool()));
		}
		else if (Type.Native == FNiagaraTypeDefinition::GetIntDef())
		{
			if (Value->Type != EJson::Number || !InRange(Value->AsNumber(), MIN_int32, MAX_int32)) { return false; }
			Var.SetValue(int32(Value->AsNumber()));
		}
		else if (Type.Components == 1)
		{
			if (Value->Type != EJson::Number || !IsFloat(Value->AsNumber())) { return false; }
			Var.SetValue(float(Value->AsNumber()));
		}
		else
		{
			const FValues* Items = nullptr;
			if (!Value->TryGetArray(Items) || Items->Num() != Type.Components) { return false; }
			float Data[4] = {};
			for (int32 Index = 0; Index < Items->Num(); ++Index)
			{
				const auto& Item = (*Items)[Index];
				if (!Item || Item->Type != EJson::Number || !IsFloat(Item->AsNumber())) { return false; }
				Data[Index] = float(Item->AsNumber());
			}
			Var.SetData(reinterpret_cast<const uint8*>(Data));
		}
		return true;
	}

	bool ParseVariables(const FValues& Rows, FVariables& Variables, FString& Error)
	{
		TSet<FName> Seen;
		for (const auto& Value : Rows)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			if (!Value || !Value->TryGetObject(Object)) { return Fail(Error, TEXT("Expected a parameter object.")); }
			const FObject Row = Object->ToSharedRef();
			if (!Fields(Row, {TEXT("name"), TEXT("type"), TEXT("value")}, Error)) { return false; }
			FString Name, Token;
			if (!String(Row, TEXT("name"), Name) || !Identifier(Name) || Seen.Contains(FName(*Name)))
			{
				return Fail(Error, TEXT("Invalid or duplicate parameter name: ") + Name);
			}
			Seen.Add(FName(*Name));
			if (!String(Row, TEXT("type"), Token)) { return Fail(Error, TEXT("Missing type for ") + Name); }
			const auto* Type = Types().FindByPredicate([&](const FType& Item) { return Token == Item.Token; });
			if (!Type) { return Fail(Error, TEXT("Unsupported parameter type: ") + Token); }
			FNiagaraVariable& Variable = Variables.Emplace_GetRef(Type->Native, FName(*Name));
			if (!SetValue(*Type, Row->TryGetField(TEXT("value")), Variable))
			{
				return Fail(Error, TEXT("Invalid ") + Token + TEXT(" value for ") + Name);
			}
		}
		return true;
	}

	FObject DescribeVariable(const FNiagaraVariable& Variable)
	{
		const auto* Type = Types().FindByPredicate([&](const FType& Item) { return Variable.GetType() == Item.Native; });
		check(Type);
		const auto Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("name"), Variable.GetName().ToString());
		Row->SetStringField(TEXT("type"), Type->Token);
		if (Type->Native == FNiagaraTypeDefinition::GetBoolDef())
		{
			Row->SetBoolField(TEXT("value"), Variable.GetValue<FNiagaraBool>().GetValue());
		}
		else if (Type->Native == FNiagaraTypeDefinition::GetIntDef())
		{
			Row->SetNumberField(TEXT("value"), Variable.GetValue<int32>());
		}
		else if (Type->Components == 1)
		{
			Row->SetNumberField(TEXT("value"), Variable.GetValue<float>());
		}
		else
		{
			float Data[4] = {};
			FMemory::Memcpy(Data, Variable.GetData(), Variable.GetSizeInBytes());
			FValues Values;
			for (int32 Index = 0; Index < Type->Components; ++Index) { Values.Add(MakeShared<FJsonValueNumber>(Data[Index])); }
			Row->SetArrayField(TEXT("value"), MoveTemp(Values));
		}
		return Row;
	}

	bool ReadVariables(UNiagaraParameterCollection* Parent, UNiagaraParameterCollectionInstance* Instance,
		FVariables& Variables, FValues& Gaps, FString& Error)
	{
		if (!Instance || !Parent || Instance->GetParent() != Parent)
		{
			return Fail(Error, TEXT("Missing collection or invalid instance parent."));
		}
		if (Parent->GetSourceCollection()) { Gaps.Add(MakeShared<FJsonValueString>(TEXT("SourceMaterialCollection"))); }
		if (!Identifier(Parent->GetNamespace().ToString())) { Gaps.Add(MakeShared<FJsonValueString>(TEXT("Namespace"))); }
		if (Parent->GetParameters().IsEmpty()) { Gaps.Add(MakeShared<FJsonValueString>(TEXT("Empty parameter list"))); }
		TSet<FName> Seen;
		for (const auto& Param : Parent->GetParameters())
		{
			const FName Friendly = Parent->FriendlyNameFromParameterName(Param.GetName());
			const auto* Type = Types().FindByPredicate([&](const FType& Item) { return Param.GetType() == Item.Native; });
			if (!Type || Type->Native.GetSize() != Type->Components * int32(sizeof(float)) ||
				!Identifier(Friendly.ToString()) || Parent->ConditionalAddFullNamespace(Friendly) != Param.GetName() || Seen.Contains(Friendly))
			{
				Gaps.Add(MakeShared<FJsonValueString>(Param.GetName().ToString() + TEXT(" / ") + Param.GetType().GetName()));
				continue;
			}
			Seen.Add(Friendly);
			const uint8* Data = Instance->GetParameterStore().GetParameterData(Param);
			if (!Data) { return Fail(Error, TEXT("Parameter absent in store: ") + Param.GetName().ToString()); }
			FNiagaraVariable& Var = Variables.Emplace_GetRef(Param.GetType(), Friendly);
			Var.SetData(Data);
			if (Type->Native == FNiagaraTypeDefinition::GetBoolDef())
			{
				if (!Var.GetValue<FNiagaraBool>().IsValid()) { return Fail(Error, TEXT("Malformed bool: ") + Friendly.ToString()); }
			}
			else if (Type->Native != FNiagaraTypeDefinition::GetIntDef())
			{
				float Numbers[4] = {};
				FMemory::Memcpy(Numbers, Data, Var.GetSizeInBytes());
				for (float Number : Numbers)
				{
					if (!FMath::IsFinite(Number)) { return Fail(Error, TEXT("Non-finite value: ") + Friendly.ToString()); }
				}
			}
		}
		return true;
	}

	static void DescribeCollection(FName Namespace, const FVariables& Variables, const FObject& Snapshot, const FValues& Gaps)
	{
		const auto Declaration = MakeShared<FJsonObject>();
		Declaration->SetStringField(TEXT("kind"), TEXT("collection"));
		Declaration->SetStringField(TEXT("namespace"), Namespace.ToString());
		FValues Rows;
		for (const auto& Variable : Variables) { Rows.Add(MakeShared<FJsonValueObject>(DescribeVariable(Variable))); }
		Declaration->SetArrayField(TEXT("parameters"), MoveTemp(Rows));
		Snapshot->SetObjectField(TEXT("declaration"), Declaration);
		Snapshot->SetArrayField(TEXT("gaps"), Gaps);
	}

	bool InspectCollection(UNiagaraParameterCollection* Asset, const FObject& Snapshot, FString& Error)
	{
		FVariables Variables;
		FValues Gaps;
		if (!ReadVariables(Asset, Asset->GetDefaultInstance(), Variables, Gaps, Error)) { return false; }
		DescribeCollection(Asset->GetNamespace(), Variables, Snapshot, Gaps);
		return true;
	}

	static bool NamespaceAvailable(const FString& Path, FName Namespace, FString& Error)
	{
		auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		if (!Registry.IsSearchAllAssets()) { Registry.SearchAllAssets(true); }
		Registry.WaitForCompletion();
		if (Registry.IsLoadingAssets()) { return Fail(Error, TEXT("Cannot verify collection namespaces during asset discovery.")); }
		// Mixed registry queries suppress disk entries for loaded packages. Reserve both
		// versions until the author saves or discards a pending namespace rename.
		FARFilter Disk;
		Disk.ClassPaths.Add(UNiagaraParameterCollection::StaticClass()->GetClassPathName());
		Disk.bRecursiveClasses = true;
		Disk.bIncludeOnlyOnDiskAssets = true;
		TArray<FAssetData> Assets;
		if (!Registry.GetAssets(Disk, Assets))
		{
			return Fail(Error, TEXT("Cannot verify persisted collection namespaces."));
		}
		const FName Target(*Path);
		TSet<FName> SavedPackages;
		for (const auto& Asset : Assets)
		{
			if (Asset.PackageName == Target) { continue; }
			SavedPackages.Add(Asset.PackageName);
			FName Other;
			if (!Asset.GetTagValue(TEXT("Namespace"), Other))
			{
				return Fail(Error, TEXT("Missing namespace tag on ") + Asset.PackageName.ToString());
			}
			if (Other == Namespace) { return Fail(Error, TEXT("Namespace already used by ") + Asset.PackageName.ToString()); }
		}
		for (TObjectIterator<UNiagaraParameterCollection> It; It; ++It)
		{
			if (!It->IsAsset() || It->GetOutermost()->GetFName() == Target) { continue; }
			if (It->GetNamespace() == Namespace)
			{
				return Fail(Error, TEXT("Namespace already used by ") + It->GetPathName());
			}
			const UPackage* Package = It->GetOutermost();
			if (Package->IsDirty() && !SavedPackages.Contains(Package->GetFName()) && FPackageName::DoesPackageExist(Package->GetName()))
			{
				return Fail(Error, TEXT("Cannot verify saved namespace for dirty collection: ") + It->GetPathName());
			}
		}
		return true;
	}

	bool PlanCollection(const FString& Path, const FObject& Declaration, FPlan& Plan, FString& Error)
	{
		if (!Fields(Declaration, {TEXT("kind"), TEXT("namespace"), TEXT("parameters")}, Error)) { return false; }
		FString Name;
		const FValues* Rows = nullptr;
		if (!String(Declaration, TEXT("namespace"), Name) || !Identifier(Name))
		{
			return Fail(Error, TEXT("Invalid collection namespace."));
		}
		if (!Declaration->TryGetArrayField(TEXT("parameters"), Rows) || Rows->IsEmpty())
		{
			return Fail(Error, TEXT("Collection requires non-empty parameters."));
		}
		FVariables Variables;
		const FName Namespace(*Name);
		if (!ParseVariables(*Rows, Variables, Error) || !NamespaceAvailable(Path, Namespace, Error)) { return false; }
		DescribeCollection(Namespace, Variables, Plan.Snapshot, {});
		Plan.Instantiate = [Namespace, Variables = MoveTemp(Variables)](UPackage* Package, FName AssetName, FString& Reason) -> UObject*
		{
			// Niagara builds a private cached NPC.<namespace>. prefix in the constructor. Name
			// the new private object first, then finalize its asset name before publication.
			auto* Asset = NewObject<UNiagaraParameterCollection>(Package, Namespace, RF_Transactional);
			if ((AssetName != Namespace && !Asset->Rename(*AssetName.ToString(), Package,
				REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty)) ||
				Asset->GetNamespace() != Namespace || !Asset->GetDefaultInstance())
			{
				Reason = TEXT("Cannot establish the requested collection namespace and asset name.");
				return nullptr;
			}
			for (const auto& Variable : Variables)
			{
				const FNiagaraVariable Param = Asset->CollectionParameterFromFriendlyParameter(Variable);
				if (Asset->AddParameter(Param) == INDEX_NONE ||
					!Asset->GetDefaultInstance()->GetParameterStore().SetParameterData(Variable.GetData(), Param))
				{
					Reason = TEXT("Failed to create parameter: ") + Param.GetName().ToString();
					return nullptr;
				}
			}
			Asset->RefreshCompileId();
			Asset->SetFlags(RF_Public | RF_Standalone);
			return Asset;
		};
		return true;
	}
}
#endif
