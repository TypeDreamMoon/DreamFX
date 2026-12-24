#include "Workbench/DreamFXWorkbench.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
#include "Framework/Application/SlateApplication.h"
#include "ImageUtils.h"
#include "Layout/Children.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/SWindow.h"
#include "Workbench/DreamFXTemplates.h"
#include "Workbench/DreamFXTuning.h"
#include "Workbench/SDreamFXPreview.h"

namespace UE::DreamFX::Editor::WorkbenchCapture
{
	TSharedPtr<SWidget> Find(const TSharedRef<SWidget>& Parent, FName Tag)
	{
		if (Parent->GetTag() == Tag) { return Parent; }
		FChildren* Children = Parent->GetChildren();
		for (int32 I = 0; Children && I < Children->Num(); ++I)
		{
			if (TSharedPtr<SWidget> Match = Find(Children->GetChildAt(I), Tag)) { return Match; }
		}
		return {};
	}

	/** Explicit test-host opt-in. Each run gets new names and keeps its generated assets and screenshots. */
	class FInteraction final : public IAutomationLatentCommand
	{
	public:
		explicit FInteraction(FAutomationTestBase& InTest)
			: Test(InTest), Window(FDreamFXWorkbench::Open()), RunId(FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(12))
		{
		}

		virtual bool Update() override
		{
			if (Wait-- > 0) { return false; }
			const TConstArrayView<FWorkbenchTemplate> Catalog = FWorkbenchTemplates::All();
			if (Index == Catalog.Num())
			{
				FDreamFXWorkbench::Shutdown();
				return true;
			}
			const FString Name = Catalog[Index].Name + TEXT("_") + RunId;
			const TSharedPtr<SDreamFXPreview> Stage = StaticCastSharedPtr<SDreamFXPreview>(Find(Window, TEXT("Preview")));
			if (!Stage) { return Fail(TEXT("no viewport")); }
			if (Step == 0)
			{
				const auto Input = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("NewName")));
				if (!Input || !Click(FName(*Catalog[Index].Name))) { return Fail(TEXT("template selection failed")); }
				Input->SetText(FText::FromString(Name));
				if (!Click(TEXT("CreateSystem"))) { return Fail(TEXT("creation action missing")); }
				const FString Path = FDreamFXPaths::ToObjectPath(TEXT("/Game/Effects/") + Name);
				Original = FindObject<UNiagaraSystem>(nullptr, *Path);
				if (!Original.IsValid() || !Stage->Component()->GetAsset()) { return Fail(TEXT("system creation failed for ") + Name); }
				Test.TestTrue(TEXT("temporary system"), Stage->Component()->GetAsset() != Original.Get()
					&& Stage->Component()->GetAsset()->HasAnyFlags(RF_Transient));
				Session.Read(Original.Get());
				if (!Session.Source.IsCurrent()) { return Fail(TEXT("no source: ") + Session.ReadOnlyReason); }
				FString SourceFile, Error;
				Test.TestNull(TEXT("refuse duplicate"), FWorkbenchTemplates::Create(Index, Name, SourceFile, Error));
				Test.TestTrue(TEXT("duplicate leaves source intact"), Session.Source.IsCurrent());
				if (!Click(TEXT("Replay")) || !Click(TEXT("PlayPause")) || !Click(TEXT("Step")))
				{
					return Fail(TEXT("transport controls missing"));
				}
				Test.TestFalse(TEXT("paused"), Stage->Playing());
				Test.TestTrue(TEXT("frame stepped"), FMath::IsNearlyEqual(Stage->Position(), 1.f / 60.f));
				Stage->Seek(Index == 2 ? 1.5f : .43f);
				Click(TEXT("Inspect"));
				Wait = 36;
				Step = 1;
				return false;
			}
			if (Step == 1)
			{
				const FString Stats = Stage->Metrics().ToString();
				Test.AddInfo(Name + TEXT(" ") + Stats);
				if (!Stats.Contains(TEXT("particles")) || Stats.Contains(TEXT("|   0 particles"))
					|| Stage->Component()->Bounds.BoxExtent.GetMin() < 10.)
				{
					return Fail(TEXT("missing or collapsed effect in ") + Name);
				}
				const auto Spinner = StaticCastSharedPtr<SSpinBox<double>>(Find(Window, TEXT("User.Size")));
				if (!Spinner) { return Fail(TEXT("missing Size control")); }
				const TAttribute<double> Binding = Spinner->GetValueAttribute();
				const double NewSize = Spinner->GetValue() + 1.5;
				Spinner->SetValue(NewSize, true);
				Spinner->SetValue(Binding);
				const FNiagaraVariable Size(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Size"));
				Test.TestEqual(TEXT("component received the override"),
					Stage->Component()->GetOverrideParameters().GetParameterValue<float>(Size), float(NewSize));
				Test.TestTrue(TEXT("system default unchanged"), Original->GetExposedParameters().GetParameterValue<float>(Size) != NewSize);
				Test.TestTrue(TEXT("source unchanged while tuning"), Session.Source.IsCurrent());
				Wait = 24;
				Step = 2;
				return false;
			}

			if (Index < 2)
			{
				const int32 BurstCount = Original->GetExposedParameters().GetParameterValue<int32>(
					FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("User.Count")));
				Test.TestTrue(TEXT("re-simulation starts from an empty emitter"), Stage->Metrics().ToString().Contains(
					FString::Printf(TEXT("|   %d particles"), BurstCount)));
			}
			TArray<FColor> Pixels;
			FIntVector Dims;
			if (!FSlateApplication::Get().TakeScreenshot(Window, Pixels, Dims) || Pixels.IsEmpty())
			{
				return Fail(TEXT("Slate capture failed"));
			}
			for (FColor& Pixel : Pixels) { Pixel.A = 255; }
			TArray64<uint8> PNG;
			FImageUtils::PNGCompressImageArray(Dims.X, Dims.Y, Pixels, PNG);
			const FString Output = FPaths::ProjectSavedDir() / TEXT("DreamFX/Workbench") / (Name + TEXT(".png"));
			Test.TestTrue(TEXT("save PNG"), FFileHelper::SaveArrayToFile(PNG, *Output));
			Test.AddInfo(TEXT("Capture: ") + Output);
			Click(TEXT("ResetAll"));
			const FNiagaraVariable Size(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Size"));
			Test.TestEqual(TEXT("reset restores asset default"), Stage->Component()->GetOverrideParameters().GetParameterValue<float>(Size),
				Original->GetExposedParameters().GetParameterValue<float>(Size));
			Click(TEXT("Inspect"));
			Click(TEXT("Replay"));
			Test.TestTrue(TEXT("replaying from zero"), Stage->Playing() && Stage->Position() == 0.f);
			if (Index == 0)
			{
				FTuningParameter* Row = Session.Parameters.FindByPredicate([](const FTuningParameter& P) { return P.Name == TEXT("User.Size"); });
				if (!Row || Row->Value.IsEmpty()) { return Fail(TEXT("missing source parameter")); }
				Row->Value[0] += 2;
				FString Backup, Error;
				if (!Session.Apply(Original.Get(), Backup, Error)) { return Fail(Error); }
				Test.TestTrue(TEXT("backup exists"), FPaths::FileExists(Backup));
				Test.TestFalse(TEXT("same preview cannot overwrite newer source"), Session.Apply(Original.Get(), Backup, Error));
			}
			++Index;
			Step = 0;
			Wait = 12;
			return false;
		}

