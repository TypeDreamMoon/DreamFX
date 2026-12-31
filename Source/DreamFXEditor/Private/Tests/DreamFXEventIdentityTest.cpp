#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "DreamFXParser.h"
#include "Generation/DreamFXEmitterMerge.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXEventIdentityTest,
	"DreamFX.Events.Identity", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXEventIdentityTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	using namespace UE::DreamFX::Editor;
	auto Parse = [this](const FString& Body, FDocument& Result, const FString& Expected = FString())
	{
		FDiagnosticSink Diagnostics;
		const bool bParsed = FParser::ParseText(TEXT("Emitter(Name=\"Receiver\") { ") + Body + TEXT(" }"),
			TEXT("Receiver.dfe"), Result, Diagnostics);
		if (Expected.IsEmpty() ? !bParsed : (bParsed || !Diagnostics.FormatAll().Contains(Expected)))
		{
			AddError(Body + TEXT(" expected ") + Expected + TEXT(" but got ") + Diagnostics.FormatAll());
			return false;
		}
		return true;
	};
	const FString Legacy = TEXT("OnEvent(Source=Source,Event=LocationEvent)={} ");
	const FString A = TEXT("OnEvent(Id=Front,Source=Source,Event=LocationEvent)={} ");
	const FString B = TEXT("OnEvent(Id=Back,Source=Source,Event=LocationEvent)={} ");
	FDocument Base, Child, Reordered;
	if (!Parse(Legacy, Base) || !Parse(A + B, Child)
		|| !Parse(B + A.Replace(TEXT("Front"), TEXT("front")), Reordered)
		|| !TestEqual(TEXT("two handlers"), Child.EmitterDefinition.Stacks.Num(), 2)
		|| !TestEqual(TEXT("two reordered handlers"), Reordered.EmitterDefinition.Stacks.Num(), 2)) { return false; }
	const auto& Handlers = Child.EmitterDefinition.Stacks;
	const FGuid Id = Handlers[0].Handler.UsageId;
	TestTrue(TEXT("distinct durable ids for the same source"),
		Id.IsValid() && Handlers[1].Handler.UsageId.IsValid() && Id != Handlers[1].Handler.UsageId);
	TestEqual(TEXT("reorder keeps id"), Reordered.EmitterDefinition.Stacks[1].Handler.UsageId, Id);

	FDocument Invalid;
	if (!Parse(A + Legacy, Invalid, TEXT("DFX5200"))
		|| !Parse(A + A.Replace(TEXT("Front"), TEXT("FRONT")), Invalid, TEXT("DFX5200"))
		|| !Parse(A.Replace(TEXT("Front"), TEXT("\"invalid\"")), Invalid, TEXT("DFX2025"))
		|| !Parse(A.Replace(TEXT("Front"), TEXT("\"00000000000000000000000000000000\"")), Invalid, TEXT("DFX2025"))
		|| !Parse(A.Replace(TEXT("Front"), TEXT("Front,Id=Back")), Invalid, TEXT("DFX2025"))) { return false; }
	FDocument Recovered;
	const FString Quoted = FString::Printf(TEXT("\"%s\""), *Id.ToString(EGuidFormats::Digits));
	if (!Parse(A.Replace(TEXT("Front"), *Quoted), Recovered)
		|| !TestEqual(TEXT("recovered"), Recovered.EmitterDefinition.Stacks.Num(), 1)) { return false; }
	TestEqual(TEXT("exported id parses verbatim"), Recovered.EmitterDefinition.Stacks[0].Handler.UsageId, Id);

	FEmitter Merged;
	FDiagnosticSink Diagnostics;
	if (!TestTrue(TEXT("compose source"), MergeEmitterDefinitions(Base.EmitterDefinition, Child.EmitterDefinition,
		Merged, Diagnostics)) || !TestEqual(TEXT("group override retains both siblings"), Merged.Stacks.Num(), 2)) { return false; }
	TestEqual(TEXT("overridden first id"), Merged.Stacks[0].Handler.UsageId, Id);
	TestEqual(TEXT("overridden second id"), Merged.Stacks[1].Handler.UsageId, Handlers[1].Handler.UsageId);
	TestEqual(TEXT("base unchanged"), Base.EmitterDefinition.Stacks.Num(), 1);
	return true;
}

#endif
