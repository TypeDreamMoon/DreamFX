#include "Commandlet/DreamFXCaptureCommandlet.h"

#include "Commandlet/DreamFXCaptureSettings.h"
#include "Commandlet/DreamFXCapturePass.h"
#include "Algo/Count.h"
#include "AssetCompilingManager.h"
#include "CanvasTypes.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "DynamicRHI.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Engine/World.h"
#include "EngineModule.h"
#include "FXSystem.h"
#include "ImageUtils.h"
#include "LegacyScreenPercentageDriver.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/FileHelper.h"
#include "Misc/FeedbackContext.h"
#include "Misc/PackageName.h"
#include "NiagaraComponent.h"
#include "NiagaraEmitter.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraSystem.h"
#include "NiagaraEmitterInstance.h"
#include "NiagaraSceneProxy.h"
#include "NiagaraSystemRenderData.h"
#include "NiagaraSystemInstanceController.h"
#include "PreviewScene.h"
#include "RendererInterface.h"
#include "RenderingThread.h"
#include "SceneView.h"
#include "Serialization/JsonSerializer.h"
#include "ShaderCompiler.h"
#include "TextureResource.h"

DEFINE_LOG_CATEGORY_STATIC(LogDreamFXCapture, Log, All);

namespace UE::DreamFX::Capture
{
	// Some source engines request both legacy atlases lazily, either during startup
	// or on the first draw. The test host explicitly opts out of those assets.
	static bool IsDisabledAtlasDiagnostic(const FString& Message)
	{
		if (!Message.Contains(TEXT("LogMoonToonRampAtlas: Error: MoonToon: Can Not Load Global")))
		{
			return false;
		}
		for (const TCHAR* Key : {TEXT("GlobalDiffuseColorRampAtlas"), TEXT("GlobalSpecularColorRampAtlas")})
		{
			FString Value;
			if (Message.Contains(FString(Key) + TEXT("!"))
				&& GConfig->GetString(TEXT("/Script/Engine.MoonToonSettings"), Key, Value, GEngineIni)
				&& Value.Equals(TEXT("None"), ESearchCase::IgnoreCase))
			{
				return true;
			}
		}
		return false;
	}

	bool CheckCaptureDiagnostics(int32 StartupErrors, int32 StartupWarnings, FJsonObject& Report, FString& Error)
	{
		Report.SetNumberField(TEXT("startupErrors"), StartupErrors);
		TArray<FString> Errors;
		GWarn->GetErrors(Errors);
		const int32 Ignored = static_cast<int32>(Algo::CountIf(Errors, UE::DreamFX::Capture::IsDisabledAtlasDiagnostic));
		Report.SetNumberField(TEXT("ignoredAtlasErrors"), Ignored);
		if (Ignored > 0)
		{
			UE_LOG(LogDreamFXCapture, Warning, TEXT("Excluded %d missing MoonToon atlas error(s) for slots explicitly set to None."), Ignored);
		}
		const bool bDisabledOnly = Ignored > 0 && Ignored == Errors.Num();
		if (Error.IsEmpty() && Errors.Num() > Ignored)
		{
			Error = TEXT("Engine errors occurred during startup or capture. Inspect the log.");
		}
		// Unreal reports some broken references and material substitutions as warnings.
		// An image containing a fallback shader is not a valid visual baseline.
		TArray<FString> Warnings;
		GWarn->GetWarnings(Warnings);
		for (int32 Index = StartupWarnings; Error.IsEmpty() && Index < Warnings.Num(); ++Index)
		{
			const FString& Warning = Warnings[Index];
			if (Warning.Contains(TEXT("Default Material will be used"))
				|| Warning.Contains(TEXT("will use the default material"))
				|| Warning.Contains(TEXT("Failed to compile Material"))
				|| Warning.Contains(TEXT("Failed to load"))
				|| Warning.Contains(TEXT("Failed to find object"))
				|| Warning.Contains(TEXT("Can't find file")))
			{
				Error = TEXT("A dependency failed to load or a material fell back to the default. Inspect the log.");
			}
		}
		return bDisabledOnly;
	}

