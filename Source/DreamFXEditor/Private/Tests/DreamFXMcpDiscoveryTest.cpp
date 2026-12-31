#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Bridge/DreamFXMcpDiscovery.h"
#include "Dom/JsonObject.h"
#include "DreamFXWorkspaceTestFiles.h"
#include "HAL/PlatformProcess.h"
#include "Serialization/JsonSerializer.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXMcpDiscoveryTest,
	"DreamFX.Bridge.MCP.Discovery",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXMcpDiscoveryTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor;
	WorkspaceFollowups::FFiles Files;
	const FString Path = Files.Directory / TEXT("test-discovery.json");
	Files.Track(Path);
	auto MakeEntry = []()
	{
		auto Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("id"), TEXT("fx"));
		Object->SetStringField(TEXT("route"), TEXT("/dream/fx"));
		return Object;
	};
	const auto First = MakeEntry();
	Mcp::FDiscovery Owner(Path), Other(Path);
	int32 Prepared = 0;
	auto Prepare = [&]() { ++Prepared; return true; };
	TestFalse(TEXT("route failure"), Owner.Publish(First, []() { return false; }));
	TestFalse(TEXT("failed start published nothing"), FPaths::FileExists(Path));
	if (!TestTrue(TEXT("claim after failure"), Owner.Publish(First, Prepare))) { return false; }
	TestFalse(TEXT("live owner cannot be displaced"), Other.Publish(MakeEntry(), Prepare));
	TestEqual(TEXT("no listener startup on a conflict"), Prepared, 1);
	TestTrue(TEXT("failed claimant cannot withdraw another instance"), Other.Withdraw() && FPaths::FileExists(Path));
	const FString Instance = First->GetStringField(TEXT("instanceId"));
	TestTrue(TEXT("withdraw without a ticker"), Owner.Withdraw() && !FPaths::FileExists(Path));
	TestTrue(TEXT("shutdown fallback is idempotent"), Owner.Withdraw());
	const auto Second = MakeEntry();
	if (!TestTrue(TEXT("new owner after shutdown"), Other.Publish(Second, Prepare))) { return false; }
	TestTrue(TEXT("fresh instance for same PID"), Instance != Second->GetStringField(TEXT("instanceId")));
	TestTrue(TEXT("old owner's late shutdown is harmless"), Owner.Withdraw() && FPaths::FileExists(Path));

	auto ReplaceFixture = [&](const TSharedRef<FJsonObject>& Entry)
	{
		FString Text;
		return FJsonSerializer::Serialize(Entry, TJsonWriterFactory<>::Create(&Text))
			&& FFileHelper::SaveStringToFile(Text, *Path);
	};
	if (!TestTrue(TEXT("simulate replacement while running"), ReplaceFixture(First))) { return false; }
	TestTrue(TEXT("same PID, different instance survives"), Other.Withdraw() && FPaths::FileExists(Path));

	// A bad read must not delete the record or permanently lose cleanup eligibility.
	const FString RetryPath = Files.Directory / TEXT("retry.json");
	Files.Track(RetryPath);
	Mcp::FDiscovery Retry(RetryPath);
	const auto Last = MakeEntry();
	if (!TestTrue(TEXT("independent owner"), Retry.Publish(Last, Prepare))) { return false; }
	FString Saved;
	if (!TestTrue(TEXT("inspect synthetic record"), FFileHelper::LoadFileToString(Saved, *RetryPath)
		&& FFileHelper::SaveStringToFile(TEXT("{}"), *RetryPath))) { return false; }
	TestFalse(TEXT("unknown owner cannot be deleted"), Retry.Withdraw());
	TestTrue(TEXT("unknown record still exists"), FPaths::FileExists(RetryPath));
	TestTrue(TEXT("restore synthetic record"), FFileHelper::SaveStringToFile(Saved, *RetryPath));
	TestTrue(TEXT("pre-exit retry removes own file"), Retry.Withdraw() && !FPaths::FileExists(RetryPath));
	return true;
}

#endif
