#include "Misc/AutomationTest.h"
#include "Native/DreamFXChannel.h"
#include "Native/DreamFXChannelInternal.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/PackageName.h"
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
#endif