	static void Render(UWorld& World, FTextureRenderTargetResource& Target, const FSettings& Settings, int32 Tick)
	{
		// A scene capture view disables Niagara GPU updates. Use a regular perspective view
		// for every tick, including the ones skipped by Stride and Warmup.
		const FGameTime Time = FGameTime::CreateUndilated(Settings.Step * Tick, float(Settings.Step));
		FCanvas Canvas(&Target, nullptr, Time, World.GetFeatureLevel());
		FEngineShowFlags Flags(ESFIM_Game);
		Flags.SetPostProcessing(false);
		Flags.SetEyeAdaptation(false);
		Flags.SetMotionBlur(false);
		Flags.SetAntiAliasing(false);
		Flags.SetScreenPercentage(false);
		Flags.SetAtmosphere(false);
		Flags.SetFog(false);
		FSceneViewFamilyContext Family(FSceneViewFamily::ConstructionValues(&Target, World.Scene, Flags)
			.SetTime(Time).SetRealtimeUpdate(true));
		Family.SetScreenPercentageInterface(new FLegacyScreenPercentageDriver(Family, 1.f));

		const FRotator Rotation(Settings.Pitch, Settings.Yaw, 0);
		FSceneViewInitOptions Options;
		Options.ViewFamily = &Family;
		Options.SetViewRectangle(FIntRect(0, 0, Settings.Width, Settings.Height));
		Options.ViewOrigin = Settings.Center - Rotation.Vector() * Settings.Distance;
		Options.ViewRotationMatrix = FInverseRotationMatrix(Rotation) * FMatrix(
			FPlane(0, 0, 1, 0), FPlane(1, 0, 0, 0), FPlane(0, 1, 0, 0), FPlane(0, 0, 0, 1));
		Options.ProjectionMatrix = FReversedZPerspectiveMatrix(
			FMath::DegreesToRadians(Settings.FOV * 0.5), Settings.Width, Settings.Height, 1.0);
		Options.BackgroundColor = FLinearColor::FromSRGBColor(FColor::FromHex(Settings.Background));

		FSceneView* View = new FSceneView(Options);
		Family.Views.Add(View);
		View->StartFinalPostprocessSettings(Options.ViewOrigin);
		View->FinalPostProcessSettings.AutoExposureMethod = AEM_Manual;
		View->FinalPostProcessSettings.AutoExposureBias = 0.f;
		View->FinalPostProcessSettings.AutoExposureApplyPhysicalCameraExposure = false;
		View->EndFinalPostprocessSettings(Options);
		GetRendererModule().BeginRenderingViewFamily(&Canvas, &Family);
		Canvas.Flush_GameThread();
		FlushRenderingCommands();
	}

	static int32 CountVisiblePixels(TArray<FColor>& Pixels, const TArray<FColor>& Empty)
	{
		int32 Count = 0;
		for (int32 Index = 0; Index < Pixels.Num(); ++Index)
		{
			FColor& Pixel = Pixels[Index];
			Pixel.A = 255;
			const FColor Clear = Empty[Index];
			// Ignore sub-visible dithering in the renderer. Coverage is RGB only.
			if (FMath::Abs(Pixel.R - Clear.R) > 2 || FMath::Abs(Pixel.G - Clear.G) > 2 || FMath::Abs(Pixel.B - Clear.B) > 2)
			{
				++Count;
			}
		}
		return Count;
	}

	static FString Run(const FSettings& Settings, const FString& Directory, FJsonObject& Report,
		TArray<TSharedPtr<FJsonValue>>& Frames)
	{
		if (!GIsClient || !IsAllowCommandletRendering() || !FApp::CanEverRender() || GUsingNullRHI || !GDynamicRHI)
		{
			return TEXT("A rendering RHI is required. Use -AllowCommandletRendering -RenderOffscreen without -NullRHI.");
		}
		FString Object = Settings.Asset;
		if (!Object.Contains(TEXT(".")))
		{
			Object += TEXT(".") + FPackageName::GetLongPackageAssetName(Object);
		}
		TStrongObjectPtr<UNiagaraSystem> System(LoadObject<UNiagaraSystem>(nullptr, *Object));
		if (!System.IsValid())
		{
			return FString::Printf(TEXT("Cannot load Niagara system %s. Build the source first."), *Object);
		}
		return RenderPass(System.Get(), Settings, Directory, Report, Frames, nullptr);
	}

