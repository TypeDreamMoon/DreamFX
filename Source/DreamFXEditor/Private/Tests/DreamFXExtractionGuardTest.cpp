#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "NiagaraEffectType.h"
#include "NiagaraScript.h"
#include "Schema/DreamFXModuleLibrary.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXExtractionOwnershipTest,
	"DreamFX.Native.Graphs.ExtractionOwnership",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXExtractionOwnershipTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	FModuleLibrary Library;
	const FString Directory = TEXT("/Game/DreamFXAutomation");
	TStrongObjectPtr<UNiagaraScript> Embedded(NewObject<UNiagaraScript>());
	for (const bool bScript : { false, true })
	{
		const FString Name = TEXT("ExtractionGuard_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString LongName = Directory / Name;
		const FString File = FPackageName::LongPackageNameToFilename(LongName, FPackageName::GetAssetPackageExtension());
		if (FindPackage(nullptr, *LongName) || IFileManager::Get().FileExists(*File)) { AddError(TEXT("Fixture collision.")); return false; }
		UPackage* Package = CreatePackage(*LongName);
		UClass* Class = bScript ? UNiagaraScript::StaticClass() : UNiagaraEffectType::StaticClass();
		TStrongObjectPtr<UObject> Owner(NewObject<UObject>(Package, Class, FName(*Name), RF_Public));
		Package->SetDirtyFlag(bScript);
		FString Error;
		TestNull(TEXT("a memory-only package cannot be reused or replaced"),
			Library.MaterializeEmbeddedScript(Embedded.Get(), Directory, Name, Error));
		TestTrue(TEXT("occupied package is identified"), Error.Contains(LongName));
		TestTrue(TEXT("original object retained"), FindObject<UObject>(Package, *Name) == Owner.Get());
		TestEqual(TEXT("original dirty bit retained"), Package->IsDirty(), bScript);
		TestFalse(TEXT("no disk side effect"), IFileManager::Get().FileExists(*File));
		Package->SetDirtyFlag(false);
		Owner->ClearFlags(RF_Public);
	}
	return true;
}
#endif
