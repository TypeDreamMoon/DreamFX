#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Bridge/DreamFXMcpProtocol.h"
#include "HttpServerResponse.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXMcpBudgetTest,
	"DreamFX.Bridge.MCP.OutlineBudget",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FDreamFXMcpBudgetTest::RunTest(const FString& Parameters)
{
	using namespace UE::DreamFX::Editor::Mcp;
	constexpr int32 Budget = 16384;
	constexpr int32 Total = 120;
	const FString Revision = TEXT("same-semantic-revision");
	const FString Id = FString::ChrN(250, TEXT('测')) + TEXT("\"quoted\"");
	auto Build = [&](int32 Offset, int32 Count)
	{
		const auto Page = MakeShared<FJsonObject>();
		Page->SetStringField(TEXT("revision"), Revision);
		Page->SetNumberField(TEXT("total"), Total);
		Page->SetNumberField(TEXT("offset"), Offset);
		Page->SetBoolField(TEXT("truncated"), Offset + Count < Total);
		if (Offset + Count < Total) { Page->SetNumberField(TEXT("nextOffset"), Offset + Count); }
		TArray<TSharedPtr<FJsonValue>> Rows;
		for (int32 I = Offset; I < Offset + Count; ++I)
		{
			const auto Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("scope"), FString::Printf(TEXT("/emitter/%d"), I));
			Item->SetStringField(TEXT("summary"), FString::ChrN(120, TEXT('粒')) + TEXT("\n\\\""));
			Rows.Add(MakeShared<FJsonValueObject>(Item));
		}
		Page->SetArrayField(TEXT("scopes"), Rows);
		const auto Data = MakeShared<FJsonObject>();
		Data->SetObjectField(TEXT("native"), Page);
		Data->SetStringField(TEXT("requestId"), Id);
		const auto Result = MakeShared<FJsonObject>();
		Result->SetObjectField(TEXT("data"), Data);
		const auto Envelope = MakeShared<FJsonObject>();
		Envelope->SetStringField(TEXT("state"), TEXT("done"));
		Envelope->SetObjectField(TEXT("result"), Result);
		return Envelope;
	};

	auto Bytes = [](const FObject& Body)
	{
		const FString Text = EncodeHttp(Body);
		return FHttpServerResponse::Create(Text, TEXT("application/json"))->Body.Num();
	};
	const auto One = Build(0, 1);
	TestTrue(TEXT("UTF-8 differs from code units"), Bytes(One) > EncodeHttp(One).Len());
	TestFalse(TEXT("no pretty-print newlines"), EncodeHttp(One).Contains(TEXT("\n")));
	TestTrue(TEXT("exact byte boundary accepted"), FitOutline(One, Bytes(One)));
	TestFalse(TEXT("never return a partial first row"), FitOutline(One, Bytes(One) - 1));

	int32 Cursor = 0, Pages = 0;
	while (Cursor < Total)
	{
		const auto Envelope = Build(Cursor, FMath::Min(55, Total - Cursor));
		if (!TestTrue(TEXT("at least one complete row fits"), FitOutline(Envelope, Budget))) { return false; }
		TestTrue(TEXT("entire HTTP body fits"), Bytes(Envelope) <= Budget);
		const auto Data = Envelope->GetObjectField(TEXT("result"))->GetObjectField(TEXT("data"));
		TestEqual(TEXT("literal call id preserved"), Data->GetStringField(TEXT("requestId")), Id);
		const auto Page = Data->GetObjectField(TEXT("native"));
		TestEqual(TEXT("no new revision on trim"), Page->GetStringField(TEXT("revision")), Revision);
		TestEqual(TEXT("page starts at requested offset"), Page->GetIntegerField(TEXT("offset")), Cursor);
		const auto& Rows = Page->GetArrayField(TEXT("scopes"));
		if (!TestFalse(TEXT("page makes progress"), Rows.IsEmpty())) { return false; }
		for (const auto& Row : Rows)
		{
			TestEqual(TEXT("no gaps or duplicates"), Row->AsObject()->GetStringField(TEXT("scope")),
				FString::Printf(TEXT("/emitter/%d"), Cursor++));
		}
		TestEqual(TEXT("truncation agrees with actual count"), Page->GetBoolField(TEXT("truncated")), Cursor < Total);
		TestEqual(TEXT("continuation only while needed"), Page->HasField(TEXT("nextOffset")), Cursor < Total);
		if (Cursor < Total) { TestEqual(TEXT("first omitted row"), Page->GetIntegerField(TEXT("nextOffset")), Cursor); }
		++Pages;
	}
	TestEqual(TEXT("all rows returned once"), Cursor, Total);
	TestTrue(TEXT("multiple wire pages"), Pages > 1);
	return true;
}

#endif