	FString RenderPass(UNiagaraSystem* InSystem, const FSettings& Settings, const FString& Directory,
		FJsonObject& Report, TArray<TSharedPtr<FJsonValue>>& Frames, TArray<TArray<FColor>>* Samples)
	{
		const bool bCommandlet = IsRunningCommandlet();
		if (!IsInGameThread() || !IsValid(InSystem) || !Frames.IsEmpty() || !FApp::CanEverRender() || !GDynamicRHI
			|| GUsingNullRHI || (bCommandlet && (!GIsClient || !IsAllowCommandletRendering())))
		{
			return TEXT("A valid system and a rendering RHI are required.");
		}
		TStrongObjectPtr<UNiagaraSystem> System(InSystem);
		bool bHasGPU = false;
		bool bDeterministic = System->NeedsDeterminism() || Settings.Seed.IsSet();
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			if (Handle.GetIsEnabled())
			{
				const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
				bHasGPU |= Data && Data->SimTarget == ENiagaraSimTarget::GPUComputeSim;
				bDeterministic &= Data && Data->bDeterminism;
			}
		}
		Report.SetBoolField(TEXT("hasGpuEmitters"), bHasGPU);
		if (bHasGPU && !bCommandlet)
		{
			// An editor owns an in-progress RHI frame. GPU simulation needs a real
			// begin/end pair per tick, which the synchronous editor protocol cannot drive.
			return TEXT("GPU capture requires the offscreen commandlet. Use native -RenderNative on a closed host.");
		}
		Report.SetBoolField(TEXT("deterministic"), bDeterministic);
		if (Settings.Seed.IsSet())
		{
			// The commandlet owns its process. Live callers supply a private duplicate.
			FBoolProperty* Property = FindFProperty<FBoolProperty>(UNiagaraSystem::StaticClass(), TEXT("bDeterminism"));
			if (!Property)
			{
				return TEXT("This engine does not expose Niagara system determinism.");
			}
			Property->SetPropertyValue_InContainer(System.Get(), true);
		}
		System->WaitForCompilationComplete(true, false);
		if (bCommandlet) { FAssetCompilingManager::Get().FinishAllCompilation(); }
		if (!System->IsReadyToRun() || !System->IsValid())
		{
			return TEXT("Niagara system is invalid or compilation is incomplete.");
		}

		// Keep a key and a weaker fill on the camera side for lit mesh particles.
		FPreviewScene Preview(FPreviewScene::ConstructionValues().SetTransactional(false)
			.SetLightRotation(FRotator(Settings.Pitch - 24, Settings.Yaw - 32, 0)));
		UWorld* World = Preview.GetWorld();
		if (!World || !World->Scene || !World->Scene->GetRenderScene())
		{
			return TEXT("No render scene is available.");
		}
		UDirectionalLightComponent* Fill = NewObject<UDirectionalLightComponent>(World);
		Fill->SetMobility(EComponentMobility::Movable);
		Fill->SetCastShadows(false);
		Fill->SetIntensity(1.2f);
		Preview.AddComponent(Fill, FTransform(FRotator(Settings.Pitch + 26, Settings.Yaw + 58, 0)));

