#pragma once

#include "CoreMinimal.h"

class FJsonObject;
class UMaterialInterface;
class UNiagaraScript;
class UNiagaraSystem;

namespace UE::DreamFX::Editor
{
	enum class ECompileCheck : uint8
	{
		NotRun, NotApplicable, Unavailable, Pending, TimedOut, Failed, Passed
	};

	struct FGpuScriptCheck
	{
		FString Emitter;
		FString Script;
		ECompileCheck Translation = ECompileCheck::NotRun;
		ECompileCheck ShaderMap = ECompileCheck::NotRun;
		int32 HlslChars = 0;
		int32 Permutations = 0;
		bool bFinished = false;
		bool bValid = false;
		bool bComplete = false;
		bool bCurrent = false;
		FString Platform;
		FString DiagnosticRetry = TEXT("NotRun");
		TArray<FString> IdMismatches;
		TArray<FString> InitialIdMismatches;
		bool bCanRetryIdentity = false;
		TArray<FString> Errors;
		TArray<FString> Warnings;
	};

	/** One collection only. Never carry a successful result across a compile or a binding refresh. */
	struct FCompileValidationReport
	{
		FString System;
		FString Rhi;
		FString Target;
		bool bStrictGpu = false;
		bool bSucceeded = false;
		ECompileCheck CpuVm = ECompileCheck::NotRun;
		ECompileCheck GpuTranslation = ECompileCheck::NotRun;
		ECompileCheck ShaderMap = ECompileCheck::NotRun;
		ECompileCheck Materials = ECompileCheck::NotRun;
		TArray<FString> UnreadyMaterials;
		TArray<FString> DisabledGpuEmitters;
		TArray<FString> ExecutableErrors;
		TArray<FGpuScriptCheck> GpuScripts;
		TOptional<TArray<FString>> AddedShaderErrors;

		TSharedRef<FJsonObject> ToJson() const;
		FString ToString() const;

		static FCompileValidationReport CaptureShaderErrors(const UNiagaraSystem& InSystem);

		/** Multiset difference for the same asset. Repeated diagnostics still fail the gate. */
		TArray<FString> NewShaderErrors(const FCompileValidationReport& Before) const;

		bool AcceptsCompile() const;
		void RecordMaterial(const UMaterialInterface* Material);
		void RecordExecutable(const FString& Owner, UNiagaraScript* Script, bool bCpu, bool bCurrent);
		bool RequestIdentityRecompile(UNiagaraSystem& InSystem) const;
		void RecoverMissingDiagnostics(UNiagaraSystem& InSystem, double Deadline, TArray<FString>& OutErrors);
		void Inspect(UNiagaraSystem& InSystem, bool bIncludingGpuShaders, ECompileCheck WaitStatus,
			TArray<FString>& OutErrors);

	private:
		TSet<FString> FailedTranslations;
	};

	/** Poll only in strict mode. Engine single-step callbacks may outlast the deadline. */
	bool WaitForStrictCompile(UNiagaraSystem& System, double TimeoutSeconds);
}
