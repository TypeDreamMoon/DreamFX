#include "Adapter/DreamFXCompileValidation.h"

#include "AssetCompilingManager.h"
#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "Materials/MaterialInterface.h"
#include "MaterialShared.h"
#include "Misc/App.h"
#include "Misc/EngineVersionComparison.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraRendererProperties.h"
#include "NiagaraScript.h"
#include "NiagaraShared.h"
#include "NiagaraSystem.h"
#include "RHIStrings.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
#include "Misc/ScopeExit.h"
#include "NiagaraModule.h"
#include "NiagaraShaderCompilationManager.h"
#include "RenderingThread.h"
#include "ShaderCompiler.h"
#include "ShaderCompilerCore.h"
#endif

namespace UE::DreamFX::Editor
{
	namespace CompileValidation
	{
		const TCHAR* Name(ECompileCheck State)
		{
			switch (State)
			{
			case ECompileCheck::Passed: return TEXT("Passed");
			case ECompileCheck::Failed: return TEXT("Failed");
			case ECompileCheck::Pending: return TEXT("Pending");
			case ECompileCheck::TimedOut: return TEXT("TimedOut");
			case ECompileCheck::NotApplicable: return TEXT("NotApplicable");
			case ECompileCheck::Unavailable: return TEXT("Unavailable");
			default: return TEXT("NotRun");
			}
		}

		bool IsCompiled(ENiagaraScriptCompileStatus Status)
		{
			return Status == ENiagaraScriptCompileStatus::NCS_UpToDate
				|| Status == ENiagaraScriptCompileStatus::NCS_UpToDateWithWarnings
				|| Status == ENiagaraScriptCompileStatus::NCS_ComputeUpToDateWithWarnings;
		}

		bool IsGpu(const FVersionedNiagaraEmitterData* Data)
		{
			return Data && Data->SimTarget == ENiagaraSimTarget::GPUComputeSim;
		}

		bool HasPendingShaders(UNiagaraSystem& System)
		{
			for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
			{
				const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
				if (!Handle.GetIsEnabled() || !IsGpu(Data)) { continue; }
				const UNiagaraScript* Script = Data->GetGPUComputeScript();
				const FNiagaraShaderScript* Shader = Script ? Script->GetRenderThreadScript() : nullptr;
				if (Shader && !Shader->IsCompilationFinished()) { return true; }
			}
			return false;
		}

		// A renderer's authored materials only. Bound runtime overrides need a real capture.
		void CheckMaterials(const FVersionedNiagaraEmitterData& Data, FCompileValidationReport& Report)
		{
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
			TArray<UMaterialInterface*> Materials;
			for (const UNiagaraRendererProperties* Renderer : Data.GetRenderers())
			{
				if (Renderer && Renderer->GetIsEnabled()) { Renderer->GetUsedMaterials(nullptr, Materials); }
			}
			for (const UMaterialInterface* Material : Materials) { Report.RecordMaterial(Material); }
#else
			Report.Materials = ECompileCheck::Unavailable;
#endif
		}

