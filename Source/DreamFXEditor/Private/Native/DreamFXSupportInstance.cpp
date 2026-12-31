#include "Native/DreamFXSupportCollection.h"

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "UObject/Package.h"
#include "UObject/PackageFileSummary.h"

namespace UE::DreamFX::Editor::Support::Collection
{
	static bool ParentFacts(UNiagaraParameterCollection* Parent, const FObject& Snapshot, FValues& Gaps, FString& Error)
	{
		UPackage* Package = Parent->GetOutermost();
		const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		const auto Facts = MakeShared<FJsonObject>();
		if (!InspectCollection(Parent, Facts, Error)) { return false; }
		for (const auto& Gap : Facts->GetArrayField(TEXT("gaps")))
		{
			Gaps.Add(MakeShared<FJsonValueString>(TEXT("parent: ") + Gap->AsString()));
		}
		Facts->SetBoolField(TEXT("dirty"), Package->IsDirty());
		if (Package->IsDirty()) { Gaps.Add(MakeShared<FJsonValueString>(TEXT("parent: unsaved changes"))); }
		const FMD5Hash Hash = FMD5Hash::HashFile(*File);
		Facts->SetStringField(TEXT("fileHash"), Hash.IsValid() ? LexToString(Hash) : FString());
		TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*File, FILEREAD_Silent));
		if (!Hash.IsValid() || !Reader)
		{
			Gaps.Add(MakeShared<FJsonValueString>(TEXT("parent: missing saved package")));
		}
		else
		{
			FPackageFileSummary Header;
			*Reader << Header;
			if (Reader->IsError() || Header.GetSavedHash() != Package->GetSavedHash())
			{
				Gaps.Add(MakeShared<FJsonValueString>(TEXT("parent: disk revision differs from the loaded package")));
			}
		}
		Snapshot->SetObjectField(TEXT("parentFacts"), Facts);
		return true;
	}

	static void DescribeInstance(UNiagaraParameterCollection* Parent, const FVariables& Variables, const TSet<FName>& Overridden,
		const FObject& Snapshot, const FValues& Gaps)
	{
		const auto Declaration = MakeShared<FJsonObject>();
		Declaration->SetStringField(TEXT("kind"), TEXT("instance"));
		Declaration->SetStringField(TEXT("parent"), Parent->GetOutermost()->GetName());
		FValues Overrides, Effective;
		for (const auto& Variable : Variables)
		{
			const bool bOverride = Overridden.Contains(Variable.GetName());
			if (bOverride) { Overrides.Add(MakeShared<FJsonValueObject>(DescribeVariable(Variable))); }
			const auto Entry = DescribeVariable(Variable);
			Entry->SetBoolField(TEXT("overridden"), bOverride);
			Effective.Add(MakeShared<FJsonValueObject>(Entry));
		}
		Declaration->SetArrayField(TEXT("overrides"), MoveTemp(Overrides));
		Snapshot->SetObjectField(TEXT("declaration"), Declaration);
		Snapshot->SetArrayField(TEXT("effective"), MoveTemp(Effective));
		Snapshot->SetArrayField(TEXT("gaps"), Gaps);
	}

	bool InspectInstance(UNiagaraParameterCollectionInstance* Asset, const FObject& Snapshot, FString& Error)
	{
		auto* Parent = Asset->GetParent();
		if (!IsValid(Parent) || !Parent->IsAsset() || !ValidPath(Parent->GetOutermost()->GetName(), false))
		{
			return Fail(Error, TEXT("Missing reference to a standalone collection."));
		}
		FValues Gaps;
		FVariables Variables;
		if (!ParentFacts(Parent, Snapshot, Gaps, Error) || !ReadVariables(Parent, Asset, Variables, Gaps, Error)) { return false; }
		TSet<FName> Overridden;
		for (const auto& Variable : Variables)
		{
			const auto Param = Parent->CollectionParameterFromFriendlyParameter(Variable);
			if (Asset->OverridesParameter(Param)) { Overridden.Add(Variable.GetName()); }
			else
			{
				const uint8* Default = Parent->GetDefaultInstance()->GetParameterStore().GetParameterData(Param);
				if (!Default || FMemory::Memcmp(Default, Variable.GetData(), Param.GetSizeInBytes()) != 0)
				{
					Gaps.Add(MakeShared<FJsonValueString>(TEXT("Stale inherited value: ") + Param.GetName().ToString()));
				}
			}
		}
		if (Asset->OverridenParameters.Num() != Overridden.Num())
		{
			Gaps.Add(MakeShared<FJsonValueString>(TEXT("Unresolved instance overrides")));
		}
		DescribeInstance(Parent, Variables, Overridden, Snapshot, Gaps);
		return true;
	}

	bool PlanInstance(const FString& Path, const FObject& Declaration, FPlan& Plan, FString& Error)
	{
		if (!Fields(Declaration, {TEXT("kind"), TEXT("parent"), TEXT("overrides")}, Error)) { return false; }
		FString ParentPath;
		const FValues* Rows = nullptr;
		if (!String(Declaration, TEXT("parent"), ParentPath) || !Declaration->TryGetArrayField(TEXT("overrides"), Rows))
		{
			return Fail(Error, TEXT("An instance requires a parent package and an explicit overrides array."));
		}
		if (Path.Equals(ParentPath, ESearchCase::IgnoreCase))
		{
			return Fail(Error, TEXT("Dependency cycle: ") + Path + TEXT(" -> ") + ParentPath);
		}
		UObject* Loaded = LoadExact(ParentPath, Error);
		if (!Loaded) { return false; }
		if (Loaded->GetClass() != UNiagaraParameterCollection::StaticClass())
		{
			return Fail(Error, TEXT("Expected a Niagara parameter collection at ") + ParentPath);
		}
		auto* Parent = CastChecked<UNiagaraParameterCollection>(Loaded);
		FValues Gaps;
		FVariables Effective, Overrides;
		if (!ParentFacts(Parent, Plan.Snapshot, Gaps, Error) ||
			!ReadVariables(Parent, Parent->GetDefaultInstance(), Effective, Gaps, Error)) { return false; }
		if (!Gaps.IsEmpty()) { return Fail(Error, ParentPath + TEXT(" / ") + Gaps[0]->AsString()); }
		if (!ParseVariables(*Rows, Overrides, Error)) { return false; }

		TSet<FName> Overridden;
		for (const auto& Override : Overrides)
		{
			auto* Variable = Effective.FindByPredicate([&](const FNiagaraVariable& Item) { return Item.GetName() == Override.GetName(); });
			if (!Variable || Variable->GetType() != Override.GetType())
			{
				return Fail(Error, TEXT("Missing or incompatible parameter: ") + Override.GetName().ToString());
			}
			Variable->SetData(Override.GetData());
			Overridden.Add(Variable->GetName());
		}
		DescribeInstance(Parent, Effective, Overridden, Plan.Snapshot, Gaps);
		Plan.Instantiate = [Parent, Overrides = MoveTemp(Overrides)](UPackage* Package, FName Name, FString& Reason) -> UObject*
		{
			auto* Asset = NewObject<UNiagaraParameterCollectionInstance>(Package, Name, RF_Public | RF_Standalone | RF_Transactional);
			Asset->SetParent(Parent);
			for (const auto& Override : Overrides)
			{
				const auto Param = Parent->CollectionParameterFromFriendlyParameter(Override);
				Asset->SetOverridesParameter(Param, true);
				if (!Asset->GetParameterStore().SetParameterData(Override.GetData(), Param))
				{
					Reason = TEXT("Failed to set override: ") + Param.GetName().ToString();
					return nullptr;
				}
			}
			return Asset;
		};
		return true;
	}
}
#endif