		// UWorld::CreateFXSystem skips commandlets even with -AllowCommandletRendering.
		// Attach the normal FX subsystem to our private world. CleanupWorld releases it.
		if (!World->FXSystem)
		{
			World->FXSystem = FFXSystemInterface::Create(World->GetFeatureLevel(), World->Scene);
		}
		if (bHasGPU && !FNiagaraGpuComputeDispatchInterface::Get(World))
		{
			return TEXT("No Niagara GPU dispatch interface is available.");
		}
		TStrongObjectPtr<UTextureRenderTarget2D> Texture(NewObject<UTextureRenderTarget2D>());
		// The sRGB target encodes linear colour on write. Keep the view's gamma pass
		// at unity so it does not encode the same pixels a second time.
		Texture->TargetGamma = 1.f;
		Texture->InitCustomFormat(Settings.Width, Settings.Height, PF_B8G8R8A8, false);
		Texture->UpdateResourceImmediate(true);
		FTextureRenderTargetResource* Target = Texture->GameThread_GetRenderTargetResource();
		if (!Target)
		{
			return TEXT("Cannot allocate render target.");
		}
		// The editor has already started its own view family and render frame. A
		// private CPU capture can submit independently without ending that frame.
		USceneCaptureComponent2D* Camera = nullptr;
		if (!bCommandlet)
		{
			Camera = NewObject<USceneCaptureComponent2D>(World, NAME_None, RF_Transient);
			Camera->bCaptureEveryFrame = Camera->bCaptureOnMovement = false;
			Camera->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
			Camera->TextureTarget = Texture.Get();
			Camera->FOVAngle = float(Settings.FOV);
			Camera->ShowFlags.SetPostProcessing(false);
			Camera->ShowFlags.SetEyeAdaptation(false);
			Camera->ShowFlags.SetAntiAliasing(false);
			Camera->ShowFlags.SetMotionBlur(false);
			Camera->ShowFlags.SetFog(false);
			Camera->ShowFlags.SetAtmosphere(false);
			Camera->ShowFlags.SetParticles(true);
			Camera->ShowFlags.SetNiagara(true);
			const FRotator Rotation(Settings.Pitch, Settings.Yaw, 0);
			Preview.AddComponent(Camera, FTransform(Rotation, Settings.Center - Rotation.Vector() * Settings.Distance));
		}
		Report.SetStringField(TEXT("view"), Camera ? TEXT("editorCapture") : TEXT("offscreen"));
		auto Draw = [&](int32 Tick)
		{
			if (Camera)
			{
				Camera->CaptureScene();
				FlushRenderingCommands();
			}
			else { Render(*World, *Target, Settings, Tick); }
		};
		TArray<FColor> Empty;
		Draw(0);
		if (!Target->ReadPixels(Empty) || Empty.Num() != Settings.Width * Settings.Height)
		{
			return TEXT("Cannot read the empty reference frame.");
		}

		const FColor Background = Empty[(Settings.Height / 2) * Settings.Width + Settings.Width / 2];
		Report.SetArrayField(TEXT("backgroundRgb"), {MakeShared<FJsonValueNumber>(Background.R),
			MakeShared<FJsonValueNumber>(Background.G), MakeShared<FJsonValueNumber>(Background.B)});

		UNiagaraComponent* Component = NewObject<UNiagaraComponent>(World);
		Component->SetAutoActivate(false);
		Component->SetForceSolo(true);
		Component->SetAllowScalability(false);
		Component->SetAsset(System.Get());
		Component->SetRandomSeedOffset(Settings.Seed.Get(0));
		Preview.AddComponent(Component, FTransform::Identity);
		Component->Activate(true);
		// Loading a renderer from a private copy can trigger material work on the
		// first preview even after the system VM is ready.
		FAssetCompilingManager::Get().FinishAllCompilation();
		if (GShaderCompilingManager)
		{
			GShaderCompilingManager->FinishAllCompilation();
		}
		if (!Component->IsActive())
		{
			return TEXT("Niagara system did not activate.");
		}

		if (!bCommandlet)
		{
			// The component was registered while inactive. In a running editor its
			// deferred proxy may otherwise arrive after this synchronous inspection.
			World->SendAllEndOfFrameUpdates();
			if (!Component->GetSceneProxy()) { Component->RecreateRenderState_Concurrent(); }
			FlushRenderingCommands();
		}