		void ReadDiagnostics(const FNiagaraShaderScript& Shader, FGpuScriptCheck& Row)
		{
			// Both successful jobs with warnings and failed jobs use GetCompileErrors().
			// Niagara masks "error" as "err0r" in the stored text. Keep the raw strings.
			const FNiagaraShaderMap* Map = Shader.GetGameThreadShaderMap();
			const bool bValid = Map && Map->IsValid();
			for (const FString& Line : Shader.GetCompileErrors())
			{
				const bool bError = !bValid || Line.Contains(TEXT("err0r"))
					|| Line.Contains(TEXT("error:")) || Line.Contains(TEXT("error X"));
				(bError ? Row.Errors : Row.Warnings).Add(Line);
			}
		}

#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		void CheckShaderIdentity(const UNiagaraScript& Script, const FNiagaraShaderScript& Shader,
			const FNiagaraShaderMap& Map, FGpuScriptCheck& Row)
		{
			const FNiagaraVMExecutableDataId& VmId = Script.GetVMExecutableDataCompilationId();
			const FNiagaraShaderMapId& MapId = Map.GetShaderMapId();
			const bool bPlatform = Map.GetShaderPlatform() == GMaxRHIShaderPlatform;
			const bool bShaderMatchesVm = Shader.MatchesScript(GMaxRHIFeatureLevel, GMaxRHIShaderPlatform, VmId);
			const bool bMapMatchesShader = Shader.IsSame(MapId);
			Row.bCanRetryIdentity = bPlatform && bShaderMatchesVm && !bMapMatchesShader
				&& MapId.FeatureLevel == GMaxRHIFeatureLevel && MapId.CompilerVersionID == VmId.CompilerVersionID;

			// Niagara builds the map request ID before it applies rapid-iteration
			// parameters, then regenerates the installed script ID after applying them.
			TArray<FString>& Reasons = Row.IdMismatches;
			if (!bPlatform) { Reasons.Add(TEXT("map.target")); }
			if (!bShaderMatchesVm) { Reasons.Add(TEXT("resource.vm")); }
			if (!bMapMatchesShader) { Reasons.Add(TEXT("map.resource")); }
			if (Shader.GetShaderPlatform() != GMaxRHIShaderPlatform) { Reasons.Add(TEXT("resource.target")); }
			if (Shader.GetFeatureLevel() != GMaxRHIFeatureLevel) { Reasons.Add(TEXT("resource.featureLevel")); }
			if (MapId.FeatureLevel != GMaxRHIFeatureLevel) { Reasons.Add(TEXT("map.featureLevel")); }
			if (MapId.CompilerVersionID != VmId.CompilerVersionID) { Reasons.Add(TEXT("map.vm.compilerVersion")); }
			if (MapId.bUsesRapidIterationParams != VmId.bUsesRapidIterationParams) { Reasons.Add(TEXT("map.vm.rapidIteration")); }
			if (MapId.BaseCompileHash != VmId.BaseScriptCompileHash)
			{
				Reasons.Add(FString::Printf(TEXT("map.vm.baseHash %s != %s"),
					*MapId.BaseCompileHash.ToString(), *VmId.BaseScriptCompileHash.ToString()));
			}
			if (MapId.ReferencedCompileHashes.Num() != VmId.ReferencedCompileHashes.Num())
			{
				Reasons.Add(FString::Printf(TEXT("map.vm.references %d != %d"),
					MapId.ReferencedCompileHashes.Num(), VmId.ReferencedCompileHashes.Num()));
			}
			else
			{
				for (int32 Index = 0; Index < VmId.ReferencedCompileHashes.Num(); ++Index)
				{
					if (MapId.ReferencedCompileHashes[Index] != VmId.ReferencedCompileHashes[Index])
					{
						Reasons.Add(FString::Printf(TEXT("map.vm.references[%d] %s != %s"), Index,
							*MapId.ReferencedCompileHashes[Index].ToString(), *VmId.ReferencedCompileHashes[Index].ToString()));
						break;
					}
				}
			}
			auto CheckInputs = [&](const TCHAR* Key, const auto& MapValues, const TArray<FString>& VmValues)
			{
				if (MapValues.Num() != VmValues.Num())
				{
					Reasons.Add(FString::Printf(TEXT("map.vm.%s %d != %d"), Key, MapValues.Num(), VmValues.Num()));
					return;
				}
				for (int32 Index = 0; Index < VmValues.Num(); ++Index)
				{
					if (VmValues[Index] != *MapValues[Index])
					{
						Reasons.Add(FString::Printf(TEXT("map.vm.%s[%d]"), Key, Index));
						break;
					}
				}
			};
			CheckInputs(TEXT("defines"), MapId.AdditionalDefines, VmId.AdditionalDefines);
			// MatchesScript omits AdditionalVariables on 5.8. An old resource and its
			// matching map still need to match the VM's renderer input list.
			CheckInputs(TEXT("variables"), MapId.AdditionalVariables, VmId.GetAdditionalVariableStrings());
			Row.bCurrent = Reasons.IsEmpty();
		}
#endif

