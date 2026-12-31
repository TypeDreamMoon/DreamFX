#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS
#include "DreamFXParser.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXScopeSpanTest, "DreamFX.Lang.ScopeSpans",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXScopeSpanTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX;
	const FString Source = TEXT("System(Name=\"NS_Spans\") { Properties = { float Scale = 1 [ Group=\"}\" ];")
		TEXT(" /* } */ } Emitter Sparks { SpriteRenderer Core { /* } */ } // }\r\n")
		TEXT("} /* emitter */ DynamicMesh Fan { } /* mesh */ }");
	FDocument Document;
	FDiagnosticSink Diagnostics;
	if (!TestTrue(TEXT("parse"), FParser::ParseText(Source, TEXT("NS_Spans.dfs"), Document, Diagnostics))
		|| !TestEqual(TEXT("parameter"), Document.Parameters.Num(), 1)
		|| !TestEqual(TEXT("emitter"), Document.Emitters.Num(), 1)
		|| !TestEqual(TEXT("renderer"), Document.Emitters[0].Renderers.Num(), 1)
		|| !TestEqual(TEXT("mesh"), Document.DynamicMeshes.Num(), 1)) { return false; }
	TestEqual(TEXT("includes attributes"), Document.Parameters[0].EndOffset, Source.Find(TEXT(" /* } */ } Emitter")));
	TestEqual(TEXT("excludes comment"), Document.Emitters[0].Renderers[0].EndOffset, Source.Find(TEXT(" // }")));
	TestEqual(TEXT("emitter close"), Document.Emitters[0].EndOffset, Source.Find(TEXT(" /* emitter */")));
	TestEqual(TEXT("mesh close"), Document.DynamicMeshes[0].EndOffset, Source.Find(TEXT(" /* mesh */")));
	return true;
}
#endif
