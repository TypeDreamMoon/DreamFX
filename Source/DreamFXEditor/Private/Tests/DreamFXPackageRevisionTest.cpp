#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Curves/CurveFloat.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Native/DreamFXPackageRevision.h"
#include "Serialization/MemoryReader.h"
#include "UObject/Package.h"
#include "UObject/PackageFileSummary.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXPackageRevisionTest, "DreamFX.Native.PackageRevision.Checkout",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXPackageRevisionTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Name = TEXT("Curve_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Path = TEXT("/Game/DreamFXAutomation/") + Name;
	const FString File = FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension());
	const FString Sidecar = FPaths::GetBaseFilename(File, false) + TEXT(".upayload");
	IFileManager& Files = IFileManager::Get();
	if (FindPackage(nullptr, *Path) || FPackageName::DoesPackageExist(Path) || Files.FileExists(*File)
		|| Files.FileExists(*Sidecar)) { AddError(TEXT("Fixture path already occupied.")); return false; }

	UPackage* Package = CreatePackage(*Path);
	TStrongObjectPtr<UCurveFloat> Curve(NewObject<UCurveFloat>(Package, FName(*Name), RF_Public | RF_Standalone));
	TArray<uint8> Older, Current, Corrupt;
	const TArray<uint8> Payload{1, 2, 3};
	bool bOwnSidecar = false;
	auto Matches = [](const FString& Filename, const TArray<uint8>& Bytes)
	{
		TArray<uint8> Data;
		return !Bytes.IsEmpty() && FFileHelper::LoadFileToArray(Data, *Filename) && Data == Bytes;
	};
	ON_SCOPE_EXIT
	{
		Curve->ClearFlags(RF_Public | RF_Standalone);
		Package->SetDirtyFlag(false);
		if (bOwnSidecar) { TestTrue(TEXT("remove owned sidecar"), Matches(Sidecar, Payload) && Files.Delete(*Sidecar)); }
		if (Files.FileExists(*File))
		{
			TestTrue(TEXT("remove only fixture bytes"), (Matches(File, Older) || Matches(File, Current) || Matches(File, Corrupt))
				&& Files.Delete(*File));
		}
	};
	FString Error;
	TestFalse(TEXT("no saved revision yet"), HasCurrentSavedPackage(Package, Error));
	TestTrue(TEXT("explain missing baseline"), Error.Contains(Path));
	auto Save = [&](bool bEvent, TArray<uint8>& Bytes)
	{
		Curve->bIsEventCurve = bEvent;
		Package->MarkPackageDirty();
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		Args.bSlowTask = false;
		return UPackage::SavePackage(Package, Curve.Get(), *File, Args) && FFileHelper::LoadFileToArray(Bytes, *File);
	};
	if (!TestTrue(TEXT("two genuine saves of the same package"), Save(false, Older) && Save(true, Current)
		&& Older != Current && !Current.IsEmpty())) { return false; }
	const FIoHash Baseline = Package->GetSavedHash();
	auto Replace = [&](const TArray<uint8>& Before, const TArray<uint8>& After)
	{
		return TestTrue(TEXT("swap only the test file"), Matches(File, Before) && FFileHelper::SaveArrayToFile(After, *File));
	};
	// The first read of a saved package happens *after* a different revision lands.
	if (!Replace(Current, Older)) { return false; }
	TestFalse(TEXT("first read cannot legitimize an external checkout"), HasCurrentSavedPackage(Package, Error));
	TestTrue(TEXT("checkout diagnostic identifies the package"), Error.Contains(Path) && Error.Contains(TEXT("revision")));
	TestTrue(TEXT("preserve loaded and checked-out versions"), Package->GetSavedHash() == Baseline
		&& Curve->bIsEventCurve && !Package->IsDirty() && Matches(File, Older));
	if (!Replace(Older, Current) || !HasCurrentSavedPackage(Package, Error)) { AddError(Error); return false; }
	Package->SetDirtyFlag(true);
	TestTrue(TEXT("pending edits may still match their saved baseline"), HasCurrentSavedPackage(Package, Error) && Package->IsDirty());
	Package->SetDirtyFlag(false);
	const FPackagePath LoadedPath = Package->GetLoadedPath();
	Package->SetLoadedPath(FPackagePath::FromLocalPath(File + TEXT(".other.uasset")));
	TestFalse(TEXT("loaded path mismatch"), HasCurrentSavedPackage(Package, Error));
	Package->SetLoadedPath(LoadedPath);

	Corrupt = Current;
	FMemoryReader Reader(Current);
	FPackageFileSummary Summary;
	Reader << Summary;
	if (!TestTrue(TEXT("saved export offset"), !Reader.IsError() && Current.IsValidIndex(Summary.TotalHeaderSize)))
	{
		return false;
	}
	Corrupt[Summary.TotalHeaderSize] ^= 1;
	if (!Replace(Current, Corrupt)) { return false; }
	TestFalse(TEXT("same header cannot hide a modified export"), HasCurrentSavedPackage(Package, Error));
	if (!Replace(Corrupt, Current)) { return false; }
	bOwnSidecar = FFileHelper::SaveArrayToFile(Payload, *Sidecar, &Files, FILEWRITE_NoReplaceExisting);
	if (!TestTrue(TEXT("inject unbound sidecar"), bOwnSidecar)) { return false; }
	TestFalse(TEXT("sidecar has no loaded baseline"), HasCurrentSavedPackage(Package, Error));
	TestTrue(TEXT("name the sidecar"), Error.Contains(TEXT(".upayload")));
	if (!TestTrue(TEXT("restore fixture"), Matches(Sidecar, Payload) && Files.Delete(*Sidecar))) { return false; }
	bOwnSidecar = false;
	if (!HasCurrentSavedPackage(Package, Error)) { AddError(Error); return false; }
	return true;
}

#endif
