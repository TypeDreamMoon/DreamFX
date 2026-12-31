#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "DreamFXSupportTestPackages.h"
#include "Editor.h"
#include "ScopedTransaction.h"
#include "Generation/DreamFXGenerator.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXScopes.h"
#include "NiagaraEffectType.h"
#include "NiagaraParameterCollection.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/Package.h"
#include "UObject/ReferenceChainSearch.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"
#include "Workspace/DreamFXSourceWatcher.h"
#include "WriteBack/DreamFXReviewedSource.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXSourceScopeEditTest, "DreamFX.Native.SourceScopes.Edit",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXSourceScopeEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	const FString Name = TEXT("NS_Scope_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Root = FDreamFXPaths::GetProjectSourceDirectory();
	const FString Directory = Root / Name;
	const FString File = Directory / (Name + TEXT(".dfs"));
	const FString Shared = Directory / TEXT("Base.dfe");
	const FString Broken = Directory / TEXT("Broken.dfs");
	const FString Package = TEXT("/Game/DreamFXAutomation/") + Name;
	const FString PackageFile = FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
	const FString EffectPackage = Package + TEXT("_Effect");
	const FString EffectFile = FPackageName::LongPackageNameToFilename(EffectPackage, FPackageName::GetAssetPackageExtension());
	const FString Sidecar = FPaths::GetBaseFilename(PackageFile, false) + TEXT(".uptnl");
	const FString Original = FString::Printf(TEXT("System(Name=\"DreamFXAutomation/%s\",Root=\"Game\") {\r\n")
		TEXT("Settings = { EffectType = \"%s\"; }\r\n")
		TEXT("Properties = { float Speed = 150.0; /* keep */ int Count = 5; }\r\n")
		TEXT("Emitter A from \"Base\" { ParticleSpawn = { Particles.SpriteRotation = 0.5; } SpriteRenderer Core { } }\r\n}"), *Name, *EffectPackage);
	const FString Dependency = TEXT("Emitter(Name=\"Base\") { Settings = { SimTarget = CPU; } }");
	IFileManager& Files = IFileManager::Get();
	IPlatformFile& Platform = FPlatformFileManager::Get().GetPlatformFile();
	const bool bExistingRoot = Files.DirectoryExists(*Root);
	if (Files.FileExists(*PackageFile) || Files.FileExists(*EffectFile) || Files.FileExists(*Sidecar) || Files.DirectoryExists(*Directory) || !Files.MakeDirectory(*Directory, true))
	{
		AddError(TEXT("Cannot reserve test directory and package."));
		return false;
	}
	SupportTests::FCreatedPackages Owned(*this, TEXT("/Game/DreamFXAutomation/"));
	TArray<FString> Backups;
	bool bOwnSidecar = false;
	ON_SCOPE_EXIT
	{
		if (bOwnSidecar) { Files.Delete(*Sidecar, false, true, true); }
		for (const FString& Backup : Backups) { Files.Delete(*Backup, false, true, true); }
		for (const FString& Created : { File, Shared, Broken }) { Files.Delete(*Created, false, true, true); }
		Files.DeleteDirectory(*Directory, false, false);
		if (!bExistingRoot) { Files.DeleteDirectory(*Root, false, false); }
		FDreamFXPaths::InvalidateSourceRoots();
	};
	auto Write = [](const FString& Path, const FString& Text)
	{
		const bool bSaved = FFileHelper::SaveStringToFile(Text, *Path, FFileHelper::EEncodingOptions::ForceUTF8);
		if (bSaved) { FSourceWatcher::IgnoreOwnWrite(Path); }
		return bSaved;
	};
	if (!TestTrue(TEXT("test sources"), Write(File, Original) && Write(Shared, Dependency))) { return false; }
	FDreamFXPaths::InvalidateSourceRoots();
	UPackage* EffectOwner = CreatePackage(*EffectPackage);
	UNiagaraEffectType* Effect = NewObject<UNiagaraEffectType>(EffectOwner, FName(*FPackageName::GetShortName(EffectPackage)),
		RF_Public | RF_Standalone);
	FNiagaraSystemScalabilitySettings& Tier = Effect->SystemScalabilitySettings.Settings.AddDefaulted_GetRef();
	Tier.BudgetScaling.bCullByGlobalBudget = true;
	Tier.BudgetScaling.MaxGlobalBudgetUsage = 0.75f;
	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	if (!TestTrue(TEXT("save test effect type"), UPackage::SavePackage(EffectOwner, Effect, *EffectFile, SaveArgs))) { return false; }
	if (!Owned.Record(EffectPackage)) { return false; }
	const FMD5Hash SavedEffect = FMD5Hash::HashFile(*EffectFile);
	FDiagnosticSink Diagnostics;
	if (!GEditor || GEditor->IsTransactionActive() || GUndo) { AddError(TEXT("Cannot isolate source edit history.")); return false; }
	FScopedTransaction Record(FText::FromString(TEXT("DreamFX isolated source edit build")));
	const FGenerateResult Built = FGenerator::GenerateFromFile(File, FGenerateOptions(), Diagnostics);
	Record.Cancel();
	if (!Built.bSucceeded || !Built.System) { AddError(Diagnostics.FormatAll()); return false; }
	if (!TestTrue(TEXT("test effect type referenced"), Built.System->GetEffectType() == Effect)) { return false; }
	if (!Owned.Record(Package)) { return false; }
	const FMD5Hash OriginalAsset = FMD5Hash::HashFile(*PackageFile);
	if (!TestTrue(TEXT("asset on disk"), OriginalAsset.IsValid())) { return false; }

	FString Error;
	FReviewedSource Before;
	if (!Before.Load(File, Error)) { AddError(Error); return false; }
	const FString Scope = TEXT("/user/Speed");
	const auto Request = MakeShared<FJsonObject>();
	Request->SetStringField(TEXT("source"), File);
	Request->SetStringField(TEXT("scope"), Scope);
	auto Reply = MakeShared<FJsonObject>();
	auto Run = [&](const TCHAR* Action, bool bExpected = true)
	{
		Request->SetStringField(TEXT("action"), Action);
		Reply = MakeShared<FJsonObject>();
		const bool bOk = RunSourceScope(Request, Reply, Error);
		FString Backup;
		if (Reply->TryGetStringField(TEXT("backup"), Backup)) { Backups.AddUnique(Backup); }
		if (bOk != bExpected || (!bOk && Error.IsEmpty()))
		{
			AddError(FString(Action) + TEXT(" unexpected result: ") + Error);
			return false;
		}
		return true;
	};
	auto ContinueReview = [&]()
	{
		Request->SetStringField(TEXT("reviewId"), Reply->GetStringField(TEXT("reviewId")));
		Request->SetStringField(TEXT("revision"), Reply->GetStringField(TEXT("revision")));
	};
	UPackage* Target = Built.System->GetOutermost();
	const FIoHash SavedHash = Target->GetSavedHash();
	Target->SetSavedHash(FIoHash::Zero);
	const bool bReadable = Run(TEXT("readScope"));
	Target->SetSavedHash(SavedHash);
	FString Reason;
	if (!bReadable || !TestTrue(TEXT("untrusted baseline is readable but blocked"),
		Reply->TryGetStringField(TEXT("diskBlocked"), Reason) && Reason.Contains(Package))) { return false; }
	const FString Stale = Reply->GetStringField(TEXT("revision"));
	if (!Run(TEXT("readScope")) || !TestTrue(TEXT("restoring trust invalidates stale review"),
		Stale != Reply->GetStringField(TEXT("revision")))) { return false; }
	Request->SetStringField(TEXT("revision"), Reply->GetStringField(TEXT("revision")));
	Request->SetStringField(TEXT("value"), TEXT("320.0"));
	if (!Run(TEXT("previewEdit"))) { return false; }
	ContinueReview();
	const FString FirstId = Request->GetStringField(TEXT("reviewId"));
	TestTrue(TEXT("preview untouched"), Before.IsCurrent());
	Request->SetArrayField(TEXT("selected"), {});
	if (!Run(TEXT("applyEdit"), false)) { return false; }
	Request->SetArrayField(TEXT("selected"), { MakeShared<FJsonValueString>(Scope) });
	Request->SetStringField(TEXT("reviewId"), TEXT("other-session"));
	if (!Run(TEXT("applyEdit"), false)) { return false; }
	Request->SetStringField(TEXT("reviewId"), FirstId);
	{
		// Change the budget only. A content edit invalidates the approval even before the dirty notification.
		ON_SCOPE_EXIT
		{
			Tier.BudgetScaling.MaxGlobalBudgetUsage = 0.75f;
			EffectOwner->SetDirtyFlag(false);
		};
		Tier.BudgetScaling.MaxGlobalBudgetUsage = 0.5f;
		if (!Run(TEXT("applyEdit"), false) || !TestTrue(TEXT("effect content conflict"), Reply->HasField(TEXT("conflict")))) { return false; }
		EffectOwner->SetDirtyFlag(true);
		if (!Run(TEXT("applyEdit"), false) || !TestTrue(TEXT("effect dirty conflict"), Reply->HasField(TEXT("conflict")))) { return false; }
		TestTrue(TEXT("unsaved effect remains dirty"), EffectOwner->IsDirty());
		TestEqual(TEXT("budget retained"), Tier.BudgetScaling.MaxGlobalBudgetUsage, 0.5f);
		TestTrue(TEXT("effect package untouched"), SavedEffect == FMD5Hash::HashFile(*EffectFile));
		TestTrue(TEXT("source unchanged on effect conflict"), Before.IsCurrent());
		Tier.BudgetScaling.MaxGlobalBudgetUsage = 0.75f;
		if (!Run(TEXT("applyEdit"), false) || !TestTrue(TEXT("dirty alone blocks approval"), Reply->HasField(TEXT("conflict")))) { return false; }
	}
	if (!TestTrue(TEXT("alter dependency"), Write(Shared, Dependency + TEXT("// edit")))
		|| !Run(TEXT("applyEdit"), false) || !TestTrue(TEXT("dependency conflict"), Reply->HasField(TEXT("conflict")))
		|| !TestTrue(TEXT("restore dependency"), Write(Shared, Dependency))) { return false; }
	{
		// Use a disposable in-memory instance and its distinct parent. Neither is loaded from disk
		// and a source read must not create either asset on disk.
		const FString OwnerPath = Package + TEXT("_Collection");
		const FString InstancePath = Package + TEXT("_Instance");
		auto* Collection = NewObject<UNiagaraParameterCollection>(CreatePackage(*OwnerPath), TEXT("ScopeCollection"));
		auto* Instance = NewObject<UNiagaraParameterCollectionInstance>(CreatePackage(*InstancePath), TEXT("ScopeInstance"));
		Instance->SetParent(Collection);
		const FNiagaraVariable TestValue(FNiagaraTypeDefinition::GetFloatDef(), TEXT("NPC.Scope.Scale"));
		Instance->GetParameterStore().SetParameterValue(1.0f, TestValue, true);
		const FArrayProperty* Overrides = FindFProperty<FArrayProperty>(Built.System->GetClass(), TEXT("ParameterCollectionOverrides"));
		const auto* Inner = Overrides ? CastField<FObjectPropertyBase>(Overrides->Inner) : nullptr;
		if (!TestNotNull(TEXT("collection overrides"), Inner)) { return false; }
		FScriptArrayHelper Items(Overrides, Overrides->ContainerPtrToValuePtr<void>(Built.System));
		const int32 Added = Items.AddValue();
		ON_SCOPE_EXIT { Items.RemoveValues(Added); };
		Inner->SetObjectPropertyValue(Items.GetRawPtr(Added), Instance);
		if (!Run(TEXT("readScope"))) { return false; }
		auto HasDependency = [&](const FString& Expected)
		{
			return Reply->GetArrayField(TEXT("dependencies")).ContainsByPredicate(
				[&](const TSharedPtr<FJsonValue>& Value) { return Value->AsString() == Expected; });
		};
		TestTrue(TEXT("instance and parent tracked"), HasDependency(OwnerPath) && HasDependency(InstancePath));
		const FString InstanceRevision = Reply->GetStringField(TEXT("revision"));
		Instance->GetParameterStore().SetParameterValue(2.0f, TestValue);
		if (!Run(TEXT("readScope"))) { return false; }
		TestNotEqual(TEXT("instance override changes revision"), Reply->GetStringField(TEXT("revision")), InstanceRevision);
		const FString ParentRevision = Reply->GetStringField(TEXT("revision"));
		Collection->GetDefaultInstance()->GetParameterStore().SetParameterValue(3.0f, TestValue, true);
		if (!Run(TEXT("readScope"))) { return false; }
		TestNotEqual(TEXT("collection defaults change revision"), Reply->GetStringField(TEXT("revision")), ParentRevision);
		TestFalse(TEXT("read did not save dependencies"), FPackageName::DoesPackageExist(OwnerPath) || FPackageName::DoesPackageExist(InstancePath));
	}
	const FString BrokenChild = FString::Printf(TEXT("System(Name=\"Child\", Parent=\"%s\") { Emitter E {"), *Name);
	if (!TestTrue(TEXT("incomplete child"), Write(Broken, BrokenChild))
		|| !Run(TEXT("applyEdit"), false) || !TestTrue(TEXT("incomplete child conflict"), Reply->HasField(TEXT("conflict")))
		|| !Run(TEXT("readScope"))) { return false; }
	const auto& Consumers = Reply->GetArrayField(TEXT("consumers"));
	if (!TestEqual(TEXT("one consumer"), Consumers.Num(), 1)
		|| !TestTrue(TEXT("incomplete consumer remains visible"), FPaths::IsSamePath(Consumers[0]->AsString(), Broken))) { return false; }
	Request->SetStringField(TEXT("revision"), Reply->GetStringField(TEXT("revision")));
	if (!Run(TEXT("previewEdit"), false)) { return false; }
	if (!TestTrue(TEXT("broken header"), Write(Broken, TEXT("System(Name=\"Child\", Parent=")))
		|| !Run(TEXT("readScope")) || !TestTrue(TEXT("unknown parent blocks writes"), Reply->HasField(TEXT("diskBlocked")))) { return false; }
	// An unrelated body error must not freeze all local edits. Even a name containing Parent is safe.
	if (!TestTrue(TEXT("unrelated incomplete source"), Write(Broken, TEXT("System(Name=\"NotAParent\") { Emitter E {")))
		|| !Run(TEXT("readScope")) || !TestFalse(TEXT("unrelated broken body"), Reply->HasField(TEXT("diskBlocked")))) { return false; }
	Request->SetStringField(TEXT("revision"), Reply->GetStringField(TEXT("revision")));
	bOwnSidecar = FFileHelper::SaveStringToFile(TEXT("changed package segment"), *Sidecar,
		FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &Files, FILEWRITE_NoReplaceExisting);
	if (!TestTrue(TEXT("stage a new segment"), bOwnSidecar) || !Run(TEXT("applyEdit"), false)
		|| !TestTrue(TEXT("sidecar conflict"), Reply->HasField(TEXT("conflict")))
		|| !TestTrue(TEXT("remove only the test segment"), Files.Delete(*Sidecar))) { return false; }
	bOwnSidecar = false;
	Target->SetDirtyFlag(true);
	const bool bDirtyRefusal = Run(TEXT("applyEdit"), false);
	TestTrue(TEXT("did not clear unrelated dirty state"), Target->IsDirty());
	Target->SetDirtyFlag(false);
	if (!bDirtyRefusal || !TestTrue(TEXT("protect source"), Platform.SetReadOnly(*File, true))
		|| !Run(TEXT("applyEdit"), false) || !TestTrue(TEXT("unprotect source"), Platform.SetReadOnly(*File, false))) { return false; }
	Request->SetStringField(TEXT("value"), TEXT("310.0"));
	if (!Run(TEXT("applyEdit"), false)) { return false; }
	TestTrue(TEXT("all refusals leave original source"), Before.IsCurrent());
	Request->SetStringField(TEXT("value"), TEXT("320.0"));
	if (!Run(TEXT("applyEdit"))) { return false; }
	const auto Applied = Reply;
	if (!TestEqual(TEXT("single backup"), Backups.Num(), 1)) { return false; }
	TArray<uint8> Bytes;
	TestTrue(TEXT("exact backup"), FFileHelper::LoadFileToArray(Bytes, *Backups[0]) && Bytes == Before.Bytes);
	FReviewedSource After;
	if (!After.Load(File, Error)) { AddError(Error); return false; }
	TestEqual(TEXT("only selected literal"), After.Text, Original.Replace(TEXT("150.0"), TEXT("320.0")));
	TestTrue(TEXT("own change ignored"), FSourceWatcher::IsOwnWrite(File));
	if (!Run(TEXT("applyEdit"), false)) { return false; }
	TestTrue(TEXT("no replay"), After.IsCurrent());
	Reply = Applied;
	ContinueReview();
	Request->RemoveField(TEXT("value"));
	if (!Run(TEXT("undoEdit"))) { return false; }
	TestTrue(TEXT("undo exact bytes"), Before.IsCurrent());
	ContinueReview();
	if (!Run(TEXT("redoEdit"))) { return false; }
	TestTrue(TEXT("redo exact bytes"), After.IsCurrent());
	ContinueReview();
	if (!TestTrue(TEXT("external change"), Write(File, After.Text + TEXT("// edit"))) || !Run(TEXT("undoEdit"), false))
	{
		return false;
	}
	FString External;
	TestTrue(TEXT("manual work preserved"), FFileHelper::LoadFileToString(External, *File) && External == After.Text + TEXT("// edit"));
	TestTrue(TEXT("no asset save"), OriginalAsset == FMD5Hash::HashFile(*PackageFile));
	TestFalse(TEXT("no asset mutation"), Target->IsDirty());
	// Destroy the consumer before the type. An older editor can restore the
	// standalone flag on the type while its consumer is finishing destruction.
	if (!Owned.Unload({Package})) { return false; }
	TWeakObjectPtr<UNiagaraEffectType> Pending(FindObject<UNiagaraEffectType>(nullptr,
		*(EffectPackage + TEXT(".") + FPackageName::GetShortName(EffectPackage))));
	if (Pending.IsValid() && !Owned.Unload({EffectPackage}))
	{
		if (Pending.IsValid())
		{
			FReferenceChainSearch Held(Pending.Get(), EReferenceChainSearchMode::Shortest | EReferenceChainSearchMode::PrintResults);
		}
		return false;
	}
	return Owned.Unchanged(EffectPackage);
}
#endif