		void CheckShader(const UNiagaraScript* Script, bool bRendering, FGpuScriptCheck& Row)
		{
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
			const FNiagaraShaderScript* Shader = Script ? Script->GetRenderThreadScript() : nullptr;
			if (Shader)
			{
				Row.bFinished = Shader->IsCompilationFinished();
				const FNiagaraShaderMap* Map = Shader->GetGameThreadShaderMap();
				Row.bValid = Map && Map->IsValid();
				Row.Permutations = Shader->GetNumPermutations();
				Row.bComplete = Row.bValid && Row.Permutations > 0
					&& Row.Permutations == Script->GetVMExecutableData().SimulationStageMetaData.Num()
					&& Shader->IsShaderMapComplete();
				if (Row.bValid)
				{
					Row.Platform = LegacyShaderPlatformToShaderFormat(Map->GetShaderPlatform()).ToString();
					CheckShaderIdentity(*Script, *Shader, *Map, Row);
				}
				ReadDiagnostics(*Shader, Row);
			}
			if (!bRendering || !Script || !Script->ShouldCompile(GMaxRHIShaderPlatform))
			{
				Row.ShaderMap = ECompileCheck::Unavailable;
			}
			else if (Shader && !Row.bFinished)
			{
				Row.ShaderMap = ECompileCheck::Pending;
			}
			else if (Row.Translation != ECompileCheck::Passed || !Row.Errors.IsEmpty() || !Row.bComplete || !Row.bCurrent)
			{
				Row.ShaderMap = ECompileCheck::Failed;
			}
			else
			{
				Row.ShaderMap = ECompileCheck::Passed;
			}
#else
			Row.ShaderMap = ECompileCheck::Unavailable;
#endif
		}
	}

	bool WaitForStrictCompile(UNiagaraSystem& System, double TimeoutSeconds)
	{
		if (!FMath::IsFinite(TimeoutSeconds) || TimeoutSeconds <= 0.0) { return false; }
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (System.HasOutstandingCompilationRequests(false) || CompileValidation::HasPendingShaders(System))
		{
			if (FPlatformTime::Seconds() >= Deadline) { return false; }

			// The system compiler needs game-thread callbacks and completed shader jobs to
			// make progress even in a commandlet. Poll's return value alone is ambiguous.
			FAssetCompilingManager::Get().ProcessAsyncTasks(true);
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
			GNiagaraShaderCompilationManager.ProcessAsyncResults();
#endif
			System.PollForCompilationComplete(true);
			FPlatformProcess::Sleep(0.001f);
		}
		return FPlatformTime::Seconds() < Deadline;
	}

	void FCompileValidationReport::RecordMaterial(const UMaterialInterface* Material)
	{
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		const FMaterialResource* Resource = Material ? Material->GetMaterialResource(GMaxRHIShaderPlatform) : nullptr;
		if (!Resource || !Resource->IsGameThreadShaderMapComplete())
		{
			UnreadyMaterials.AddUnique(GetPathNameSafe(Material));
		}
		Materials = UnreadyMaterials.IsEmpty() ? ECompileCheck::Passed : ECompileCheck::Pending;
#else
		Materials = ECompileCheck::Unavailable;
#endif
	}

	void FCompileValidationReport::RecordExecutable(const FString& Owner, UNiagaraScript* Script, bool bCpu, bool bCurrent)
	{
		// GPU particle spawn/update are stubs. Check their IDs, and inspect translated
		// HLSL on the combined compute script only.
		const bool bCompute = !bCpu && Script && Script->IsGPUScript();
		ECompileCheck& Layer = bCpu ? CpuVm : GpuTranslation;
		if (Layer == ECompileCheck::NotRun) { Layer = ECompileCheck::Passed; }
		const auto FailLayer = [&]()
		{
			Layer = ECompileCheck::Failed;
			if (!bCpu) { FailedTranslations.Add(Owner); }
		};
		const FString Label = Owner + TEXT("/") + GetNameSafe(Script);
		if (!Script || !bCurrent)
		{
			FailLayer();
			ExecutableErrors.Add(Label + TEXT(": missing or stale executable"));
		}
		if (!Script || (!bCpu && !bCompute)) { return; }
		const FNiagaraVMExecutableData& VM = Script->GetVMExecutableData();
		if (!CompileValidation::IsCompiled(VM.LastCompileStatus) || (bCompute && VM.LastHlslTranslationGPU.IsEmpty()))
		{
			FailLayer();
			ExecutableErrors.Add(FString::Printf(TEXT("%s: status %d, GPU HLSL length %d. %s"),
				*Label, static_cast<int32>(VM.LastCompileStatus), VM.LastHlslTranslationGPU.Len(), *VM.ErrorMsg));
		}
		for (const FNiagaraCompileEvent& Event : VM.LastCompileEvents)
		{
			if (Event.Severity == FNiagaraCompileEventSeverity::Error)
			{
				FailLayer();
				ExecutableErrors.Add(Label + TEXT(": ") + Event.Message);
			}
		}
	}

	bool FCompileValidationReport::AcceptsCompile() const
	{
		if (CpuVm != ECompileCheck::Passed) { return false; }
		if (bStrictGpu)
		{
			return !GpuScripts.IsEmpty() && GpuTranslation == ECompileCheck::Passed && ShaderMap == ECompileCheck::Passed;
		}
		return (GpuTranslation == ECompileCheck::Passed || GpuTranslation == ECompileCheck::NotApplicable)
			&& ShaderMap != ECompileCheck::Failed && ShaderMap != ECompileCheck::TimedOut && ShaderMap != ECompileCheck::Pending;
	}

	void FCompileValidationReport::Inspect(UNiagaraSystem& InSystem, bool bIncludingGpuShaders, ECompileCheck WaitStatus,
		TArray<FString>& OutErrors)
	{
		System = InSystem.GetPathName();
		const bool bRendering = FApp::CanEverRender() && !GUsingNullRHI && GDynamicRHI;
		Rhi = GUsingNullRHI ? TEXT("NullRHI") : GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None");
		if (bRendering) { Target = LegacyShaderPlatformToShaderFormat(GMaxRHIShaderPlatform).ToString(); }
		const bool bWaitFailed = WaitStatus != ECompileCheck::Passed;
		if (bWaitFailed) { CpuVm = WaitStatus; }

		for (const FNiagaraEmitterHandle& Handle : InSystem.GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			if (!CompileValidation::IsGpu(Data)) { continue; }
			if (!Handle.GetIsEnabled())
			{
				DisabledGpuEmitters.Add(Handle.GetName().ToString());
				continue;
			}
			const UNiagaraScript* Script = Data->GetGPUComputeScript();
			FGpuScriptCheck& Row = GpuScripts.AddDefaulted_GetRef();
			Row.Emitter = Handle.GetName().ToString();
			Row.Script = GetPathNameSafe(Script);
			if (bWaitFailed)
			{
				Row.Translation = Row.ShaderMap = GpuTranslation = ShaderMap = WaitStatus;
				continue;
			}

			if (Script) { Row.HlslChars = Script->GetVMExecutableData().LastHlslTranslationGPU.Len(); }
			Row.Translation = !FailedTranslations.Contains(Row.Emitter) && Script && Script->IsGPUScript() && Row.HlslChars > 0
				&& CompileValidation::IsCompiled(Script->GetVMExecutableData().LastCompileStatus)
				? ECompileCheck::Passed : ECompileCheck::Failed;
			if (Row.Translation == ECompileCheck::Failed) { GpuTranslation = ECompileCheck::Failed; }

			if (bIncludingGpuShaders || bStrictGpu)
			{
				CompileValidation::CheckShader(Script, bRendering, Row);
				if (bRendering) { CompileValidation::CheckMaterials(*Data, *this); }
				else { Materials = ECompileCheck::Unavailable; }
			}
			if (ShaderMap == ECompileCheck::NotRun || ShaderMap == ECompileCheck::Passed
				|| (ShaderMap == ECompileCheck::Unavailable && Row.ShaderMap == ECompileCheck::Pending)
				|| Row.ShaderMap == ECompileCheck::Failed)
			{
				ShaderMap = Row.ShaderMap;
			}

			if (Row.ShaderMap == ECompileCheck::Failed || Row.ShaderMap == ECompileCheck::Pending
				|| (bStrictGpu && Row.ShaderMap != ECompileCheck::Passed))
			{
				const FString Owner = Row.Emitter + TEXT("/") + Row.Script;
				OutErrors.Add(FString::Printf(
					TEXT("GPU ShaderMap %s for %s (RHI %s, target %s, finished=%d valid=%d complete=%d current=%d)."),
					CompileValidation::Name(Row.ShaderMap), *Owner, *Rhi, *Target,
					Row.bFinished, Row.bValid, Row.bComplete, Row.bCurrent));
				for (const FString& Error : Row.Errors) { OutErrors.Add(Owner + TEXT(": ") + Error); }
			}
		}
		if (GpuScripts.IsEmpty())
		{
			GpuTranslation = ShaderMap = Materials = ECompileCheck::NotApplicable;
			if (bStrictGpu) { OutErrors.Add(TEXT("Strict GPU validation requires an enabled GPU compute emitter.")); }
		}
		OutErrors.Append(ExecutableErrors);
	}

	bool FCompileValidationReport::RequestIdentityRecompile(UNiagaraSystem& InSystem) const
	{
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		if (ShaderMap != ECompileCheck::Failed || GpuTranslation != ECompileCheck::Passed
			|| CpuVm != ECompileCheck::Passed || !UNiagaraScript::AreGpuScriptsCompiledBySystem()
			|| InSystem.HasOutstandingCompilationRequests(false))
		{
			return false;
		}

		// The async compiler creates the map ID before it settles the parameter stores.
		// Re-request only complete, error-free maps whose resource matches the current VM.
		// A regular compile alone could skip them because the VM is already current.
		TArray<UNiagaraScript*> Retry;
		for (const FGpuScriptCheck& Row : GpuScripts)
		{
			if (Row.ShaderMap == ECompileCheck::Passed) { continue; }
			if (!Row.bCanRetryIdentity || !Row.bValid || !Row.bFinished || !Row.bComplete
				|| !Row.Errors.IsEmpty() || Row.ShaderMap != ECompileCheck::Failed)
			{
				return false;
			}
			const FNiagaraEmitterHandle* Handle = InSystem.GetEmitterHandles().FindByPredicate(
				[&](const FNiagaraEmitterHandle& Entry) { return Entry.GetName().ToString() == Row.Emitter; });
			FVersionedNiagaraEmitterData* Data = Handle && Handle->GetIsEnabled() ? Handle->GetEmitterData() : nullptr;
			UNiagaraScript* Script = CompileValidation::IsGpu(Data) ? Data->GetGPUComputeScript() : nullptr;
			if (!Script || Script->GetPathName() != Row.Script || !Script->AreScriptAndSourceSynchronized())
			{
				return false;
			}
			Retry.Add(Script);
		}
		if (!Retry.IsEmpty())
		{
			for (UNiagaraScript* Script : Retry)
			{
				Script->InvalidateCompileResults(TEXT("DreamFX: compute map ID differs from the settled script ID"));
			}
			InSystem.RequestCompile(/*bForce=*/false);
			return true;
		}
#endif
		return false;
	}

	void FCompileValidationReport::RecoverMissingDiagnostics(UNiagaraSystem& InSystem, double Deadline,
		TArray<FString>& OutErrors)
	{
#if !UE_VERSION_OLDER_THAN(5, 8, 0)
		// The system compiler can deliver valid translated HLSL but neither a usable
		// map nor the original job errors on a repeat compile. Compile the identical
		// translation on a separate shader resource. Its results are diagnostic only.
		if (!bStrictGpu || !AllowShaderCompiling() || !GShaderCompilingManager || !FApp::CanEverRender()
			|| !GDynamicRHI || GUsingNullRHI || !FModuleManager::Get().IsModuleLoaded(TEXT("NiagaraEditor")))
		{
			return;
		}

		for (FGpuScriptCheck& Row : GpuScripts)
		{
			if (Row.ShaderMap != ECompileCheck::Failed || !Row.bFinished || Row.bValid || !Row.Errors.IsEmpty()
				|| Row.Translation != ECompileCheck::Passed || InSystem.HasOutstandingCompilationRequests(false))
			{
				continue;
			}

			const FNiagaraEmitterHandle* Handle = InSystem.GetEmitterHandles().FindByPredicate(
				[&](const FNiagaraEmitterHandle& Entry) { return Entry.GetName().ToString() == Row.Emitter; });
			FVersionedNiagaraEmitterData* Data = Handle && Handle->GetIsEnabled() ? Handle->GetEmitterData() : nullptr;
			UNiagaraScript* Script = CompileValidation::IsGpu(Data) ? Data->GetGPUComputeScript() : nullptr;
			if (!Script || Script->GetPathName() != Row.Script || !Script->CanBeRunOnGpu()) { continue; }
			const FNiagaraVMExecutableDataId Id = Script->GetVMExecutableDataCompilationId();
			const FString Hlsl = Script->GetVMExecutableData().LastHlslTranslationGPU;
			if (!Id.IsValid() || !Id.BaseScriptCompileHash.IsValid() || Hlsl.IsEmpty()
				|| Script->GetVMExecutableData().SimulationStageMetaData.IsEmpty()) { continue; }
			if (FPlatformTime::Seconds() >= Deadline)
			{
				Row.DiagnosticRetry = TEXT("TimedOut");
				continue;
			}

			FNiagaraShaderScript Probe;
			ON_SCOPE_EXIT
			{
				// The shader queue and enqueued render commands refer to the resource
				// by address. Neither may outlive this temporary game-thread object.
				if (!Probe.IsCompilationFinished()) { Probe.CancelCompilation(); }
				FlushRenderingCommands();
			};
			Probe.SetScript(Script, GMaxRHIFeatureLevel, GMaxRHIShaderPlatform, Id.CompilerVersionID,
				Id.AdditionalDefines, Id.GetAdditionalVariableStrings(), Id.BaseScriptCompileHash,
				Id.ReferencedCompileHashes, Id.bUsesRapidIterationParams, Script->GetName());
			Row.DiagnosticRetry = TEXT("NoDiagnostics");
			if (!Probe.CacheShaders(/*bApplyCompletedShaderMapForRendering=*/false, /*bForceRecompile=*/true,
				/*bSynchronous=*/false)) { continue; }
			INiagaraModule::Get().ProcessShaderCompilationQueue();
			while (!Probe.IsCompilationFinished() && FPlatformTime::Seconds() < Deadline)
			{
				GShaderCompilingManager->ProcessAsyncResults(true, false);
				GNiagaraShaderCompilationManager.ProcessAsyncResults();
				FPlatformProcess::Sleep(0.001f);
			}
			if (!Probe.IsCompilationFinished())
			{
				Row.DiagnosticRetry = TEXT("TimedOut");
				continue;
			}

			FString CompiledHlsl;
			Probe.GetScriptHLSLSource(CompiledHlsl);
			if (!CompiledHlsl.Equals(Hlsl, ESearchCase::CaseSensitive) || Script->GetPathName() != Row.Script
				|| !Script->GetVMExecutableData().LastHlslTranslationGPU.Equals(Hlsl, ESearchCase::CaseSensitive)
				|| Script->GetVMExecutableDataCompilationId() != Id || !Script->AreScriptAndSourceSynchronized()
				|| !Probe.MatchesScript(GMaxRHIFeatureLevel, GMaxRHIShaderPlatform, Id))
			{
				Row.DiagnosticRetry = TEXT("Unmatched");
				continue;
			}
			if (Probe.GetGameThreadShaderMap() && Probe.GetGameThreadShaderMap()->IsValid())
			{
				Row.DiagnosticRetry = TEXT("NotReproduced");
				continue;
			}
			CompileValidation::ReadDiagnostics(Probe, Row);
			if (!Row.Errors.IsEmpty())
			{
				Row.DiagnosticRetry = TEXT("RecoveredErrors");
				for (const FString& Error : Row.Errors) { OutErrors.Add(Row.Emitter + TEXT("/") + Row.Script + TEXT(": ") + Error); }
			}
		}
#endif
	}

	FCompileValidationReport FCompileValidationReport::CaptureShaderErrors(const UNiagaraSystem& InSystem)
	{
		FCompileValidationReport Before;
		Before.System = InSystem.GetPathName();
		if (FApp::CanEverRender() && !GUsingNullRHI && GDynamicRHI)
		{
			Before.Target = LegacyShaderPlatformToShaderFormat(GMaxRHIShaderPlatform).ToString();
		}
		for (const FNiagaraEmitterHandle& Handle : InSystem.GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			if (!Handle.GetIsEnabled() || !CompileValidation::IsGpu(Data)) { continue; }
			const UNiagaraScript* Script = Data->GetGPUComputeScript();
			const FNiagaraShaderScript* Shader = Script ? Script->GetRenderThreadScript() : nullptr;
			if (Shader && !Shader->GetCompileErrors().IsEmpty())
			{
				FGpuScriptCheck& Row = Before.GpuScripts.AddDefaulted_GetRef();
				Row.Emitter = Handle.GetName().ToString();
				Row.Script = Script->GetPathName();
				CompileValidation::ReadDiagnostics(*Shader, Row);
			}
		}
		return Before;
	}

	TArray<FString> FCompileValidationReport::NewShaderErrors(const FCompileValidationReport& Before) const
	{
		TArray<FString> Result;
		for (const FGpuScriptCheck& Row : GpuScripts)
		{
			const FGpuScriptCheck* Previous = Before.GpuScripts.FindByPredicate([&](const FGpuScriptCheck& Other)
			{
				return System == Before.System && Target == Before.Target
					&& Row.Emitter == Other.Emitter && Row.Script == Other.Script;
			});
			TArray<FString> Remaining = Previous ? Previous->Errors : TArray<FString>();
			for (const FString& Error : Row.Errors)
			{
				const int32 Match = Remaining.IndexOfByPredicate([&](const FString& Old)
				{
					return Old.Equals(Error, ESearchCase::CaseSensitive);
				});
				if (Match == INDEX_NONE)
				{
					Result.Add(Row.Emitter + TEXT("/") + Row.Script + TEXT(": ") + Error);
				}
				else
				{
					Remaining.RemoveAtSwap(Match);
				}
			}
		}
		return Result;
	}

	TSharedRef<FJsonObject> FCompileValidationReport::ToJson() const
	{
		auto JsonStrings = [](const TArray<FString>& Values)
		{
			TArray<TSharedPtr<FJsonValue>> Array;
			for (const FString& Value : Values) { Array.Add(MakeShared<FJsonValueString>(Value)); }
			return Array;
		};
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		Json->SetStringField(TEXT("system"), System);
		Json->SetStringField(TEXT("rhi"), Rhi);
		Json->SetStringField(TEXT("target"), Target);
		Json->SetBoolField(TEXT("strictGpu"), bStrictGpu);
		Json->SetBoolField(TEXT("succeeded"), bSucceeded);
		Json->SetStringField(TEXT("cpuVm"), CompileValidation::Name(CpuVm));
		Json->SetStringField(TEXT("gpuTranslation"), CompileValidation::Name(GpuTranslation));
		Json->SetStringField(TEXT("shaderMap"), CompileValidation::Name(ShaderMap));
		Json->SetStringField(TEXT("materials"), CompileValidation::Name(Materials));
		Json->SetStringField(TEXT("frame"), TEXT("NotRun"));
		Json->SetArrayField(TEXT("unreadyMaterials"), JsonStrings(UnreadyMaterials));
		Json->SetArrayField(TEXT("disabledGpuEmitters"), JsonStrings(DisabledGpuEmitters));
		Json->SetArrayField(TEXT("executableErrors"), JsonStrings(ExecutableErrors));
		if (AddedShaderErrors.IsSet())
		{
			Json->SetArrayField(TEXT("newShaderErrors"), JsonStrings(AddedShaderErrors.GetValue()));
		}
		TArray<TSharedPtr<FJsonValue>> Rows;
		for (const FGpuScriptCheck& Row : GpuScripts)
		{
			TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
			Item->SetStringField(TEXT("emitter"), Row.Emitter);
			Item->SetStringField(TEXT("script"), Row.Script);
			Item->SetStringField(TEXT("gpuTranslation"), CompileValidation::Name(Row.Translation));
			Item->SetNumberField(TEXT("hlslChars"), Row.HlslChars);
			Item->SetStringField(TEXT("shaderMap"), CompileValidation::Name(Row.ShaderMap));
			Item->SetStringField(TEXT("platform"), Row.Platform);
			Item->SetStringField(TEXT("diagnosticRetry"), Row.DiagnosticRetry);
			Item->SetArrayField(TEXT("idMismatches"), JsonStrings(Row.IdMismatches));
			Item->SetArrayField(TEXT("initialIdMismatches"), JsonStrings(Row.InitialIdMismatches));
			Item->SetBoolField(TEXT("finished"), Row.bFinished);
			Item->SetBoolField(TEXT("valid"), Row.bValid);
			Item->SetBoolField(TEXT("complete"), Row.bComplete);
			Item->SetBoolField(TEXT("current"), Row.bCurrent);
			Item->SetNumberField(TEXT("permutations"), Row.Permutations);
			Item->SetArrayField(TEXT("errors"), JsonStrings(Row.Errors));
			Item->SetArrayField(TEXT("warnings"), JsonStrings(Row.Warnings));
			Rows.Add(MakeShared<FJsonValueObject>(Item));
		}
		Json->SetArrayField(TEXT("gpuScripts"), Rows);
		return Json;
	}

	FString FCompileValidationReport::ToString() const
	{
		FString Result;
		const auto Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Result);
		FJsonSerializer::Serialize(ToJson(), Writer);
		return Result;
	}
}
