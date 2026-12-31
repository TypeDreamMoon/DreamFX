#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/EngineVersionComparison.h"
#include "Native/DreamFXStateless.h"
#include "Native/DreamFXStatelessCreate.h"
#include "Misc/PackageName.h"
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
	TestTrue(TEXT("default template has the required order"), Result->GetBoolField(TEXT("recognizedTemplate")));
	const auto& Modules = Result->GetArrayField(TEXT("defaultTemplateModules"));
	TestTrue(TEXT("template exposes at least the initializer, velocity and solver"), Modules.Num() >= 3);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXStatelessValidationTest,
	"DreamFX.Native.Stateless.Validation",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXStatelessValidationTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	const auto Request = MakeShared<FJsonObject>();
	const auto Schema = MakeShared<FJsonObject>();
	FString Error;
	Request->SetStringField(TEXT("operation"), TEXT("schema"));
	if (!RunStatelessAction(Request, Schema, Error)) { AddError(Error); return false; }
	const FString Target = TEXT("/Game/DreamFXStateless/NS_Validation_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	Request->SetStringField(TEXT("operation"), TEXT("create"));
	Request->SetStringField(TEXT("target"), Target);
	auto Refused = [&](const TCHAR* Label)
	{
		const auto Result = MakeShared<FJsonObject>();
		TestFalse(Label, RunStatelessAction(Request, Result, Error));
		TestTrue(TEXT("diagnostic preserved"), Error.Contains(TEXT("DFX8017")));
		TestFalse(TEXT("no success flag"), Result->GetBoolField(TEXT("saved")));
		TestNull(TEXT("no in-memory target"), FindPackage(nullptr, *Target));
		TestFalse(TEXT("no package file"), FPackageName::DoesPackageExist(Target));
	};
#if DREAMFX_STATELESS_CREATE
	if (!TestTrue(TEXT("5.8 creation shape"), Schema->GetBoolField(TEXT("create")))) { return false; }
	const auto Spec = Schema->GetObjectField(TEXT("example"));
	Request->SetObjectField(TEXT("spec"), Spec);
	const auto Color = Spec->GetObjectField(TEXT("color"));
	Color->SetStringField(TEXT("mode"), TEXT("ColorGradient"));
	Refused(TEXT("single-stop gradient"));
	Color->SetStringField(TEXT("mode"), TEXT("NonUniformConstant"));
	const auto InvalidBinding = MakeShared<FJsonObject>();
	InvalidBinding->SetStringField(TEXT("mode"), TEXT("Binding"));
	InvalidBinding->SetStringField(TEXT("parameter"), TEXT("User.Missing"));
	Spec->SetObjectField(TEXT("color"), InvalidBinding);
	Refused(TEXT("undeclared color parameter"));
	Spec->SetObjectField(TEXT("color"), Color);
	const auto Rate = Spec->GetObjectField(TEXT("rate"));
	Rate->SetStringField(TEXT("mode"), TEXT("Binding"));
	Refused(TEXT("binding without authoring support"));
	Rate->SetStringField(TEXT("mode"), TEXT("UniformRange"));
	Rate->SetArrayField(TEXT("values"), { MakeShared<FJsonValueNumber>(30), MakeShared<FJsonValueNumber>(20) });
	Refused(TEXT("inverted range"));
	Rate->SetArrayField(TEXT("values"), { MakeShared<FJsonValueNumber>(12), MakeShared<FJsonValueNumber>(20) });
	Spec->SetNumberField(TEXT("burstTime"), 1.5);
	Refused(TEXT("burst outside loop"));
	Spec->SetNumberField(TEXT("burstTime"), 0);
	Spec->SetBoolField(TEXT("burstEnabled"), false);
	Spec->SetBoolField(TEXT("rateEnabled"), false);
	Refused(TEXT("empty spawn"));
	Spec->SetBoolField(TEXT("rateEnabled"), true);
	Spec->SetBoolField(TEXT("unknown"), true);
	Refused(TEXT("unknown setting"));
	Spec->RemoveField(TEXT("unknown"));
	Request->SetStringField(TEXT("target"), TEXT("/Game/OutOfScope"));
	Refused(TEXT("outside isolation root"));
	Request->SetStringField(TEXT("operation"), TEXT("validate"));
	const auto Preview = MakeShared<FJsonObject>();
	if (!RunStatelessAction(Request, Preview, Error)) { AddError(Error); return false; }
	TestFalse(TEXT("validation saves nothing"), Preview->GetBoolField(TEXT("saved")));
	const auto& Rows = Preview->GetArrayField(TEXT("emitters"));
	if (!TestEqual(TEXT("mixed preview"), Rows.Num(), 2)) { return false; }
	TestEqual(TEXT("standard first"), Rows[0]->AsObject()->GetStringField(TEXT("mode")), FString(TEXT("Standard")));
	TestEqual(TEXT("lightweight second"), Rows[1]->AsObject()->GetStringField(TEXT("mode")), FString(TEXT("Stateless")));
	TestEqual(TEXT("complete native inspection"), Rows[1]->AsObject()->GetArrayField(TEXT("gaps")).Num(), 0);
#else
	TestFalse(TEXT("unsupported backend"), Schema->GetBoolField(TEXT("create")));
	Refused(TEXT("creation disabled on an unverified engine"));
	TestFalse(TEXT("copy capability disabled"), Schema->GetBoolField(TEXT("copy")));
	Request->SetStringField(TEXT("operation"), TEXT("previewCopy"));
	Refused(TEXT("copy preview disabled on an unverified engine"));
	Request->SetStringField(TEXT("operation"), TEXT("copy"));
	Refused(TEXT("copy disabled on an unverified engine"));
#endif
	return true;
}

#endif
