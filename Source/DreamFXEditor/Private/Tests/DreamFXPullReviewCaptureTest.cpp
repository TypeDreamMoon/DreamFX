#include "UI/DreamFXPullReviewSource.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

#include "Framework/Application/SlateApplication.h"
#include "ImageUtils.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Layout/Children.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "NiagaraSystem.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/SWindow.h"

namespace UE::DreamFX::Editor::ReviewCapture
{
	// Use in-memory observations only. There is deliberately no live system to write to.
	PullReview::FSource Changes()
	{
		PullReview::FSource Source;
		Source.Package = TEXT("/Game/Effects/NS_TidalBloom");
		Source.ReadChanges = [](FPullSelection& Review, FString&)
		{
			Review = {};
			Review.Source.Path = TEXT("DreamSource/FX/Effects/NS_TidalBloom.dfs");
			Review.Preview.bSucceeded = true;
			Review.Preview.Undeclared = 1;
			Review.Diagnostics.Info(TEXT("DFX7106"), {47, 6}, TEXT("ScaleColor.ScaleRGBA is stored on the asset but not declared in this source."));
			const auto Add = [&Review](int32 Line, const TCHAR* Scope, const TCHAR* Address, const TCHAR* Old, const TCHAR* New)
			{
				FPullChange& Change = Review.Preview.Changes.AddDefaulted_GetRef();
				Change.Location = {Line, 19};
				Change.Scope = Scope;
				Change.Address = Address;
				Change.Old = Old;
				Change.Text = New;
			};
			Add(12, TEXT("System"), TEXT("Settings.WarmupTime"), TEXT("0.0"), TEXT("0.25"));
			Add(24, TEXT("Bloom.EmitterUpdate"), TEXT("SpawnRate.SpawnRate"), TEXT("240.0"), TEXT("360.0"));
			Add(36, TEXT("Bloom.ParticleSpawn"), TEXT("InitializeParticle.Lifetime"), TEXT("1.25"), TEXT("1.8"));
			Add(41, TEXT("Bloom.ParticleSpawn"), TEXT("InitializeParticle.Color"), TEXT("(0.125, 0.42, 0.95, 1.0)"), TEXT("(0.065, 0.85, 0.7, 1.0)"));
			Add(57, TEXT("浪花.ParticleUpdate"), TEXT("GravityForce.Gravity"), TEXT("(0, 0, -980)"), TEXT("(0, 0, -540)"));
			Add(68, TEXT("Bloom.SpriteRenderer"), TEXT("Renderer.Material"),
				TEXT("/Game/Effects/Materials/Particles/MI_TidalBloom_WaterSpray.MI_TidalBloom_WaterSpray"),
				TEXT("/Game/Effects/Materials/Particles/MI_TidalBloom_SeaFoam.MI_TidalBloom_SeaFoam"));
			return true;
		};
		return Source;
	}

	PullReview::FSource History()
	{
		PullReview::FSource Source;
		Source.Package = TEXT("/Game/Effects/NS_TidalBloom");
		Source.ReadHistory = [](FBuildLossReview& Report, FString&)
		{
			Report.Decision = TEXT("refused");
			Report.Recorded = FDateTime(2026, 10, 9, 15, 24, 36);
			Report.ReportPath = FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety/0123456789abcdef/0123456789abcdef0123456789abcdef/report.json");
			Report.Losses = {
				{ TEXT("Bloom.EmitterUpdate.SpawnRate.SpawnRate"), TEXT("SpawnRate.SpawnRate"), TEXT("360.0"), TEXT("240.0"), TEXT("deterministic") },
				{ TEXT("Bloom.ParticleSpawn.InitializeParticle.Color"), TEXT("InitializeParticle.Color"),
					TEXT("(0.065, 0.85, 0.7, 1.0)"), TEXT(""), TEXT("missing") },
				{ TEXT("浪花.ParticleUpdate.GravityForce.Gravity"), TEXT("GravityForce.Gravity"),
					TEXT("(0, 0, -540)"), TEXT("(0, 0, -980)"), TEXT("suspected") },
				{ TEXT("Bloom.ParticleSpawn.InitializeParticle.Lifetime"), TEXT("InitializeParticle.Lifetime"),
					TEXT("1.8"), TEXT("1.25"), TEXT("deterministic") },
				{ TEXT("Bloom.SpriteRenderer.Material"), TEXT("Renderer.Material"),
					TEXT("/Game/Effects/Materials/Particles/MI_TidalBloom_SeaFoam.MI_TidalBloom_SeaFoam"),
					TEXT("/Game/Effects/Materials/Particles/MI_TidalBloom_WaterSpray.MI_TidalBloom_WaterSpray"), TEXT("deterministic") }
			};
			return true;
		};
		return Source;
	}

	TSharedPtr<SWidget> Find(const TSharedRef<SWidget>& Parent, FName Tag)
	{
		if (Parent->GetTag() == Tag) { return Parent; }
		FChildren* Children = Parent->GetChildren();
		for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
		{
			if (const auto Child = Find(Children->GetChildAt(Index), Tag)) { return Child; }
		}
		return {};
	}

	class FInteraction final : public IAutomationLatentCommand
	{
	public:
		explicit FInteraction(FAutomationTestBase& InTest)
			: Test(InTest)
			, Window(SNew(SWindow).ClientSize(FVector2D(990, 620)).FocusWhenFirstShown(false)
				.Title(PullReview::WindowTitle(false))[ PullReview::CreatePanel(Changes()) ])
			, Folder(FPaths::ProjectSavedDir() / TEXT("DreamFX/Review") / FGuid::NewGuid().ToString(EGuidFormats::Digits))
		{
			FSlateApplication::Get().AddWindow(Window);
		}

