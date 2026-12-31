#include "Workbench/DreamFXWorkbench.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING
#include "DreamFXParser.h"
#include "Adapter/DreamFXNiagaraAdapter.h"
#include "EditorViewportClient.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXProvenance.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/PackageName.h"
#include "Misc/SecureHash.h"
#include "Misc/ScopeExit.h"
#include "Settings/DreamFXEditorSettings.h"
#include "UObject/ObjectSaveContext.h"
#include "Workspace/DreamFXOwnWriteLedger.h"
#include "Workspace/DreamFXSourceWatcher.h"
#include "Native/DreamFXNativeService.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/Input/SCheckBox.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "Framework/Application/SlateApplication.h"
#include "ImageUtils.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Layout/Children.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemInstanceController.h"
#include "SourceFiles/DreamFXPaths.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SSpinBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Workbench/DreamFXTemplates.h"
#include "Workbench/DreamFXTuning.h"
#include "Workbench/SDreamFXPreview.h"

namespace UE::DreamFX::Editor::WorkbenchCapture
{
	// Exercise the widget's normal value-change callback without replacing its
	// binding or requiring the SetValue commit overload introduced in 5.7.
	static bool StepUp(SSpinBox<double>& Box, double Step, int32 Count)
	{
		const double OldStep = Box.GetDelta();
		ON_SCOPE_EXIT { Box.SetDelta(OldStep); };
		Box.SetDelta(Step);
		const FKeyEvent Up(EKeys::Up, FModifierKeysState(), 0u, false, 0, 0);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			if (!Box.OnKeyDown(Box.GetCachedGeometry(), Up).IsEventHandled()) { return false; }
		}
		return true;
	}

	TSharedPtr<SWidget> Find(const TSharedRef<SWidget>& Parent, FName Tag, bool bVisibleOnly = false)
	{
		if (bVisibleOnly && !Parent->GetVisibility().IsVisible()) { return {}; }
		if (Parent->GetTag() == Tag) { return Parent; }
		FChildren* Children = Parent->GetChildren();
		for (int32 I = 0; Children && I < Children->Num(); ++I)
		{
			if (TSharedPtr<SWidget> Match = Find(Children->GetChildAt(I), Tag, bVisibleOnly)) { return Match; }
		}
		return {};
	}

	TSharedPtr<SButton> ScopeRow(const TSharedRef<SWidget>& Parent, const FString& Address)
	{
		if (!Parent->GetVisibility().IsVisible()) { return {}; }
		if (Parent->GetTag() == TEXT("ScopeRow"))
		{
			const auto Text = StaticCastSharedPtr<STextBlock>(Find(Parent, TEXT("ScopePath")));
			if (Text && Text->GetText().ToString() == Address) { return StaticCastSharedRef<SButton>(Parent); }
			return {};
		}
		FChildren* Children = Parent->GetChildren();
		for (int32 I = 0; Children && I < Children->Num(); ++I)
		{
			if (auto Match = ScopeRow(Children->GetChildAt(I), Address)) { return Match; }
		}
		return {};
	}

	FString Caption(const TSharedRef<SWidget>& Parent)
	{
		if (Parent->GetType() == TEXT("STextBlock")) { return StaticCastSharedRef<STextBlock>(Parent)->GetText().ToString(); }
		FChildren* Children = Parent->GetChildren();
		for (int32 I = 0; Children && I < Children->Num(); ++I)
		{
			FString Value = Caption(Children->GetChildAt(I));
			if (!Value.IsEmpty()) { return Value; }
		}
		return {};
	}

	enum class EPhase { SelectDraft, Solo, Filter, DraftCapture, Create, Inspect, BackgroundPause, BackgroundSeek, AssetCapture };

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
			const float DraftTime = Index == 0 ? .27f : Index == 1 ? .43f : 1.5f;
			const auto Size = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Size"));
			const auto Speed = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Speed"));
			if (Phase == EPhase::SelectDraft)
			{
				if (!Click(FName(*Catalog[Index].Name))) { return Fail(TEXT("template selection failed")); }
				const auto Input = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("NewName")));
				const auto Language = Find(Window, TEXT("Language"));
				if (!Input || !Language) { return Fail(TEXT("draft controls missing")); }
				SuggestedName = Input->GetText().ToString();
				Test.TestTrue(TEXT("default draft name"), SuggestedName.StartsWith(Catalog[Index].Name) && !SuggestedName.Contains(RunId));
				// Language rebuilds the Slate tree. Always locate the replacement control after each click.
				const FString Before = Caption(Language.ToSharedRef());
				const FString BeforeTitle = Window->GetTitle().ToString();
				if (!Click(TEXT("Language"))) { return Fail(TEXT("language switch missing")); }
				const auto Switched = Find(Window, TEXT("Language"));
				if (!Switched) { return Fail(TEXT("missing language switch after layout")); }
				const FString After = Caption(Switched.ToSharedRef());
				Test.TestTrue(TEXT("title follows language"), Window->GetTitle().ToString() != BeforeTitle);
				Test.TestTrue(TEXT("workbench toggles between Chinese and English"),
					(Before == TEXT("EN") && After == TEXT("中文")) || (Before == TEXT("中文") && After == TEXT("EN")));
				if (!Click(TEXT("Language"))) { return Fail(TEXT("language restore failed")); }
				const auto Restored = Find(Window, TEXT("Language"));
				Test.TestTrue(TEXT("language restored"), Restored && Caption(Restored.ToSharedRef()) == Before);
				if (Index == 0)
				{
					if (!Click(TEXT("Review")) || !Shown(TEXT("Capabilities")) || !Click(TEXT("Capabilities"))) { return Fail(TEXT("review controls missing")); }
					const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("CheckDetails"), true));
					if (!Details) { return Fail(TEXT("missing capability report")); }
					const FString Evidence = Details->GetText().ToString();
					Test.TestTrue(TEXT("live backend report"), Evidence.Contains(TEXT("engineVersion")) &&
						Evidence.Contains(TEXT("backend")) && Evidence.Contains(TEXT("reflection")));
					Test.TestTrue(TEXT("review replaces only the inspector"), !Shown(TEXT("Filter")) && Shown(TEXT("Preview")));
					if (!Click(TEXT("CloseReview"))) { return Fail(TEXT("cannot return to parameters")); }
				}
				if (!Click(TEXT("Solo"))) { return Fail(TEXT("solo control missing")); }
				return Next(EPhase::Solo);
			}

			auto Stage = StaticCastSharedPtr<SDreamFXPreview>(Find(Window, TEXT("Preview")));
			if (!Stage || !Stage->Component() || !Stage->Component()->GetAsset()) { return Fail(TEXT("no playable viewport")); }
			if (Phase == EPhase::Solo)
			{
				Test.TestTrue(TEXT("solo hides both side panels"), !Shown(TEXT("NewName")) && !Shown(TEXT("Filter")) && Shown(TEXT("Preview")));
				if (!Click(TEXT("Solo"))) { return Fail(TEXT("cannot exit solo")); }
				const auto Search = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("Filter")));
				if (!Search) { return Fail(TEXT("missing parameter filter")); }
				Search->SetText(FText::FromString(TEXT("Size")));
				return Next(EPhase::Filter);
			}
			if (Phase == EPhase::Filter)
			{
				Test.TestTrue(TEXT("side panels restored"), Shown(TEXT("NewName")) && Shown(TEXT("Filter")));
				Test.TestTrue(TEXT("Size filter hides other parameters"), Shown(TEXT("User.Size")) && !Shown(TEXT("User.Tint")));
				if (!Click(TEXT("ClearQuery")) || !Click(TEXT("Replay")) || !Click(TEXT("PlayPause")))
				{
					return Fail(TEXT("missing draft controls"));
				}
				Test.TestFalse(TEXT("draft paused"), Stage->Playing());
				Test.TestTrue(TEXT("preview covers three cycles"), FMath::IsNearlyEqual(Stage->PlaybackDuration(), 3.9f));
				const auto PressKey = [&](FKey Key) {
					return Window->GetContent()->OnKeyDown(FGeometry(), FKeyEvent(Key, FModifierKeysState(), 0, false, 0, 0)).IsEventHandled();
				};
				Test.TestTrue(TEXT("panel steps forward"), PressKey(EKeys::Right) && FMath::IsNearlyEqual(Stage->Position(), 1.f / 60.f));
				Test.TestTrue(TEXT("panel plays"), PressKey(EKeys::SpaceBar) && Stage->Playing());
				Test.TestTrue(TEXT("panel pauses"), PressKey(EKeys::SpaceBar) && !Stage->Playing());
				Stage->SetPlaybackRate(.25f);
				Test.TestEqual(TEXT("quarter speed"), Stage->PlaybackRate(), .25f);
				Stage->SetPlaybackRate(1.f);
				Stage->Seek(DraftTime);
				return Next(EPhase::DraftCapture, 25);
			}
			if (Phase == EPhase::DraftCapture)
			{
				const auto Input = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("NewName")));
				const auto Search = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("Filter")));
				const auto* Draft = Stage->Component()->GetAsset();
				Test.TestTrue(TEXT("transient draft"), Draft->HasAnyFlags(RF_Transient) && Draft->GetOutermost() == GetTransientPackage());
				Test.TestTrue(TEXT("draft remains inside the expected preview volume"),
					Stage->Component()->Bounds.BoxExtent.GetMax() < 290.);
				Test.TestTrue(TEXT("clean paused draft"), !Stage->Playing() && FMath::IsNearlyEqual(Stage->Position(), DraftTime)
					&& !Stage->GridVisible() && !Stage->BoundsVisible());
				Test.TestTrue(TEXT("default name survives language switch"), Input && Input->GetText().ToString() == SuggestedName);
				Test.TestTrue(TEXT("all draft parameters restored"), Search && Search->GetText().IsEmpty()
					&& Shown(TEXT("User.Size")) && Shown(TEXT("User.Tint")));
				Test.TestFalse(TEXT("draft did not create source"), FPaths::FileExists(
					FDreamFXPaths::GetProjectSourceDirectory() / TEXT("Effects") / (SuggestedName + TEXT(".dfs"))));
				Test.TestEqual(TEXT("draft size default"), Draft->GetExposedParameters().GetParameterValue<float>(Size), Index == 1 ? 8.f : 7.f);
				if (!Capture(TEXT("Draft_") + Name)) { return Fail(TEXT("draft Slate capture failed")); }
				CheckDraft(Stage.ToSharedRef(), DraftTime);
				Stage->SetCamera(EPreviewCamera::Top);
				Stage->SetBackdrop(EPreviewBackdrop::Black);
				Test.TestTrue(TEXT("top camera on black"), Stage->Camera() == EPreviewCamera::Top && Stage->Backdrop() == EPreviewBackdrop::Black);
				Stage->SetBackdrop(EPreviewBackdrop::Studio);
				Stage->SetCamera(EPreviewCamera::Perspective);
				if (Index == 0)
				{
					const auto Spinner = StaticCastSharedPtr<SSpinBox<double>>(Find(Window, TEXT("User.Speed")));
					if (!Spinner) { return Fail(TEXT("missing draft speed")); }
					DraftSpeed = float(Spinner->GetValue()) + 6.f;
					if (!StepUp(*Spinner, 1., 6)) { return Fail(TEXT("draft speed control ignored input")); }
					Test.TestEqual(TEXT("preview speed override"), Stage->Component()->GetOverrideParameters().GetParameterValue<float>(Speed), DraftSpeed);
					if (!Click(TEXT("ChangedOnly"))) { return Fail(TEXT("missing edited filter")); }
				}
				return Next(EPhase::Create);
			}
			if (Phase == EPhase::Create)
			{
				if (Index == 0)
				{
					Test.TestTrue(TEXT("edited filter isolates speed"), Shown(TEXT("User.Speed")) && !Shown(TEXT("User.Size")));
					if (!Click(TEXT("ChangedOnly"))) { return Fail(TEXT("cannot clear edited filter")); }
				}
				const auto Input = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("NewName")));
				if (!Input) { return Fail(TEXT("missing name input")); }
				Input->SetText(FText::FromString(Name));
				if (!Click(TEXT("CreateSystem"))) { return Fail(TEXT("creation action missing")); }
				const FString Path = FDreamFXPaths::ToObjectPath(TEXT("/Game/Effects/") + Name);
				Original = FindObject<UNiagaraSystem>(nullptr, *Path);
				Stage = StaticCastSharedPtr<SDreamFXPreview>(Find(Window, TEXT("Preview")));
				if (!Original.IsValid() || !Stage || !Stage->Component() || !Stage->Component()->GetAsset()) { return Fail(TEXT("system creation failed for ") + Name); }
				Test.TestTrue(TEXT("temporary system"), Stage->Component()->GetAsset() != Original.Get()
					&& Stage->Component()->GetAsset()->HasAnyFlags(RF_Transient));
				Session.Read(Original.Get());
				if (!Session.Source.IsCurrent()) { return Fail(TEXT("no source: ") + Session.ReadOnlyReason); }
				if (Index == 0)
				{
					Test.TestEqual(TEXT("created system inherits draft speed"),
						Original->GetExposedParameters().GetParameterValue<float>(Speed), DraftSpeed);
					FDocument Doc;
					FDiagnosticSink Diagnostics;
					if (!FParser::ParseText(Session.Source.Text, Session.Source.Path, Doc, Diagnostics)) { return Fail(Diagnostics.FormatAll()); }
					const FParameterDecl* Decl = Doc.Parameters.FindByPredicate([](const FParameterDecl& P) { return P.Name == TEXT("Speed"); });
					const FValue* Value = Decl ? Decl->DefaultValue.Get() : nullptr;
					Test.TestTrue(TEXT("created source inherits draft speed"), Value && Value->Kind == EValueKind::Number && Value->Number == DraftSpeed);
				}
				FString SourceFile, Error;
				Test.TestNull(TEXT("refuse duplicate"), FWorkbenchTemplates::Create(Index, Name, SourceFile, Error));
				Test.TestTrue(TEXT("duplicate leaves source intact"), Session.Source.IsCurrent());
				if (!Click(TEXT("Replay")) || !Click(TEXT("PlayPause")) || !Click(TEXT("Step")))
				{
					return Fail(TEXT("transport controls missing"));
				}
				Test.TestFalse(TEXT("paused"), Stage->Playing());
				Test.TestTrue(TEXT("frame stepped"), FMath::IsNearlyEqual(Stage->Position(), 1.f / 60.f));
				if (!Click(TEXT("Back"))) { return Fail(TEXT("missing previous-frame control")); }
				Test.TestTrue(TEXT("stepped back to first frame"), !Stage->Playing() && FMath::IsNearlyZero(Stage->Position()));
				Stage->Seek(Index == 2 ? 1.5f : .43f);
				if (!Click(TEXT("Inspect"))) { return Fail(TEXT("missing inspect control")); }
				return Next(EPhase::Inspect, 36);
			}
			if (Phase == EPhase::Inspect)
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
				const double NewSize = Spinner->GetValue() + 1.5;
				if (!StepUp(*Spinner, .5, 3)) { return Fail(TEXT("size control ignored input")); }
				Test.TestEqual(TEXT("component received the override"),
					Stage->Component()->GetOverrideParameters().GetParameterValue<float>(Size), float(NewSize));
				Test.TestTrue(TEXT("system default unchanged"), Original->GetExposedParameters().GetParameterValue<float>(Size) != NewSize);
				Test.TestTrue(TEXT("source unchanged while tuning"), Session.Source.IsCurrent());
				if (Index == 0)
				{
					UNiagaraSystem* Snapshot = Stage->Component()->GetAsset();
					const bool bDirty = Original->GetOutermost()->IsDirty();
					if (!Click(TEXT("Review")) || !CheckScope(TEXT("AssetOutline"), TEXT("system"), TEXT("managed"))
						|| !Click(TEXT("InspectFields")) || !Shown(TEXT("ScopeFieldList")) || Shown(TEXT("ScopeDetails"))
						|| !Capture(TEXT("SystemFields_") + RunId) || !CheckFieldSearch()
						|| !Click(TEXT("InspectFields")) || !Shown(TEXT("ScopeDetails")) || Shown(TEXT("ScopeFieldList"))
						|| !CheckScope(TEXT("SourceOutline"), TEXT("/user/Size"), TEXT("float Size = 7.0")))
					{
						return Fail(TEXT("failed to read asset and source scopes in the workbench"));
					}
					if (!CheckLiteralReview()) { return Fail(TEXT("unexpected single-value review result")); }
					if (!CheckCompilation(true) || !CheckCompilation(false) || !Click(TEXT("CloseReview")))
					{
						return Fail(TEXT("compile panel did not report strict failure and ordinary recovery"));
					}
					Test.TestTrue(TEXT("compile kept paused preview"), !Stage->Playing() && Stage->Component()->GetAsset() == Snapshot);
					Test.TestEqual(TEXT("compile kept tuning"), Stage->Component()->GetOverrideParameters().GetParameterValue<float>(Size), float(NewSize));
					Test.TestTrue(TEXT("compile left original intact"), Original->GetOutermost()->IsDirty() == bDirty && Session.Source.IsCurrent());
					// Only the test viewport loses realtime. No editor settings or window focus changes.
					Stage->GetViewportClient()->AddRealtimeOverride(false, FText::FromString(RunId));
					return Next(EPhase::BackgroundPause, 24);
				}
				return Next(EPhase::AssetCapture, 24);
			}
			if (Phase == EPhase::BackgroundPause || Phase == EPhase::BackgroundSeek)
			{
				const bool bBaseline = Phase == EPhase::BackgroundPause;
				const auto Client = Stage->GetViewportClient();
				const auto Controller = Stage->Component()->GetSystemInstanceController();
				const float Age = Controller && Controller->IsValid() && Controller->IsSolo() ? Controller->GetAge() : -1.f;
				const float Target = bBaseline ? .43f : .22f;
				// The language and panel switches rebuild the Slate tree. Wait for the inspector,
				// a settled paint size and the completion redraw to reach the same paused frame.
				const FVector2f Draw = Stage->GetPaintSpaceGeometry().GetDrawSize();
				const FIntPoint Extent(int32(Draw.X), int32(Draw.Y));
				const bool bReady = Shown(TEXT("Filter")) && Shown(TEXT("Preview")) && !Shown(TEXT("Capabilities"))
					&& Extent.X > 0 && Extent.Y > 0 && !Stage->Playing() && !Client->IsRealtime()
					&& FMath::Abs(Age - Target) <= 1.f / 60.f + .0001f;
				StableFrames = bReady && Extent == LastPaintSize ? StableFrames + 1 : 0;
				LastPaintSize = Extent;
				if (StableFrames < 3)
				{
					if (++SettleAttempts < 120) { return false; }
					return Fail(FString::Printf(TEXT("Paused viewport did not settle at %.3f s: age %.3f, paint %dx%d, playing %d, realtime %d"),
						Target, Age, Extent.X, Extent.Y, int32(Stage->Playing()), int32(Client->IsRealtime())));
				}
				StableFrames = SettleAttempts = 0;
				TArray<FColor> Pixels;
				// Slate writes X and Y only. The untouched Z is not part of a screenshot size.
				FIntVector Dimensions = FIntVector::ZeroValue;
				const bool bCaptured = FSlateApplication::Get().TakeScreenshot(Stage.ToSharedRef(), Pixels, Dimensions);
				const FIntPoint SizeXY(Dimensions.X, Dimensions.Y);
				Test.AddInfo(FString::Printf(TEXT("Paused %.3f s: age %.3f, paint %dx%d, readback %dx%d, pixels %d"),
					Target, Age, Extent.X, Extent.Y, SizeXY.X, SizeXY.Y, Pixels.Num()));
				if (!bCaptured || SizeXY.X <= 0 || SizeXY.Y <= 0 || Pixels.Num() < int64(SizeXY.X) * SizeXY.Y)
				{
					return Fail(TEXT("paused viewport readback failed"));
				}
				if (bBaseline)
				{
					Test.TestTrue(TEXT("temporary realtime override is active"), Client->HasRealtimeOverride(FText::FromString(RunId)));
					PausedSize = SizeXY;
					PausedPaintSize = Extent;
					PausedPixels = MoveTemp(Pixels);
					Stage->Seek(.22f);
					Test.TestTrue(TEXT("paused backward seek requests a redraw"), !Stage->Playing() && Client->IsRealtime());
					return Next(EPhase::BackgroundSeek, 24);
				}
				if (SizeXY != PausedSize || Extent != PausedPaintSize || Pixels.Num() != PausedPixels.Num())
				{
					return Fail(TEXT("paused seek changed the viewport geometry or readback size"));
				}
				int32 Changed = 0, Before = 0, After = 0;
				for (int32 I = 0; I < SizeXY.X * SizeXY.Y; ++I)
				{
					const FColor& A = PausedPixels[I];
					const FColor& B = Pixels[I];
					// Count bright warm particles, excluding the text, grid and blue wireframe.
					const bool bWarmA = A.R > 120 && A.R > A.B + 32;
					const bool bWarmB = B.R > 120 && B.R > B.B + 32;
					Before += bWarmA;
					After += bWarmB;
					Changed += (bWarmA || bWarmB) && FMath::Abs(int32(A.R) - int32(B.R)) > 32;
				}
				PausedPixels.Reset();
				Test.AddInfo(FString::Printf(TEXT("Paused seek age %.3f s, warm pixels %d -> %d, %d changed"), Age, Before, After, Changed));
				const int32 Minimum = FMath::Max(12, Pixels.Num() / 5000);
				Test.TestTrue(TEXT("both paused frames show particles"), Before >= Minimum && After >= Minimum);
				Test.TestTrue(TEXT("paused seek presents new particle pixels"), Changed >= Minimum);
				Test.TestTrue(TEXT("removed only test override"), Client->RemoveRealtimeOverride(FText::FromString(RunId)));
				Stage->Seek(.43f);
				return Next(EPhase::AssetCapture, 24);
			}

			if (Index < 2)
			{
				const int32 BurstCount = Original->GetExposedParameters().GetParameterValue<int32>(
					FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("User.Count")));
				Test.TestTrue(TEXT("re-simulation starts from an empty emitter"), Stage->Metrics().ToString().Contains(
					FString::Printf(TEXT("|   %d particles"), BurstCount)));
			}
			if (!Capture(Name)) { return Fail(TEXT("Slate capture failed")); }
			if (!Click(TEXT("ResetAll"))) { return Fail(TEXT("missing reset control")); }
			Test.TestEqual(TEXT("reset restores asset default"), Stage->Component()->GetOverrideParameters().GetParameterValue<float>(Size),
				Original->GetExposedParameters().GetParameterValue<float>(Size));
			Click(TEXT("Inspect"));
			Click(TEXT("Replay"));
			Test.TestTrue(TEXT("replaying from zero"), Stage->Playing() && Stage->Position() == 0.f);
			if (Index == 0)
			{
				if (!CheckSourceHistory()) { return Fail(TEXT("scope save, undo, redo or reload failed")); }
				FTuningParameter* Row = Session.Parameters.FindByPredicate([](const FTuningParameter& P) { return P.Name == TEXT("User.Size"); });
				if (!Row || Row->Value.IsEmpty()) { return Fail(TEXT("missing source parameter")); }
				Row->Value[0] += 2;
				FString Backup, Error;
				if (!Session.Apply(Original.Get(), Backup, Error)) { return Fail(Error); }
				Test.TestTrue(TEXT("backup exists"), FPaths::FileExists(Backup));
				Test.TestTrue(TEXT("parameter apply rebuilt the reviewed system"), !Original->GetOutermost()->IsDirty()
					&& Original->GetExposedParameters().GetParameterValue<float>(Size) == 9.f && FSourceWatcher::IsOwnWrite(Session.Source.Path));
				Test.TestFalse(TEXT("same preview cannot overwrite newer source"), Session.Apply(Original.Get(), Backup, Error));
			}
			if (Index == 1 && !CheckReviewedBuild()) { return Fail(TEXT("single-file review build failed")); }
			if (Index == Catalog.Num() - 1 && !CheckNativeReview(Stage.ToSharedRef()))
			{
				const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("ScopeDetails"), true));
				if (Details) { Test.AddError(Details->GetText().ToString()); }
				return Fail(TEXT("native scope review, draft or selected save failed"));
			}
			++Index;
			return Next(EPhase::SelectDraft, 12);
		}

	private:
		bool CheckScope(FName Button, const FString& Address, const FString& Expected)
		{
			if (!Click(Button)) { return false; }
			const auto Row = ScopeRow(Window, Address);
			if (Row) { Row->SimulateClick(); }
			const auto Problem = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("ScopeProblem"), true));
			if (Problem) { Test.AddError(Problem->GetText().ToString()); return false; }
			const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("ScopeDetails"), true));
			return Row && Details && Details->GetText().ToString().Contains(Expected)
				&& Details->GetText().ToString().Contains(TEXT("revision"));
		}

		bool CheckFieldSearch()
		{
			const auto Search = StaticCastSharedPtr<SSearchBox>(Find(Window, TEXT("FieldSearch"), true));
			const auto Count = StaticCastSharedPtr<STextBlock>(Find(Window, TEXT("FieldMatchCount"), true));
			if (!Search || !Count) { return false; }
			const FText Total = Count->GetText();
			Search->SetText(FText::FromString(TEXT("  warmuptime ")));
			const auto Name = StaticCastSharedPtr<STextBlock>(Find(Window, TEXT("FieldName"), true));
			const auto Value = StaticCastSharedPtr<STextBlock>(Find(Window, TEXT("FieldValue"), true));
			if (!Name || !Value || Name->GetText().ToString() != TEXT("WarmupTime") || Value->GetText().IsEmpty()
				|| Count->GetText().ToString() != TEXT("1") || Shown(TEXT("NoFieldMatches"))) { return false; }
			Search->SetText(FText::FromString(TEXT("missing_DreamFX_setting")));
			if (Shown(TEXT("FieldName")) || !Shown(TEXT("NoFieldMatches"))) { return false; }
			Search->SetText(FText::GetEmpty());
			return !Shown(TEXT("NoFieldMatches")) && Shown(TEXT("FieldName")) && Count->GetText().EqualTo(Total);
		}

		bool EnterValue(const FString& Value)
		{
			const auto Input = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("ScopeValue"), true));
			if (!Input) { return false; }
			Input->SetText(FText::FromString(Value));
			return Click(TEXT("PreviewValue"));
		}

		bool CheckLiteralReview()
		{
			if (!EnterValue(TEXT("User.Speed"))) { return false; }
			const auto Input = StaticCastSharedPtr<SEditableTextBox>(Find(Window, TEXT("ScopeValue"), true));
			Test.TestTrue(TEXT("invalid literal retained without review"), !Shown(TEXT("ReviewDiff"))
				&& Input && Input->GetText().ToString() == TEXT("User.Speed") && Session.Source.IsCurrent());
			if (!EnterValue(TEXT("9.25")) || !Click(TEXT("Language")) || !Click(TEXT("Language"))) { return false; }
			const auto Diff = StaticCastSharedPtr<STextBlock>(Find(Window, TEXT("ReviewDiff"), true));
			if (!Diff)
			{
				const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("ScopeDetails"), true));
				if (Details) { Test.AddError(Details->GetText().ToString()); }
				return false;
			}
			Test.TestEqual(TEXT("localized panel preserves reviewed difference"), Diff->GetText().ToString(), FString(TEXT("7.0   →   9.25")));
			Test.TestTrue(TEXT("review leaves source intact"), Session.Source.IsCurrent());
			if (!Shown(TEXT("ChangeSummary")) || Shown(TEXT("ScopeDetails")) || !Capture(TEXT("ReviewLiteral_") + RunId)
				|| !Click(TEXT("ProposalDetails")) || !Shown(TEXT("ScopeDetails")) || Shown(TEXT("ChangeSummary"))
				|| !Click(TEXT("ProposalDetails")) || !Shown(TEXT("ChangeSummary")) || !Shown(TEXT("ReviewDiff"))) { return false; }
			// SimulateClick calls the handler even if disabled. Guard both UI and dispatch.
			if (!Click(TEXT("PublishValue")) || !Session.Source.IsCurrent() || !Shown(TEXT("ReviewDiff"))) { return false; }
			return Click(TEXT("ReviseValue")) && !Shown(TEXT("ReviewDiff")) && Click(TEXT("DiscardValue"));
		}

		bool CheckSourceHistory()
		{
			if (!Click(TEXT("Review")) || !CheckScope(TEXT("SourceOutline"), TEXT("/user/Size"), TEXT("float Size = 7.0"))
				|| !EnterValue(TEXT("9.25")) || !Click(TEXT("PublishValue"))) { return false; }
			const FString Expected = Session.Source.Text.Replace(TEXT("float Size = 7.0"), TEXT("float Size = 9.25"), ESearchCase::CaseSensitive);
			auto Saved = [&]
			{
				FString Actual;
				return FFileHelper::LoadFileToString(Actual, *Session.Source.Path) && Actual.Equals(Expected, ESearchCase::CaseSensitive)
					&& !Session.Source.IsCurrent() && Shown(TEXT("UndoSource")) && Shown(TEXT("BuildSource")) && !Shown(TEXT("PublishValue"));
			};
			if (!Saved())
			{
				const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("ScopeDetails"), true));
				if (Details) { Test.AddError(Details->GetText().ToString()); }
				return false;
			}
			const auto Size = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Size"));
			Test.TestEqual(TEXT("source edit did not change the system"), Original->GetExposedParameters().GetParameterValue<float>(Size), 7.f);
			if (!Click(TEXT("UndoSource")) || !Session.Source.IsCurrent() || Shown(TEXT("BuildSource"))
				|| !Click(TEXT("RedoSource")) || !Saved() || !Click(TEXT("UndoSource")) || !Session.Source.IsCurrent()) { return false; }
			return Click(TEXT("Reload")) && !Shown(TEXT("RedoSource"))
				&& CheckScope(TEXT("SourceOutline"), TEXT("/user/Size"), TEXT("float Size = 7.0"))
				&& Click(TEXT("CloseReview"));
		}

		// The opt-in host owns both systems. Queue a real second source plus already-removed
		// paths to exercise the watcher's bulk threshold without creating more systems.
		bool CheckBuildIsolation(const FString& OtherFile, TFunctionRef<bool()> Build)
		{
			const int32 Limit = GetDefault<UDreamFXEditorSettings>()->BulkRebuildThreshold;
			if (Limit < 1 || Limit > 1024 || !FPaths::FileExists(OtherFile)) { return false; }
			int32 SelectedSaves = 0, OtherSaves = 0;
			const FDelegateHandle Observer = UPackage::PackageSavedWithContextEvent.AddLambda(
				[&](const FString&, UPackage* Package, FObjectPostSaveContext)
				{
					if (Package == Original->GetOutermost()) { ++SelectedSaves; }
					else if (Package && Package->GetName().EndsWith(RunId)) { ++OtherSaves; }
				});
			ON_SCOPE_EXIT { UPackage::PackageSavedWithContextEvent.Remove(Observer); };
			FSourceWatcher::QueueFile(OtherFile, false);
			for (int32 I = 0; I < Limit; ++I)
			{
				FSourceWatcher::QueueFile(OtherFile + FString::Printf(TEXT(".%d.removed.dfe"), I), false);
			}
			Test.AddExpectedMessagePlain(TEXT("source file(s) changed at once. Not building automatically"), ELogVerbosity::Display,
				EAutomationExpectedMessageFlags::Contains, 0);
			const bool bBuilt = Build();
			Test.TestTrue(TEXT("both explicit builds saved only the selected package immediately"), SelectedSaves == 2 && OtherSaves == 0);
			// A first pass can observe new directory events and restart the debounce interval.
			FSourceWatcher::FlushPending();
			FSourceWatcher::FlushPending();
			return bBuilt && SelectedSaves == 2 && OtherSaves == 0;
		}

		bool CheckReviewedBuild()
		{
			if (!Click(TEXT("Review"))) { return false; }
			UPackage* Package = Original->GetOutermost();
			const FString File = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
			const FMD5Hash Before = FMD5Hash::HashFile(*File);
			if (!Before.IsValid() || Package->IsDirty()) { return false; }
			auto Publish = [&]
			{
				return Click(TEXT("Reload")) && CheckScope(TEXT("SourceOutline"), TEXT("/user/Size"), TEXT("float Size = 8.0"))
					&& EnterValue(TEXT("9.25")) && Click(TEXT("PublishValue")) && Shown(TEXT("BuildSource"));
			};
			auto ReplaceFixture = [&](FReviewedSource& Reviewed, const FString& Text)
			{
				const FString Backup = FPaths::ProjectSavedDir() / TEXT("DreamFX/Workbench") /
					(FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".dfs.bak"));
				FString Error;
				if (!Reviewed.Save(Text, Backup, Error) || !Reviewed.Load(Session.Source.Path, Error) ||
					!Reviewed.Text.Equals(Text, ESearchCase::CaseSensitive)) { Test.AddError(Error); return false; }
				FSourceWatcher::IgnoreOwnWrite(Reviewed.Path, FOwnWriteLedger::HashBytes(Reviewed.Bytes));
				return true;
			};
			FReviewedSource Edited;
			FString Error;
			const FString OtherName = TEXT("NS_Redirected_") + RunId;
			const FString Redirect = TEXT("/Game/Effects/") + OtherName;
			if (FindPackage(nullptr, *Redirect) || FPackageName::DoesPackageExist(Redirect)
				|| !Publish() || !Edited.Load(Session.Source.Path, Error)) { return false; }
			const FString Changed = Edited.Text.Replace(*Original->GetName(), *OtherName, ESearchCase::CaseSensitive);
			if (Changed == Edited.Text || !ReplaceFixture(Edited, Changed) || !Click(TEXT("BuildSource"))) { return false; }
			Test.TestTrue(TEXT("changed destination rejected"), !Shown(TEXT("BuildComplete")) && !Shown(TEXT("BuildSource"))
				&& !FindPackage(nullptr, *Redirect) && !FPackageName::DoesPackageExist(Redirect)
				&& Edited.IsCurrent() && !Package->IsDirty() && FMD5Hash::HashFile(*File) == Before);
			if (!ReplaceFixture(Edited, Session.Source.Text) || !Publish() || !Edited.Load(Session.Source.Path, Error)
				|| Package->IsDirty()) { return false; }
			Package->SetDirtyFlag(true);
			const bool bClicked = Click(TEXT("BuildSource"));
			Test.TestTrue(TEXT("unsaved target blocks build and stays dirty"), bClicked && Package->IsDirty()
				&& !Shown(TEXT("BuildComplete")) && !Shown(TEXT("BuildSource")) && FMD5Hash::HashFile(*File) == Before);
			Package->SetDirtyFlag(false);
			if (!ReplaceFixture(Edited, Session.Source.Text) || !Publish()) { return false; }
			const FString Other = FDreamFXPaths::GetProjectSourceDirectory() / TEXT("Effects") /
				(FWorkbenchTemplates::All()[0].Name + TEXT("_") + RunId + TEXT(".dfs"));
			const auto Size = FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("User.Size"));
			if (!CheckBuildIsolation(Other, [&]
			{
				if (!Click(TEXT("BuildSource")) || !Shown(TEXT("BuildComplete"))
					|| Original->GetExposedParameters().GetParameterValue<float>(Size) != 9.25f) { return false; }
				Session.Read(Original.Get());
				FTuningParameter* Row = Session.Parameters.FindByPredicate([](const FTuningParameter& P) { return P.Name == TEXT("User.Size"); });
				if (!Row || Row->Value.Num() != 1) { return false; }
				Row->Value[0] = 9.75;
				FString Backup;
				if (!Session.Apply(Original.Get(), Backup, Error)) { Test.AddError(Error); return false; }
				return FPaths::FileExists(Backup) && FSourceWatcher::IsOwnWrite(Session.Source.Path);
			}))
			{
				const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("ScopeDetails"), true));
				if (Details) { Test.AddError(Details->GetText().ToString()); }
				return false;
			}
			return !Package->IsDirty() && Original->GetExposedParameters().GetParameterValue<float>(Size) == 9.75f
				&& Click(TEXT("Reload")) && Click(TEXT("CloseReview"));
		}

		// Check the Niagara parameter store directly, independent of the displayed review.
		static bool HasGravity(UNiagaraSystem* System, float Z)
		{
			if (!System || System->GetEmitterHandles().Num() != 1) { return false; }
			const auto* Data = System->GetEmitterHandles()[0].GetEmitterData();
			if (!Data || !Data->UpdateScriptProps.Script) { return false; }
			const auto& Store = Data->UpdateScriptProps.Script->RapidIterationParameters;
			for (const auto& Var : Store.ReadParameterVariables())
			{
				if (Var.GetName().ToString().EndsWith(TEXT(".Gravity"))
					&& Var.GetType() == FNiagaraTypeDefinition::GetVec3Def())
				{
					const uint8* Bytes = Store.GetParameterData(Var);
					const FVector3f Expected(0.f, 0.f, Z);
					return Bytes && FMemory::Memcmp(Bytes, &Expected, sizeof(Expected)) == 0;
				}
			}
			return false;
		}

		bool CheckNativeReview(const TSharedRef<SDreamFXPreview>& Stage)
		{
			const auto Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
			if (!Plugin) { return false; }
			FGenerateOptions Options;
			Options.bTemplatePreview = true;
			Options.bSave = false;
			FDiagnosticSink Diagnostics;
			const auto Built = FGenerator::GenerateFromFile(Plugin->GetBaseDir() / TEXT("DreamSource/FX/CheatSheet/NS_CheatSheetSparks.dfs"),
				Options, Diagnostics);
			if (!Built.bSucceeded || !Built.System || Diagnostics.HasErrors()) { Test.AddError(Diagnostics.FormatAll()); return false; }
			const FString Name = TEXT("NS_Review_") + RunId;
			const FString Path = TEXT("/Game/Effects/") + Name;
			const FString File = FPackageName::LongPackageNameToFilename(Path, FPackageName::GetAssetPackageExtension());
			if (FindPackage(nullptr, *Path) || FPackageName::DoesPackageExist(Path) || FPaths::FileExists(File)) { return false; }
			UPackage* Package = CreatePackage(*Path);
			Package->MarkAsFullyLoaded();
			TStrongObjectPtr<UNiagaraSystem> System(DuplicateObject<UNiagaraSystem>(Built.System, Package, FName(*Name)));
			if (!System) { return false; }
			System->ClearFlags(RF_Transient);
			System->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
			FProvenance::Clear(System.Get());
			System->SetBakeOutRapidIterationOnCook(false);
			FCompileStateInfo State;
			TArray<FString> Issues;
			FNiagaraAdapter::RequestCompileAsync(System.Get(), true);
			if (!FNiagaraAdapter::WaitAndCollect(System.Get(), false, State, Issues) || FPaths::FileExists(File)
				|| !FNiagaraAdapter::SaveSystem(System.Get(), Issues))
			{
				Test.AddError(TEXT("Cannot create native test asset. ") + FString::Join(Issues, TEXT(", ")));
				return false;
			}
			const FMD5Hash Before = FMD5Hash::HashFile(*File);
			if (!Before.IsValid() || !HasGravity(System.Get(), -680.f)) { return false; }
			Test.AddInfo(TEXT("Native workbench fixture: ") + File);
			FDreamFXWorkbench::Open(System.Get());
			if (!Click(TEXT("Review"))) { return false; }
			const auto Request = MakeShared<FJsonObject>();
			Request->SetStringField(TEXT("action"), TEXT("readScope"));
			Request->SetStringField(TEXT("asset"), System->GetPathName());
			Request->SetStringField(TEXT("scope"), TEXT("Gravity"));
			const auto Read = MakeShared<FJsonObject>();
			FString Error;
			if (!RunNativeAction(Request, Read, Error)) { Test.AddError(Error); return false; }
			const FString Address = Read->GetStringField(TEXT("scope"));
			auto SelectGravity = [&]
			{
				if (!Click(TEXT("AssetOutline"))) { return false; }
				for (int32 Page = 0; Page < 16; ++Page)
				{
					if (const auto Row = ScopeRow(Window, Address))
					{
						Row->SimulateClick();
						return Shown(TEXT("ScopeValue"));
					}
					const auto More = Find(Window, TEXT("NextScopes"), true);
					if (!More || !More->IsEnabled() || !Click(TEXT("NextScopes"))) { break; }
				}
				return false;
			};
			if (!SelectGravity() || !EnterValue(TEXT("(0, 0, -450)")) || !Click(TEXT("PublishValue"))) { return false; }
			Test.TestTrue(TEXT("draft is private"), HasGravity(Stage->Component()->GetAsset(), -450.f) && HasGravity(System.Get(), -680.f)
				&& !Shown(TEXT("SaveNative")) && !Package->IsDirty() && FMD5Hash::HashFile(*File) == Before);
			if (!Click(TEXT("Reload")) || !HasGravity(Stage->Component()->GetAsset(), -680.f) || !SelectGravity()) { return false; }
			const auto Native = StaticCastSharedPtr<SCheckBox>(Find(Window, TEXT("NativeTransaction"), true));
			if (!Native || Native->IsChecked()) { return false; }
			Native->ToggleCheckedState();
			if (!EnterValue(TEXT("(0, 0, -530)")) || !Click(TEXT("PublishValue"))) { return false; }
			Test.TestTrue(TEXT("native apply is memory only"), Package->IsDirty() && FMD5Hash::HashFile(*File) == Before
				&& HasGravity(System.Get(), -530.f) && !Shown(TEXT("PublishValue")));
			if (!Click(TEXT("SaveNative"))) { return false; }
			const FMD5Hash Saved = FMD5Hash::HashFile(*File);
			return !Shown(TEXT("SaveNative")) && Saved.IsValid() && !(Saved == Before) && !Package->IsDirty()
				&& HasGravity(System.Get(), -530.f) && Click(TEXT("Reload")) && HasGravity(Stage->Component()->GetAsset(), -530.f);
		}

		bool CheckCompilation(bool bStrict)
		{
			if (!Click(bStrict ? TEXT("StrictGpu") : TEXT("CompileCopy"))) { return false; }
			const auto Details = StaticCastSharedPtr<SMultiLineEditableTextBox>(Find(Window, TEXT("CheckDetails"), true));
			TSharedPtr<FJsonObject> Report;
			if (!Details || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Details->GetText().ToString()), Report) || !Report)
			{
				return false;
			}
			Test.AddInfo(Details->GetText().ToString());
			return Report->GetBoolField(TEXT("strictGpu")) == bStrict && Report->GetBoolField(TEXT("succeeded")) == !bStrict
				&& Report->GetStringField(TEXT("cpuVm")) == TEXT("Passed")
				&& Report->GetStringField(TEXT("gpuTranslation")) == TEXT("NotApplicable")
				&& Report->GetStringField(TEXT("shaderMap")) == TEXT("NotApplicable")
				&& Report->GetStringField(TEXT("frame")) == TEXT("NotRun");
		}

		bool Next(EPhase InPhase, int32 Frames = 4)
		{
			Phase = InPhase;
			Wait = Frames;
			return false;
		}

		bool Shown(FName Tag) const { return Find(Window, Tag, true).IsValid(); }

		void CheckDraft(const TSharedRef<SDreamFXPreview>& Stage, float Target)
		{
			// A successful seek request does not prove that the viewport has actually presented the effect.
			const auto Controller = Stage->Component()->GetSystemInstanceController();
			const float Age = Controller && Controller->IsValid() && Controller->IsSolo() ? Controller->GetAge() : -1.f;
			Test.TestTrue(TEXT("Niagara reached the draft time"), FMath::Abs(Target - Age) <= 1.f/60.f + .0001f);
			TArray<FColor> Pixels;
			FIntVector Dims;
			if (!FSlateApplication::Get().TakeScreenshot(Stage, Pixels, Dims) || Pixels.Num() < Dims.X * Dims.Y)
			{
				Test.AddError(TEXT("draft viewport readback failed"));
				return;
			}
			FIntPoint Lo(Dims.X, Dims.Y), Hi(-1, -1);
			int32 Lit = 0;
			for (int32 Y = 0; Y < Dims.Y; ++Y)
			{
				for (int32 X = 0; X < Dims.X; ++X)
				{
					// Disregard neutral text and the dark studio field. All three templates have bright chromatic cores.
					const FColor& P = Pixels[Y * Dims.X + X];
					const uint8 Peak = FMath::Max3(P.R, P.G, P.B);
					if (Peak <= 110 || Peak - FMath::Min3(P.R, P.G, P.B) <= 36) { continue; }
					++Lit;
					Lo.X = FMath::Min(Lo.X, X);
					Lo.Y = FMath::Min(Lo.Y, Y);
					Hi.X = FMath::Max(Hi.X, X);
					Hi.Y = FMath::Max(Hi.Y, Y);
				}
			}
			Test.AddInfo(FString::Printf(TEXT("Draft %d at %.3f s (target %.3f), extent %s, viewport %d x %d, %d lit pixels, box %d %d %d %d"),
				Index, Age, Target, *Stage->Component()->Bounds.BoxExtent.ToString(), Dims.X, Dims.Y, Lit, Lo.X, Lo.Y, Hi.X, Hi.Y));
			Test.TestTrue(TEXT("draft has a visible, well-sized silhouette"), Lit >= Dims.X * Dims.Y / 1000
				&& Hi.X - Lo.X >= Dims.X / 5 && Hi.Y - Lo.Y >= Dims.Y / 6);
		}

		bool Capture(const FString& Name)
		{
			TArray<FColor> Pixels;
			FIntVector Dims;
			if (!FSlateApplication::Get().TakeScreenshot(Window, Pixels, Dims) || Pixels.IsEmpty()) { return false; }
			for (FColor& Pixel : Pixels) { Pixel.A = 255; }
			TArray64<uint8> PNG;
			FImageUtils::PNGCompressImageArray(Dims.X, Dims.Y, Pixels, PNG);
			const FString Output = FPaths::ProjectSavedDir() / TEXT("DreamFX/Workbench") / (Name + TEXT(".png"));
			if (!Test.TestTrue(TEXT("save PNG"), FFileHelper::SaveArrayToFile(PNG, *Output))) { return false; }
			Test.AddInfo(TEXT("Capture: ") + Output);
			return true;
		}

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
				// The next simulated click can arrive in this same update. Resolve the side-panel
				// visibility bindings before testing the new subtree.
				if (Tag == TEXT("Review") || Tag == TEXT("CloseReview")) { Window->GetContent()->SlatePrepass(1.f); }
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
		EPhase Phase = EPhase::SelectDraft;
		TArray<FColor> PausedPixels;
		FIntPoint PausedSize = FIntPoint::ZeroValue;
		FIntPoint PausedPaintSize = FIntPoint::ZeroValue;
		FIntPoint LastPaintSize = FIntPoint::ZeroValue;
		int32 StableFrames = 0;
		int32 SettleAttempts = 0;
		FString SuggestedName;
		float DraftSpeed = 0.f;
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
