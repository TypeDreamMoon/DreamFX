#include "Misc/AutomationTest.h"
#include "Native/DreamFXChannel.h"
#include "Native/DreamFXChannelInternal.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "AssetRegistry/AssetRegistryModule.h"
#include "DynamicRHI.h"
#include "Misc/App.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "UObject/Linker.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "NiagaraScript.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::ChannelTests
{
	static TSharedRef<FJsonObject> Declaration(const FString& Package)
	{
		auto Request = MakeShared<FJsonObject>();
		Request->SetStringField(TEXT("action"), TEXT("channelPreview"));
		Request->SetStringField(TEXT("target"), Package);
		Request->SetStringField(TEXT("channelType"), TEXT("Global"));
		TArray<TSharedPtr<FJsonValue>> Fields;
		auto Add = [&](const TCHAR* Name, const TCHAR* Type)
		{
			auto Field = MakeShared<FJsonObject>();
			Field->SetStringField(TEXT("name"), Name);
			Field->SetStringField(TEXT("type"), Type);
			Fields.Add(MakeShared<FJsonValueObject>(Field));
		};
		Add(TEXT("HitId"), TEXT("int"));
		Add(TEXT("Strength"), TEXT("float"));
		Add(TEXT("Active"), TEXT("bool"));
		Add(TEXT("Origin"), TEXT("position"));
		Add(TEXT("Velocity"), TEXT("vector"));
		Request->SetArrayField(TEXT("fields"), MoveTemp(Fields));
		return Request;
	}

#if DREAMFX_CHANNEL_API_AVAILABLE
	struct FFixture
	{
		const FString Package = TEXT("/Game/DreamFXTests/NDC_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString Filename = FPackageName::LongPackageNameToFilename(Package, FPackageName::GetAssetPackageExtension());
		TSharedRef<FJsonObject> Request = Declaration(Package);
		FMD5Hash SavedHash;
		TWeakObjectPtr<UNiagaraDataChannelAsset> SavedAsset;

		bool CreateAsset(FString& Error)
		{
			auto Plan = MakeShared<FJsonObject>();
			if (!RunChannelAction(Request, Plan, Error)) { return false; }
			Request->SetStringField(TEXT("action"), TEXT("channelCreate"));
			Request->SetStringField(TEXT("previewId"), Plan->GetStringField(TEXT("previewId")));
			auto Result = MakeShared<FJsonObject>();
			if (!RunChannelAction(Request, Result, Error)) { return false; }
			SavedAsset = Find();
			SavedHash = FMD5Hash::HashFile(*Filename);
			if (!SavedHash.IsValid() || !Result->GetBoolField(TEXT("saved")) || !Result->GetBoolField(TEXT("reloaded")))
			{
				Error = TEXT("No verified disk package.");
				return false;
			}
			return true;
		}

		UNiagaraDataChannelAsset* Find() const
		{
			const FString Path = Package + TEXT(".") + FPackageName::GetShortName(Package);
			return FindObject<UNiagaraDataChannelAsset>(nullptr, *Path);
		}

		bool RemoveOwnFile(FAutomationTestBase& Test) const
		{
			auto* Asset = Find();
			auto Unchanged = [&]()
			{
				return Asset && SavedAsset.Get() == Asset && Asset->GetOutermost()->GetName() == Package
					&& !Asset->GetOutermost()->IsDirty() && SavedHash.IsValid() && SavedHash == FMD5Hash::HashFile(*Filename);
			};
			if (!Unchanged())
			{
				Test.AddError(TEXT("Channel fixture retained. Ownership, clean state or file digest changed for ") + Package);
				return false;
			}
			ResetLoaders(Asset->GetOutermost());
			if (!Unchanged())
			{
				Test.AddError(TEXT("Fixture changed while releasing the loader. Retained ") + Package);
				return false;
			}
			if (!IFileManager::Get().Delete(*Filename, true, false, true))
			{
				const uint32 Code = FPlatformMisc::GetLastError();
				Test.AddError(FString::Printf(TEXT("Cannot remove unchanged fixture %s (platform error %u)."), *Package, Code));
				return false;
			}
			FAssetRegistryModule::AssetDeleted(Asset);
			Asset->ClearFlags(RF_Standalone | RF_Public);
			Asset->SetFlags(RF_Transient);
			if (Asset->Get()) { Asset->Get()->SetFlags(RF_Transient); }
			return true;
		}
	};
#endif
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXChannelSchemaTest,
	"DreamFX.Native.Channel.SchemaAndPreview",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXChannelSchemaTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const FString Path = TEXT("/Game/DreamFXTests/NDC_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	auto Request = MakeShared<FJsonObject>();
	auto Result = MakeShared<FJsonObject>();
	FString Error;
	Request->SetStringField(TEXT("action"), TEXT("channelSchema"));
	if (!RunChannelAction(Request, Result, Error)) { AddError(Error); return false; }
#if DREAMFX_CHANNEL_API_AVAILABLE
	TestTrue(TEXT("Header support"), Result->GetBoolField(TEXT("available")));
	TestTrue(TEXT("Writable native properties"), Result->GetBoolField(TEXT("writableLayout")));
	TestEqual(TEXT("Supported types"), Result->GetArrayField(TEXT("types")).Num(), 5);
	Request->SetStringField(TEXT("action"), TEXT("channelRead"));
	Request->SetStringField(TEXT("asset"), Path);
	TestFalse(TEXT("Missing channel rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("Missing path identified"), Error.Contains(Path));

	Request = ChannelTests::Declaration(Path);
	Request->SetBoolField(TEXT("keepPreviousFrameData"), false);
	TestFalse(TEXT("Unsupported transfer setting rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("Names the ignored property"), Error.Contains(TEXT("keepPreviousFrameData")));
	Request->RemoveField(TEXT("keepPreviousFrameData"));
	const auto& Fields = Request->GetArrayField(TEXT("fields"));
	Fields[1]->AsObject()->SetStringField(TEXT("name"), TEXT("hitid"));
	TestFalse(TEXT("FName collision rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Fields[1]->AsObject()->SetStringField(TEXT("name"), TEXT("Strength"));
	Fields[1]->AsObject()->SetStringField(TEXT("type"), TEXT("texture"));
	TestFalse(TEXT("Unsupported layout rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Fields[1]->AsObject()->SetStringField(TEXT("type"), TEXT("float"));
	Request->SetStringField(TEXT("target"), TEXT("/Engine/DoNotWrite"));
	TestFalse(TEXT("Foreign mount rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Request->SetStringField(TEXT("target"), Path);
	Result = MakeShared<FJsonObject>();
	if (!RunChannelAction(Request, Result, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("Preview is read only"), Result->GetBoolField(TEXT("saved")));
	const FString PreviewId = Result->GetStringField(TEXT("previewId"));
	Fields[1]->AsObject()->SetStringField(TEXT("type"), TEXT("int"));
	Result = MakeShared<FJsonObject>();
	if (!RunChannelAction(Request, Result, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("Type affects preview"), Result->GetStringField(TEXT("previewId")) != PreviewId);
#else
	TestFalse(TEXT("Unsupported engine reported"), Result->GetBoolField(TEXT("available")));
	TestFalse(TEXT("Unsupported write refused"), RunChannelAction(ChannelTests::Declaration(Path), MakeShared<FJsonObject>(), Error));
	TestFalse(TEXT("Reason supplied"), Error.IsEmpty());
#endif
	TestNull(TEXT("No package created"), FindPackage(nullptr, *Path));
	TestFalse(TEXT("No file created"), FPackageName::DoesPackageExist(Path));
	return true;
}

#if DREAMFX_CHANNEL_API_AVAILABLE
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXChannelCreateTest,
	"DreamFX.Native.Channel.CreateReload",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXChannelCreateTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	ChannelTests::FFixture Fixture;
	auto Plan = MakeShared<FJsonObject>();
	FString Error;
	if (!RunChannelAction(Fixture.Request, Plan, Error)) { AddError(Error); return false; }
	Fixture.Request->SetStringField(TEXT("action"), TEXT("channelCreate"));
	TestFalse(TEXT("Unreviewed creation fails"), RunChannelAction(Fixture.Request, MakeShared<FJsonObject>(), Error));
	Fixture.Request->SetStringField(TEXT("previewId"), Plan->GetStringField(TEXT("previewId")));
	Fixture.Request->GetArrayField(TEXT("fields"))[0]->AsObject()->SetStringField(TEXT("name"), TEXT("Renamed"));
	TestFalse(TEXT("Changed declaration rejected"), RunChannelAction(Fixture.Request, MakeShared<FJsonObject>(), Error));
	TestNull(TEXT("Rejected creation left no package"), FindPackage(nullptr, *Fixture.Package));
	Fixture.Request = ChannelTests::Declaration(Fixture.Package);
	if (!Fixture.CreateAsset(Error)) { AddError(Error); return false; }
	ON_SCOPE_EXIT { TestTrue(TEXT("Remove only the unchanged test package"), Fixture.RemoveOwnFile(*this)); };
	auto* Asset = Fixture.Find();
	if (!Asset || !Asset->Get()) { AddError(TEXT("No owned native channel.")); return false; }
	const auto* Native = Asset->Get();
	TestTrue(TEXT("Global channel"), Native->GetClass() == UNiagaraDataChannel_Global::StaticClass());
	if (!TestEqual(TEXT("All native fields"), Native->GetVariables().Num(), 5)) { return false; }
	TestTrue(TEXT("Integer type"), Native->GetVariables()[0].GetType() == FNiagaraTypeDefinition::GetIntDef());
	TestTrue(TEXT("Game float uses double"), Native->GetVariables()[1].GetType() == FNiagaraTypeHelper::GetDoubleDef());
	TestTrue(TEXT("Position distinct from vector"), Native->GetVariables()[3].GetType() == FNiagaraTypeDefinition::GetPositionDef()
		&& Native->GetVariables()[4].GetType() == FNiagaraTypeHelper::GetVectorDef());
	TestFalse(TEXT("Repeating the request never replaces"), RunChannelAction(Fixture.Request, MakeShared<FJsonObject>(), Error));

	auto Read = MakeShared<FJsonObject>();
	Read->SetStringField(TEXT("action"), TEXT("channelRead"));
	Read->SetStringField(TEXT("asset"), Fixture.Package);
	auto Facts = MakeShared<FJsonObject>();
	if (!RunChannelAction(Read, Facts, Error)) { AddError(Error); return false; }
	TestTrue(TEXT("Known schema with no gaps"), Facts->GetArrayField(TEXT("gaps")).IsEmpty());
	TestEqual(TEXT("Version agrees"), Facts->GetStringField(TEXT("channelVersion")), Native->GetVersion().ToString());
	TestFalse(TEXT("Read leaves package clean"), Asset->GetOutermost()->IsDirty());
	TestTrue(TEXT("Read and conflict leave disk unchanged"), Fixture.SavedHash == FMD5Hash::HashFile(*Fixture.Filename));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXChannelProbeTest,
	"DreamFX.Native.Channel.TypedPayload",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXChannelProbeTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	ChannelTests::FFixture Fixture;
	FString Error;
	auto Request = ChannelTests::Declaration(Fixture.Package);
	Request->RemoveField(TEXT("target"));
	Request->SetStringField(TEXT("action"), TEXT("channelProbe"));
	Request->SetStringField(TEXT("asset"), Fixture.Package);
	auto Payload = MakeShared<FJsonObject>();
	Payload->SetNumberField(TEXT("HitId"), -17);
	Payload->SetNumberField(TEXT("Strength"), 2.625);
	Payload->SetBoolField(TEXT("Active"), true);
	auto SetTriple = [&](const TCHAR* Name, double X, double Y, double Z)
	{
		TArray<TSharedPtr<FJsonValue>> Triple;
		for (double Value : {X, Y, Z}) { Triple.Add(MakeShared<FJsonValueNumber>(Value)); }
		Payload->SetArrayField(Name, MoveTemp(Triple));
	};
	SetTriple(TEXT("Origin"), 50000000.125, -100.5, 7.75);
	SetTriple(TEXT("Velocity"), -1.5, 2.5, 3.5);
	Request->SetObjectField(TEXT("payload"), Payload);
	TestFalse(TEXT("Missing asset blocks consumer"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	if (!Fixture.CreateAsset(Error)) { AddError(Error); return false; }
	ON_SCOPE_EXIT { TestTrue(TEXT("Delete only the unchanged probe fixture"), Fixture.RemoveOwnFile(*this)); };
	Request->SetStringField(TEXT("expectedVersion"), TEXT("old-version"));
	TestFalse(TEXT("Stale dependency rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("Version conflict diagnosed"), Error.Contains(TEXT("version")));
	const auto* Asset = Fixture.Find();
	if (!Asset || !Asset->Get()) { AddError(TEXT("No native channel.")); return false; }
	Request->SetStringField(TEXT("expectedVersion"), Asset->Get()->GetVersion().ToString());
	const auto& Fields = Request->GetArrayField(TEXT("fields"));
	Fields[0]->AsObject()->SetStringField(TEXT("name"), TEXT("NewId"));
	TestFalse(TEXT("Consumer with renamed field rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("Both names identified"), Error.Contains(TEXT("HitId")) && Error.Contains(TEXT("NewId")));
	Fields[0]->AsObject()->SetStringField(TEXT("name"), TEXT("HitId"));
	Fields[3]->AsObject()->SetStringField(TEXT("type"), TEXT("vector"));
	TestFalse(TEXT("Position is not a vector"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	TestTrue(TEXT("Changed type identified"), Error.Contains(TEXT("Origin")));
	Fields[3]->AsObject()->SetStringField(TEXT("type"), TEXT("position"));
	Payload->SetStringField(TEXT("HitId"), TEXT("17"));
	TestFalse(TEXT("String coercion rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Payload->SetNumberField(TEXT("HitId"), 17.5);
	TestFalse(TEXT("Fractional integer rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Payload->SetNumberField(TEXT("HitId"), -17);
	Payload->SetBoolField(TEXT("Extra"), true);
	TestFalse(TEXT("Unknown value rejected"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Payload->RemoveField(TEXT("Extra"));
	for (int32 Pass = 0; Pass < 2; ++Pass)
	{
		Payload->SetNumberField(TEXT("HitId"), -17 + Pass);
		auto Result = MakeShared<FJsonObject>();
		if (!RunChannelAction(Request, Result, Error)) { AddError(Error); return false; }
		TestEqual(TEXT("Exactly one record"), Result->GetNumberField(TEXT("records")), 1.0);
		const auto& Received = Result->GetObjectField(TEXT("received"));
		if (!TestTrue(TEXT("Returned reader values"), Received.IsValid())) { return false; }
		TestEqual(TEXT("Current record"), Received->GetNumberField(TEXT("HitId")), -17.0 + Pass);
		TestEqual(TEXT("Native scalar"), Received->GetNumberField(TEXT("Strength")), 2.625);
		TestTrue(TEXT("Boolean flag"), Received->GetBoolField(TEXT("Active")));
		const auto& Origin = Received->GetArrayField(TEXT("Origin"));
		const auto& Velocity = Received->GetArrayField(TEXT("Velocity"));
		if (!TestTrue(TEXT("Complete triples"), Origin.Num() == 3 && Velocity.Num() == 3)) { return false; }
		TestEqual(TEXT("Large-world precision"), Origin[0]->AsNumber(), 50000000.125);
		TestEqual(TEXT("Distinct velocity"), Velocity[2]->AsNumber(), 3.5);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXChannelPairTest,
	"DreamFX.Native.Channel.PersistentPair",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXChannelParticleTest,
	"DreamFX.Native.Channel.ParticleCPU",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

static bool RunChannelPairChecks(FAutomationTestBase& Test, bool bExecute)
{
	using namespace UE::DreamFX::Editor;
	ChannelTests::FFixture Fixture;
	const FString Writer = Fixture.Package + TEXT("_Writer");
	const FString Reader = Fixture.Package + TEXT("_Reader");
	auto Request = ChannelTests::Declaration(Fixture.Package);
	Request->RemoveField(TEXT("target"));
	Request->SetStringField(TEXT("asset"), Fixture.Package);
	Request->SetStringField(TEXT("writerTarget"), Writer);
	Request->SetStringField(TEXT("readerTarget"), Reader);
	Request->SetStringField(TEXT("action"), TEXT("channelPairPreview"));
	auto Payload = MakeShared<FJsonObject>();
	Payload->SetNumberField(TEXT("HitId"), 37);
	Payload->SetNumberField(TEXT("Strength"), 2.625);
	Payload->SetBoolField(TEXT("Active"), true);
	for (const TCHAR* Name : {TEXT("Origin"), TEXT("Velocity")})
	{
		const double Sign = FString(Name) == TEXT("Origin") ? 1.0 : -1.0;
		TArray<TSharedPtr<FJsonValue>> Triple;
		for (double V : {1.0, 2.5, 3.75}) { Triple.Add(MakeShared<FJsonValueNumber>(Sign * V)); }
		Payload->SetArrayField(Name, MoveTemp(Triple));
	}
	Request->SetObjectField(TEXT("payload"), Payload);
	FString Error;
	auto Reject = [&](const TCHAR* Label)
	{
		Test.TestFalse(Label, RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
		Test.TestFalse(TEXT("Provides a reason"), Error.IsEmpty());
		Test.TestFalse(TEXT("Writer not saved"), FPackageName::DoesPackageExist(Writer));
		Test.TestFalse(TEXT("Reader not saved"), FPackageName::DoesPackageExist(Reader));
	};
	Reject(TEXT("Missing channel blocks the pair"));
	if (!Fixture.CreateAsset(Error)) { Test.AddError(Error); return false; }
	ON_SCOPE_EXIT { Test.TestTrue(TEXT("Channel stays unchanged"), Fixture.RemoveOwnFile(Test)); };

	auto* SavedChannel = Fixture.Find();
	if (!Test.TestNotNull(TEXT("published channel remains loaded"), SavedChannel)) { return false; }
	UPackage* ChannelPackage = SavedChannel->GetOutermost();
	const FIoHash Saved = ChannelPackage->GetSavedHash();
	Test.TestFalse(TEXT("the staged save recorded its revision"), Saved.IsZero());
	ChannelPackage->SetSavedHash(FIoHash::Zero);
	Reject(TEXT("cannot preview a pair against a stale loaded channel"));
	Test.TestTrue(TEXT("channel conflict identifies the dependency"), Error.Contains(Fixture.Package));
	ChannelPackage->SetSavedHash(Saved);
	Request->SetStringField(TEXT("readerTarget"), Writer);
	Reject(TEXT("Identical targets rejected"));
	Request->SetStringField(TEXT("readerTarget"), Fixture.Package);
	Reject(TEXT("Cannot use channel as reader target"));
	Request->SetStringField(TEXT("readerTarget"), TEXT("/Engine/ReadOnly"));
	Reject(TEXT("Invalid second target detected before building first"));
	Request->SetStringField(TEXT("readerTarget"), Reader);
	const auto& Fields = Request->GetArrayField(TEXT("fields"));
	Fields[0]->AsObject()->SetStringField(TEXT("name"), TEXT("Renamed"));
	Reject(TEXT("Missing declared field"));
	Fields[0]->AsObject()->SetStringField(TEXT("name"), TEXT("HitId"));
	Fields[3]->AsObject()->SetStringField(TEXT("type"), TEXT("vector"));
	Reject(TEXT("Position cannot silently become a vector"));
	Fields[3]->AsObject()->SetStringField(TEXT("type"), TEXT("position"));
	auto Preview = MakeShared<FJsonObject>();
	if (!RunChannelAction(Request, Preview, Error)) { Test.AddError(Error); return false; }
	Test.TestNull(TEXT("No preview writer package"), FindPackage(nullptr, *Writer));
	Test.TestNull(TEXT("No preview reader package"), FindPackage(nullptr, *Reader));
	Request->SetStringField(TEXT("action"), TEXT("channelPairCreate"));
	Request->SetStringField(TEXT("previewId"), Preview->GetStringField(TEXT("previewId")));
	Payload->SetNumberField(TEXT("HitId"), 38);
	Reject(TEXT("Stale payload approval refused"));
	Payload->SetNumberField(TEXT("HitId"), 37);
	auto Created = MakeShared<FJsonObject>();
	if (!RunChannelAction(Request, Created, Error)) { Test.AddError(Error); return false; }
	const auto& Records = Created->GetArrayField(TEXT("packages"));
	if (!Test.TestEqual(TEXT("Two package records"), Records.Num(), 2)) { return false; }
	TMap<FString, FMD5Hash> Hashes;
	for (const auto& Record : Records)
	{
		const auto& Entry = Record->AsObject();
		const FString Package = Entry->GetStringField(TEXT("target"));
		if (!Test.TestTrue(TEXT("Expected consumer saved and reloaded"), (Package == Writer || Package == Reader)
			&& Entry->GetBoolField(TEXT("saved")) && Entry->GetBoolField(TEXT("reloaded")))) { return false; }
		FString File;
		if (!Test.TestTrue(TEXT("Consumer on disk"), FPackageName::DoesPackageExist(Package, &File))) { return false; }
		Hashes.Add(Package, FMD5Hash::HashFile(*File));
	}
	if (!Test.TestEqual(TEXT("Distinct files"), Hashes.Num(), 2)) { return false; }
	ON_SCOPE_EXIT
	{
		for (const auto& Entry : Hashes)
		{
			const FString Path = Entry.Key + TEXT(".") + FPackageName::GetShortName(Entry.Key);
			auto* Script = FindObject<UNiagaraScript>(nullptr, *Path);
			FString File;
			if (!Script || Script->GetOutermost()->IsDirty() || !Entry.Value.IsValid()
				|| !FPackageName::DoesPackageExist(Entry.Key, &File) || Entry.Value != FMD5Hash::HashFile(*File))
			{
				Test.AddError(TEXT("Changed consumer retained: ") + Path);
				continue;
			}
			if (Test.TestTrue(TEXT("Delete only unchanged consumer"), IFileManager::Get().Delete(*File, true, false, true)))
			{
				FAssetRegistryModule::AssetDeleted(Script);
				Script->ClearFlags(RF_Standalone | RF_Public);
				Script->SetFlags(RF_Transient);
			}
		}
	};
	Test.TestFalse(TEXT("Duplicate creation blocked"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Request->SetStringField(TEXT("writerTarget"), Writer + TEXT("_Extra"));
	Test.TestFalse(TEXT("Occupied second target blocks first"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Test.TestNull(TEXT("Extra writer not allocated"), FindPackage(nullptr, *(Writer + TEXT("_Extra"))));
	Request->SetStringField(TEXT("writerTarget"), Writer);
	Request->SetStringField(TEXT("action"), TEXT("channelPairVerify"));
	Fields[1]->AsObject()->SetStringField(TEXT("name"), TEXT("Changed"));
	Test.TestFalse(TEXT("Incompatible dependency fails verification"), RunChannelAction(Request, MakeShared<FJsonObject>(), Error));
	Fields[1]->AsObject()->SetStringField(TEXT("name"), TEXT("Strength"));
	Request->SetBoolField(TEXT("execute"), bExecute);
	auto Verified = MakeShared<FJsonObject>();
	if (!RunChannelAction(Request, Verified, Error)) { Test.AddError(Error); return false; }
	Test.TestEqual(TEXT("Review fingerprint agrees"), Verified->GetStringField(TEXT("previewId")), Preview->GetStringField(TEXT("previewId")));
	Test.TestTrue(TEXT("Verified both persisted module graphs"), Verified->GetBoolField(TEXT("graphsVerified")));
	if (!bExecute)
	{
		Test.TestFalse(TEXT("Graph-only check does not claim execution"), Verified->GetBoolField(TEXT("executed")));
		Test.TestFalse(TEXT("No particle readback on graph-only check"), Verified->HasField(TEXT("received")));
		if (!FApp::CanEverRender() || GUsingNullRHI || !GDynamicRHI)
		{
			Request->RemoveField(TEXT("execute"));
			auto Refused = MakeShared<FJsonObject>();
			Test.TestFalse(TEXT("Execution is strict by default"), RunChannelAction(Request, Refused, Error));
			Test.TestTrue(TEXT("Rendering requirement diagnosed"), Error.Contains(TEXT("rendering RHI")));
			Test.TestTrue(TEXT("Graph validation was retained"), Refused->GetBoolField(TEXT("graphsVerified")));
			Test.TestFalse(TEXT("Unavailable execution is not success"), Refused->GetBoolField(TEXT("executed")));
		}
		return true;
	}
	Test.TestTrue(TEXT("Ran reloaded CPU modules"), Verified->GetBoolField(TEXT("executed")));
	Test.TestEqual(TEXT("Particle execution path"), Verified->GetStringField(TEXT("transport")), FString(TEXT("particleCPU")));
	Test.TestEqual(TEXT("Writer published exactly one record"), Verified->GetNumberField(TEXT("records")), 1.0);
	const auto& Actual = Verified->GetObjectField(TEXT("received"));
	if (!Test.TestTrue(TEXT("Reader particle attributes returned"), Actual.IsValid())) { return false; }
	Test.TestEqual(TEXT("Reader integer"), Actual->GetNumberField(TEXT("HitId")), 37.0);
	Test.TestEqual(TEXT("Reader scalar"), Actual->GetNumberField(TEXT("Strength")), 2.625);
	Test.TestTrue(TEXT("Reader Boolean"), Actual->GetBoolField(TEXT("Active")));
	const auto& Position = Actual->GetArrayField(TEXT("Origin"));
	const auto& Velocity = Actual->GetArrayField(TEXT("Velocity"));
	if (!Test.TestTrue(TEXT("Reader triples"), Position.Num() == 3 && Velocity.Num() == 3)) { return false; }
	Test.TestEqual(TEXT("Reader position"), Position[1]->AsNumber(), 2.5);
	Test.TestEqual(TEXT("Reader vector"), Velocity[1]->AsNumber(), -2.5);
	return true;
}

bool FDreamFXChannelPairTest::RunTest(const FString& Parameters)
{
	return RunChannelPairChecks(*this, false);
}

bool FDreamFXChannelParticleTest::RunTest(const FString& Parameters)
{
	return RunChannelPairChecks(*this, true);
}
#endif
#endif
