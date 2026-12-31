#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/EngineVersionComparison.h"
#include "Native/DreamFXStateless.h"
#include "UObject/Package.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStatelessDiscoveryTest,
	"DreamFX.Native.Stateless.Discovery",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStatelessDiscoveryTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Request = MakeShared<FJsonObject>();
	const auto Result = MakeShared<FJsonObject>();
	FString Error;
	Request->SetStringField(TEXT("operation"), TEXT("schema"));
	if (!TestTrue(TEXT("inspect installed schema"), RunStatelessAction(Request, Result, Error)))
	{
		AddError(Error);
		return false;
	}
	TestFalse(TEXT("no implicit replacement"), Result->GetBoolField(TEXT("canReplace")));
#if !UE_VERSION_OLDER_THAN(5, 8, 0) && UE_VERSION_OLDER_THAN(5, 9, 0)
	TestTrue(TEXT("5.8 has a lightweight emitter"), Result->GetBoolField(TEXT("inspect")));
	const auto Types = Result->GetObjectField(TEXT("types"));
	TestTrue(TEXT("read the spawn shape"), Types->HasField(TEXT("NiagaraStatelessSpawnInfo")));
	TestTrue(TEXT("read the native initializer"), Types->HasField(TEXT("NiagaraStatelessModule_InitializeParticle")));
#endif
	const FString Name = TEXT("NS_Missing_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString Package = TEXT("/Game/DreamFXStateless/") + Name;
	Request->SetStringField(TEXT("operation"), TEXT("inspect"));
	Request->SetStringField(TEXT("asset"), Package + TEXT(".") + Name);
	TestFalse(TEXT("missing asset refused"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	TestFalse(TEXT("error explains missing asset"), Error.IsEmpty());
	TestNull(TEXT("no package allocated"), FindPackage(nullptr, *Package));
	Request->SetStringField(TEXT("operation"), TEXT("replace"));
	TestFalse(TEXT("replacement refused"), RunStatelessAction(Request, MakeShared<FJsonObject>(), Error));
	return true;
}

#endif