		bool bAnyVisible = false;
		for (int32 Tick = 1; Tick <= Settings.TickForFrame(Settings.Frames - 1); ++Tick)
		{
			// Tick only the preview world. TickEngine also ticks unrelated editor tools,
			// which can try to access an absent Slate application during commandlets.
			if (bCommandlet)
			{
				FApp::SetDeltaTime(Settings.Step);
				++GFrameCounter;
				ENQUEUE_RENDER_COMMAND(DreamFXBeginFrame)([](FRHICommandListImmediate& RHICmdList)
				{
					++GFrameNumberRenderThread;
					FCoreDelegates::OnBeginFrameRT.Broadcast();
				});
			}
			if (bCommandlet)
			{
				World->Tick(LEVELTICK_All, float(Settings.Step));
			}
			else if (Component->IsActive())
			{
				// The live endpoint runs inside one engine frame. Only drive the solo
				// component. Repeated world ticks can otherwise share a frame and stall.
				Component->AdvanceSimulation(1, float(Settings.Step));
				const auto Controller = Component->GetSystemInstanceController();
				if (Controller && Controller->IsValid() && Controller->IsSolo())
				{
					Controller->WaitForConcurrentTickAndFinalize();
				}
				if (!Component->GetSceneProxy() && Component->IsActive()) { Component->RecreateRenderState_Concurrent(); }
				Component->MarkRenderDynamicDataDirty();
				Component->MarkRenderTransformDirty();
			}
			World->SendAllEndOfFrameUpdates();
			// A mesh renderer may request its material usage permutation only when
			// the first particles spawn. Do not record the temporary fallback.
			if (GShaderCompilingManager && (Tick == 1 || GShaderCompilingManager->IsCompiling()))
			{
				GShaderCompilingManager->FinishAllCompilation();
			}
			Draw(Tick);
			if (bCommandlet)
			{
				ENQUEUE_RENDER_COMMAND(DreamFXEndFrame)([](FRHICommandListImmediate& RHICmdList)
				{
					FCoreDelegates::OnEndFrameRT.Broadcast();
					RHICmdList.EndFrame();
				});
			}
			if (Tick != Settings.TickForFrame(Frames.Num()))
			{
				continue;
			}

			TArray<FColor> Pixels;
			if (!Target->ReadPixels(Pixels) || Pixels.Num() != Empty.Num())
			{
				return TEXT("Failed to read render target.");
			}
			const int32 Count = CountVisiblePixels(Pixels, Empty);
			bAnyVisible |= Count > 0;
			const FString File = FString::Printf(TEXT("frame_%04d.png"), Frames.Num());
			if (!Directory.IsEmpty())
			{
				TArray64<uint8> PNG;
				FImageUtils::PNGCompressImageArray(Settings.Width, Settings.Height, Pixels, PNG);
				if (PNG.IsEmpty() || !FFileHelper::SaveArrayToFile(PNG, *(Directory / File)))
				{
					return TEXT("Cannot save ") + File;
				}
			}
			if (Samples) { Samples->Add(MoveTemp(Pixels)); }
			TSharedRef<FJsonObject> Frame = MakeShared<FJsonObject>();
			Frame->SetNumberField(TEXT("index"), Frames.Num());
			Frame->SetNumberField(TEXT("time"), Tick * Settings.Step);
			if (!Directory.IsEmpty()) { Frame->SetStringField(TEXT("file"), File); }
			Frame->SetNumberField(TEXT("changedPixels"), Count);
			if (Samples && !bHasGPU)
			{
				const auto Controller = Component->GetSystemInstanceController();
				if (Controller && Controller->IsValid() && Controller->IsSolo())
				{
					Controller->WaitForConcurrentTickAndFinalize();
					if (Controller->IsValid() && Controller->IsSolo())
					{
						if (const auto* Instance = Controller->GetSoloSystemInstance())
						{
							int32 Alive = 0;
							for (const auto& Emitter : Instance->GetEmitters()) { Alive += Emitter->GetNumParticles(); }
							Frame->SetNumberField(TEXT("age"), Instance->GetAge());
							Frame->SetNumberField(TEXT("particles"), Alive);
							auto* Proxy = static_cast<FNiagaraSceneProxy*>(Component->GetSceneProxy());
							const FNiagaraSystemRenderData* Data = Proxy ? Proxy->GetSystemRenderData() : nullptr;
							if (!Count && Alive > 0 && !Frames.Num())
							{
								UE_LOG(LogDreamFXCapture, Display, TEXT("No visible pixels at age %.3f. Particles %d, proxy %d, renderers %d, enabled %d, bounds %s"),
									Instance->GetAge(), Alive, Proxy != nullptr, System->GetRendererDrawOrder().Num(),
									Data && Data->IsRenderingEnabled_GT(), *Component->Bounds.ToString());
							}
						}
					}
				}
			}
			Frame->SetBoolField(TEXT("blank"), Count == 0);
			Frames.Add(MakeShared<FJsonValueObject>(Frame));
			if (!Directory.IsEmpty()) { UE_LOG(LogDreamFXCapture, Display, TEXT("%s at %.6fs: %d visible pixels"), *File, Tick * Settings.Step, Count); }
		}
		return bAnyVisible ? FString() : TEXT("Every frame is blank. Check framing, simulation time and renderer support.");
	}
}

