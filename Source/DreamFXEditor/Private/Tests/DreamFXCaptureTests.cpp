#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Commandlet/DreamFXCaptureSettings.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXCaptureSettingsTest,
	"DreamFX.Capture.Settings", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXCaptureSettingsTest::RunTest(const FString& Parameters)
{
	using UE::DreamFX::Capture::FSettings;

	TMap<FString, FString> Args{{TEXT("asset"), TEXT("/DreamFX/Samples/NS_DreamFXGpuSmoke")}};
	FSettings Defaults;
	TestTrue(TEXT("Asset-only input uses defaults"), Defaults.Parse(Args).IsEmpty());
	TestEqual(TEXT("First frame follows the first step"), Defaults.TickForFrame(0), 1);
	TestEqual(TEXT("Exactly thirty rendered ticks by default"), Defaults.TickForFrame(Defaults.Frames - 1), 30);
	TestFalse(TEXT("Seed is opt-in"), Defaults.Seed.IsSet());

	Args.Add(TEXT("frames"), TEXT("3"));
	Args.Add(TEXT("warmup"), TEXT("7"));
	Args.Add(TEXT("stride"), TEXT("4"));
	Args.Add(TEXT("seed"), TEXT("0"));
	Args.Add(TEXT("center"), TEXT("23,-7.5,5"));
	Args.Add(TEXT("background"), TEXT("abcdef"));
	FSettings Custom;
	TestTrue(TEXT("Custom arguments accepted"), Custom.Parse(Args).IsEmpty());
	TestEqual(TEXT("First saved tick"), Custom.TickForFrame(0), 8);
	TestEqual(TEXT("Last saved tick"), Custom.TickForFrame(2), 16);
	TestEqual(TEXT("Zero is a seed"), Custom.Seed.Get(-1), 0);
	TestEqual(TEXT("Target position"), Custom.Center, FVector(23, -7.5, 5));
	TestEqual(TEXT("Normalised background"), Custom.Background, FString(TEXT("ABCDEF")));

	auto Reject = [this, &Args](const TCHAR* Key, const TCHAR* Value)
	{
		TMap<FString, FString> Bad = Args;
		Bad.Add(Key, Value);
		TestFalse(FString::Printf(TEXT("Reject %s=%s"), Key, Value), FSettings().Parse(Bad).IsEmpty());
	};
	Reject(TEXT("asset"), TEXT(""));
	Reject(TEXT("frames"), TEXT("0"));
	Reject(TEXT("width"), TEXT("-1"));
	Reject(TEXT("height"), TEXT("4294967312"));
	Reject(TEXT("distance"), TEXT("0"));
	Reject(TEXT("fov"), TEXT("180"));
	Reject(TEXT("warmup"), TEXT("99999"));
	Reject(TEXT("stride"), TEXT("0"));
	Reject(TEXT("step"), TEXT("NaN"));
	Reject(TEXT("seed"), TEXT("5.2"));
	Reject(TEXT("center"), TEXT("1,2"));
	Reject(TEXT("center"), TEXT("1,,3"));
	Reject(TEXT("background"), TEXT("ffeezz"));
	return true;
}

#endif