	private:
		bool Fail(const FString& Error)
		{
			Test.AddError(Error);
			FDreamFXWorkbench::Shutdown();
			return true;
		}

		bool Click(FName Tag)
		{
			if (const auto Button = StaticCastSharedPtr<SButton>(Find(Window, Tag)))
			{
				Button->SimulateClick();
				return true;
			}
			Test.AddError(TEXT("No button: ") + Tag.ToString());
			return false;
		}

		FAutomationTestBase& Test;
		TSharedRef<SWindow> Window;
		FString RunId;
		TWeakObjectPtr<UNiagaraSystem> Original;
		FWorkbenchTuning Session;
		int32 Wait = 12;
		int32 Step = 0;
		int32 Index = 0;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXWorkbenchInteractionTest, "DreamFX.Workbench.Interaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FDreamFXWorkbenchInteractionTest::RunTest(const FString& Parameters)
{
	if (!FParse::Param(FCommandLine::Get(), TEXT("DreamFXWorkbenchCapture")) ||
		!FString(FApp::GetProjectName()).Equals(TEXT("DreamFXTestHost")))
	{
		AddInfo(TEXT("Opt-in capture requires -DreamFXWorkbenchCapture on DreamFXTestHost."));
		return true;
	}
	FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<UE::DreamFX::Editor::WorkbenchCapture::FInteraction>(*this));
	return true;
}
#endif