		virtual bool Update() override
		{
			if (Wait-- > 0) { return false; }
			Wait = 8;
			const auto Save = StaticCastSharedPtr<SButton>(Find(Window, TEXT("DreamFX.Pull.Save")));
			const auto Select = StaticCastSharedPtr<SCheckBox>(Find(Window, TEXT("DreamFX.Pull.SelectVisible")));
			const auto Search = StaticCastSharedPtr<SSearchBox>(Find(Window, TEXT("DreamFX.Pull.Search")));
			const auto Refresh = StaticCastSharedPtr<SButton>(Find(Window, TEXT("DreamFX.Pull.Refresh")));
			const auto Empty = Find(Window, TEXT("DreamFX.Pull.Empty"));
			if (!Search || !Refresh || !Empty || (Step < 6 && (!Select || !Save)))
			{
				Test.AddError(TEXT("Review controls missing"));
				return Close();
			}
			switch (Step++)
			{
			case 0:
			{
				const auto Row = StaticCastSharedPtr<SCheckBox>(Find(Window, TEXT("DreamFX.Pull.Row")));
				if (!Test.TestTrue(TEXT("first row generated"), Row.IsValid())) { return Close(); }
				CheckTitle(TEXT("写回源文件"), TEXT("Write Back to Source"));
				Test.TestFalse(TEXT("no default selection"), Save->IsEnabled());
				Row->ToggleCheckedState();
				break;
			}
			case 1:
				Test.TestTrue(TEXT("row enables write"), Save->IsEnabled() && Select->GetCheckedState() == ECheckBoxState::Undetermined);
				Capture(TEXT("WriteBack-Selected"));
				Search->SetText(FText::FromString(TEXT("NoMatchingInput")));
				break;
			case 2:
				Test.TestTrue(TEXT("no matches, selection retained"), Empty->GetVisibility().IsVisible() && Save->IsEnabled() && !Select->IsEnabled());
				Capture(TEXT("WriteBack-Filtered"));
				Search->SetText(FText::GetEmpty());
				break;
			case 3:
				Test.TestFalse(TEXT("cleared filter restores rows"), Empty->GetVisibility().IsVisible());
				// This goes through the real Apply guard. Current.Read rejects the absent system before any file operation.
				Save->SimulateClick();
				break;
			case 4:
				Test.TestTrue(TEXT("invalid snapshot locked"), !Save->IsEnabled() && !Select->IsEnabled());
				Capture(TEXT("WriteBack-Invalid"));
				Refresh->SimulateClick();
				break;
			case 5:
				Test.TestTrue(TEXT("refresh unlocks selection without restoring checks"), Select->IsEnabled() && !Save->IsEnabled());
				Window->SetTitle(PullReview::WindowTitle(true));
				Window->SetContent(PullReview::CreatePanel(History()));
				break;
			case 6:
				CheckTitle(TEXT("最新构建安全报告"), TEXT("Latest Build Safety Report"));
				Test.TestTrue(TEXT("report has no write or selection"), !Save && !Find(Window, TEXT("DreamFX.Pull.Row"))
					&& (!Select || !Select->GetVisibility().IsVisible()) && !Empty->GetVisibility().IsVisible());
				Capture(TEXT("BuildSafety-Refused"));
				Search->SetText(FText::FromString(TEXT("NoMatchingInput")));
				break;
			default:
				Test.TestTrue(TEXT("report filter reaches empty state"), Empty->GetVisibility().IsVisible());
				return Close();
			}
			return false;
		}

	private:
		bool Close()
		{
			Window->RequestDestroyWindow();
			return true;
		}

		void CheckTitle(const TCHAR* Chinese, const TCHAR* English)
		{
			const FString& Language = FInternationalization::Get().GetCurrentLanguage()->GetTwoLetterISOLanguageName();
			if (Language == TEXT("zh") || Language == TEXT("en"))
			{
				Test.TestTrue(TEXT("title follows the editor language"),
					Window->GetTitle().ToString().Contains(Language == TEXT("zh") ? Chinese : English));
			}
		}

		void Capture(const TCHAR* Name)
		{
			TArray<FColor> Pixels;
			FIntVector Dims;
			if (!FSlateApplication::Get().TakeScreenshot(Window, Pixels, Dims) || Pixels.IsEmpty()
				|| Dims.X * Dims.Y != Pixels.Num())
			{
				Test.AddError(TEXT("Slate capture failed"));
				return;
			}
			for (FColor& Pixel : Pixels) { Pixel.A = 255; }
			TArray64<uint8> PNG;
			FImageUtils::PNGCompressImageArray(Dims.X, Dims.Y, Pixels, PNG);
			const FString Path = Folder / (FString(Name) + TEXT(".png"));
			if (Test.TestTrue(TEXT("save screenshot"), !PNG.IsEmpty() && FFileHelper::SaveArrayToFile(PNG, *Path)))
			{
				Test.AddInfo(TEXT("Capture: ") + Path);
			}
		}

		FAutomationTestBase& Test;
		TSharedRef<SWindow> Window;
		const FString Folder;
		int32 Step = 0;
		int32 Wait = 12;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FDreamFXPullReviewCapture, "DreamFX.Followups.PullUi.ReviewCapture",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FDreamFXPullReviewCapture::RunTest(const FString& Parameters)
{
	if (!FParse::Param(FCommandLine::Get(), TEXT("DreamFXReviewCapture")))
	{
		AddInfo(TEXT("Opt in with -DreamFXReviewCapture -RenderOffscreen on a rendering RHI."));
		return true;
	}
	FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<UE::DreamFX::Editor::ReviewCapture::FInteraction>(*this));
	return true;
}
#endif
