#include "Misc/AutomationTest.h"
#include "Native/DreamFXStatelessCreate.h"

#if WITH_AUTOMATION_TESTS && DREAMFX_STATELESS_CREATE

#include "AssetRegistry/AssetRegistryModule.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Native/DreamFXStateless.h"
#include "NiagaraEmitterBase.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "PackageTools.h"
#include "Stateless/NiagaraStatelessDistribution.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::StatelessTests
{
	struct FSampleFixture
	{
		FAutomationTestBase& Test;
		const FString Name = TEXT("NS_CopyTest_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Target = TEXT("/Game/DreamFXStateless/") + Name;
		const FString Path = Target + TEXT(".") + Name;
		const FString File = FPackageName::LongPackageNameToFilename(Target, FPackageName::GetAssetPackageExtension());
		TArray<uint8> Owned;

		explicit FSampleFixture(FAutomationTestBase& InTest) : Test(InTest) {}

		bool Record()
		{
			return Test.TestTrue(TEXT("saved fixture"), FFileHelper::LoadFileToArray(Owned, *File) && !Owned.IsEmpty());
		}

		UNiagaraSystem* Reload()
		{
			if (UNiagaraSystem* Loaded = FindObject<UNiagaraSystem>(nullptr, *Path))
			{
				FText Why;
				UPackageTools::UnloadPackages({ Loaded->GetOutermost() }, Why);
				CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
				if (!Test.TestNull(TEXT("must truly unload"), FindObject<UNiagaraSystem>(nullptr, *Path)))
				{
					Test.AddError(Why.ToString());
					return nullptr;
				}
			}
			UNiagaraSystem* Result = LoadObject<UNiagaraSystem>(nullptr, *Path);
			Test.TestNotNull(TEXT("reload sample"), Result);
			return Result;
		}

		~FSampleFixture()
		{
			if (Owned.IsEmpty()) { return; }
			TArray<uint8> Bytes;
			if (!Test.TestTrue(TEXT("package unchanged since save"), FFileHelper::LoadFileToArray(Bytes, *File) && Bytes == Owned)) { return; }
			if (UNiagaraSystem* System = FindObject<UNiagaraSystem>(nullptr, *Path))
			{
				FAssetRegistryModule::AssetDeleted(System);
				System->ClearFlags(RF_Public | RF_Standalone);
			}
			Test.TestTrue(TEXT("remove only owned fixture"), IFileManager::Get().Delete(*File));
		}
	};

	static bool CheckCopiedSystem(FAutomationTestBase& Test, UNiagaraSystem* System, bool bChanged)
	{
		if (!System || !Test.TestEqual(TEXT("two copied handles"), System->GetEmitterHandles().Num(), 2)) { return false; }
		const FNiagaraEmitterHandle& Handle = System->GetEmitterHandles()[bChanged ? 0 : 1];
		const FNiagaraEmitterHandle& Core = System->GetEmitterHandles()[bChanged ? 1 : 0];
		if (!Test.TestTrue(TEXT("correct mode and order"), Handle.GetEmitterMode() == ENiagaraEmitterMode::Stateless
			&& Handle.GetName() == TEXT("Sparks") && Core.GetName() == TEXT("Core") && Core.GetEmitterMode() == ENiagaraEmitterMode::Standard))
		{
			return false;
		}
		const UObject* Emitter = Handle.GetEmitterBase();
		if (!Test.TestTrue(TEXT("independent emitter owner"), Emitter && Emitter->GetOuter() == System)) { return false; }
		const FArrayProperty* Array = FindFProperty<FArrayProperty>(Emitter->GetClass(), TEXT("SpawnInfos"));
		const FStructProperty* Struct = Array ? CastField<FStructProperty>(Array->Inner) : nullptr;
		if (!Test.TestNotNull(TEXT("native spawn info"), Struct)) { return false; }
		FScriptArrayHelper Items(Array, Array->ContainerPtrToValuePtr<void>(Emitter));
		const FStructProperty* Amount = FindFProperty<FStructProperty>(Struct->Struct, TEXT("Amount"));
		if (!Test.TestTrue(TEXT("native burst"), Items.Num() == 2 && Amount
			&& Amount->Struct->GetName() == TEXT("NiagaraDistributionRangeInt"))) { return false; }
		const auto* Burst = Amount->ContainerPtrToValuePtr<FNiagaraDistributionRangeInt>(Items.GetRawPtr(1));
		return Test.TestTrue(TEXT("independent native amount and mode"), bChanged
			? Burst->IsRange() && Burst->Min == 9 && Burst->Max == 15
			: Burst->IsConstant() && Burst->Min == 8 && Burst->Max == 8);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStatelessCopyTest,
	"DreamFX.Native.Stateless.ReviewedCopy",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStatelessCopyTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	using namespace UE::DreamFX::Editor::StatelessTests;
	FSampleFixture Original(*this), Clone(*this), Changed(*this);
	const auto Request = MakeShared<FJsonObject>();
	const auto Schema = MakeShared<FJsonObject>();
	FString Error;
	Request->SetStringField(TEXT("operation"), TEXT("schema"));
	if (!RunStatelessAction(Request, Schema, Error)) { AddError(Error); return false; }
	Request->SetStringField(TEXT("operation"), TEXT("create"));
	Request->SetStringField(TEXT("target"), Original.Target);
	const auto Spec = Schema->GetObjectField(TEXT("example"));
	Request->SetObjectField(TEXT("spec"), Spec);
	if (!RunStatelessAction(Request, MakeShared<FJsonObject>(), Error)) { AddError(Error); return false; }
	if (!Original.Record()) { return false; }
	UNiagaraSystem* Source = Original.Reload();
	if (!CheckCopiedSystem(*this, Source, false)) { return false; }
	Request->SetStringField(TEXT("asset"), Original.Path);
	Request->RemoveField(TEXT("spec"));
	Request->SetStringField(TEXT("operation"), TEXT("previewCopy"));
	Request->SetStringField(TEXT("target"), Clone.Target);
	const auto Preview = MakeShared<FJsonObject>();
	if (!RunStatelessAction(Request, Preview, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("no requested changes"), Preview->GetArrayField(TEXT("changes")).IsEmpty());
	TestNull(TEXT("preview did not create destination"), FindPackage(nullptr, *Clone.Target));
	TestFalse(TEXT("preview leaves original clean"), Source->GetOutermost()->IsDirty());
	Request->SetStringField(TEXT("operation"), TEXT("copy"));
	Request->SetStringField(TEXT("review"), Preview->GetStringField(TEXT("review")));
	if (!RunStatelessAction(Request, MakeShared<FJsonObject>(), Error)) { AddError(Error); return false; }
	if (!Clone.Record() || !CheckCopiedSystem(*this, Clone.Reload(), false)) { return false; }
	TestFalse(TEXT("reapplying a review cannot replace the destination"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));

	Source = FindObject<UNiagaraSystem>(nullptr, *Original.Path);
	if (!TestNotNull(TEXT("source still available"), Source)) { return false; }
	Request->SetStringField(TEXT("target"), Changed.Target);
	TestFalse(TEXT("retargeted review"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	Request->SetStringField(TEXT("operation"), TEXT("previewCopy"));
	FMetaData& Meta = Source->GetOutermost()->GetMetaData();
	const TCHAR* RecipeKey = TEXT("DreamFX.Stateless.RecipeV1");
	const FString OriginalRecipe = Meta.GetValue(Source, RecipeKey);
	Meta.RemoveValue(Source, RecipeKey);
	TestFalse(TEXT("unstamped asset cannot be adopted"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	Meta.SetValue(Source, RecipeKey, *OriginalRecipe);
	const FBoolProperty* Switch = FindFProperty<FBoolProperty>(Source->GetEmitterHandles()[1].GetEmitterBase()->GetClass(),
		TEXT("bForceOutputUniqueID"));
	if (!TestNotNull(TEXT("undeclared native setting exists"), Switch)) { return false; }
	UObject* Sparks = Source->GetEmitterHandles()[1].GetEmitterBase();
	const bool bInitial = Switch->GetPropertyValue_InContainer(Sparks);
	Switch->SetPropertyValue_InContainer(Sparks, !bInitial);
	TestFalse(TEXT("unstamped native drift even without dirty flag"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("drift diagnostic"), Error.Contains(TEXT("DFX8017")));
	Switch->SetPropertyValue_InContainer(Sparks, bInitial);
	Source->GetOutermost()->SetDirtyFlag(true);
	TestFalse(TEXT("unsaved source"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("unsaved flag preserved"), Source->GetOutermost()->IsDirty());
	Source->GetOutermost()->SetDirtyFlag(false);

	Request->SetObjectField(TEXT("spec"), Spec);
	const auto Amount = Spec->GetObjectField(TEXT("burst"));
	Amount->SetStringField(TEXT("mode"), TEXT("Expression"));
	TestFalse(TEXT("unsupported distribution"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	Amount->SetStringField(TEXT("mode"), TEXT("UniformRange"));
	Amount->SetArrayField(TEXT("values"), { MakeShared<FJsonValueNumber>(9), MakeShared<FJsonValueNumber>(15) });
	Spec->SetBoolField(TEXT("statelessFirst"), true);
	const auto Proposal = MakeShared<FJsonObject>();
	if (!RunStatelessAction(Request, Proposal, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("only amount and order differ"), Proposal->GetArrayField(TEXT("changes")).Num(), 2);
	Request->SetStringField(TEXT("operation"), TEXT("copy"));
	Request->SetStringField(TEXT("review"), Proposal->GetStringField(TEXT("review")));
	Spec->SetBoolField(TEXT("velocityEnabled"), false);
	TestFalse(TEXT("changed proposal requires another review"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	TestNull(TEXT("rejected edits create no target"), FindPackage(nullptr, *Changed.Target));
	TestFalse(TEXT("rejected edits save nothing"), FPackageName::DoesPackageExist(Changed.Target));
	Spec->SetBoolField(TEXT("velocityEnabled"), true);
	if (!RunStatelessAction(Request, MakeShared<FJsonObject>(), Error)) { AddError(Error); return false; }
	if (!Changed.Record() || !CheckCopiedSystem(*this, Changed.Reload(), true)) { return false; }
	return CheckCopiedSystem(*this, Original.Reload(), false);
}

#endif