UDreamFXCaptureCommandlet::UDreamFXCaptureCommandlet()
{
	IsClient = true;
	IsServer = false;
	IsEditor = true;
	LogToConsole = true;
}

int32 UDreamFXCaptureCommandlet::Main(const FString& Params)
{
	const int32 StartupErrors = GWarn->GetNumErrors();
	const int32 StartupWarnings = GWarn->GetNumWarnings();
	TArray<FString> Tokens, Switches;
	TMap<FString, FString> RawArgs, Args;
	ParseCommandLine(*Params, Tokens, Switches, RawArgs);
	for (const auto& Pair : RawArgs)
	{
		Args.Add(Pair.Key.ToLower(), Pair.Value);
	}
	FString Directory = Args.FindRef(TEXT("outdir"));
	if (Directory.IsEmpty())
	{
		UE_LOG(LogDreamFXCapture, Error, TEXT("Expected -OutDir=<new output directory>."));
		return 1;
	}
	Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectDir(), Directory);
	const FString Path = Directory / TEXT("capture.json");
	TArray<FString> Existing;
	IFileManager::Get().FindFiles(Existing, *(Directory / TEXT("frame_*.png")), true, false);
	if (!Existing.IsEmpty() || FPaths::FileExists(Path) || !IFileManager::Get().MakeDirectory(*Directory, true))
	{
		UE_LOG(LogDreamFXCapture, Error, TEXT("Output directory is unavailable or already contains a capture: %s"), *Directory);
		return 1;
	}

	UE::DreamFX::Capture::FSettings Settings;
	TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> Frames;
	Report->SetNumberField(TEXT("version"), 1);
	Report->SetStringField(TEXT("rhi"), GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None"));
	Report->SetStringField(TEXT("gpu"), GRHIAdapterName);
	FString Error = Settings.Parse(Args);
	if (Error.IsEmpty())
	{
		Settings.Describe(*Report);
		Error = UE::DreamFX::Capture::Run(Settings, Directory, *Report, Frames);
	}
	UseCommandletResultAsExitCode = UE::DreamFX::Capture::CheckCaptureDiagnostics(StartupErrors, StartupWarnings, *Report, Error);
	Report->SetBoolField(TEXT("ok"), Error.IsEmpty());
	Report->SetStringField(TEXT("error"), Error);
	Report->SetArrayField(TEXT("frames"), Frames);
	FString Json;
	if (!FJsonSerializer::Serialize(Report, TJsonWriterFactory<>::Create(&Json))
		|| !FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
	{
		UE_LOG(LogDreamFXCapture, Error, TEXT("Cannot write %s"), *Path);
		return 1;
	}
	if (!Error.IsEmpty())
	{
		UE_LOG(LogDreamFXCapture, Error, TEXT("%s"), *Error);
		return 1;
	}
	UE_LOG(LogDreamFXCapture, Display, TEXT("Saved %s"), *Path);
	return 0;
}
