#include "Native/DreamFXScopesInternal.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Diff/DreamFXBuildSafetyGate.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXPlanDigest.h"
#include "Generation/DreamFXProvenance.h"
#include "Generation/DreamFXValueLowering.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"

namespace UE::DreamFX::Editor::SourceScopes
{
	static bool VerifyOriginal(const FSnapshot& State, FString& Error)
	{
		FProvenanceStamp Stamp;
		FPlanDigest Baseline;
		FString Why;
		UNiagaraSystem* Target = State.System.Get();
		if (!Target || Target->GetOutermost()->IsDirty() || !FProvenance::Read(Target, Stamp)
			|| Stamp.GeneratorVersion != FProvenance::GetGeneratorVersion()
			|| !FProvenance::IsSourceLocationCurrent(Target, State.Source.Path)
			|| !FPlanDigest::FromJson(Stamp.PlanDigest, Baseline, Why) || Baseline.Version != FPlanDigest::CurrentVersion)
		{
			Error = TEXT("An open, current, generated system is required. ") + Why;
			return false;
		}
		FDiagnosticSink Diagnostics;
		FGenerateOptions Verify;
		Verify.bVerifyOnly = true;
		Verify.bStrictVersions = true;
		Verify.bSave = false;
		const FGenerateResult Check = FGenerator::Generate(State.Raw, Verify, Diagnostics);
		const FBuildSafetySnapshot Facts = FBuildSafetyGate::Capture(Target);
		if (!Check.bSucceeded || Check.System != Target || Diagnostics.HasErrors() || !Facts.bCaptured
			|| Target->GetOutermost()->IsDirty() || FBuildSafetyGate::HashFacts(Facts.Facts) != Baseline.FactsHash)
		{
			Error = TEXT("Source, asset facts or module versions drifted. Review before rebuilding. ") + Diagnostics.FormatAll();
			return false;
		}
		return true;
	}

	static bool CheckCompiledValue(UNiagaraSystem* Scratch, const FEntry& Entry, const FValue& Proposed,
		FString& TypeName, FString& Error)
	{
		FNiagaraTypeDefinition Type;
		FInputValue Actual;
		TArray<FString> Issues;
		if (Entry.Kind == TEXT("user"))
		{
			TArray<FUserVariableInfo> Users;
			const FName User(*(TEXT("User.") + Entry.Name));
			if (!FNiagaraAdapter::GetUserVariables(Scratch, Users, Issues))
			{
				Error = TEXT("Cannot inspect user values. ") + FString::Join(Issues, TEXT(" | "));
				return false;
			}
			const FUserVariableInfo* Info = Users.FindByPredicate([&](const FUserVariableInfo& I) { return I.Name == User; });
			if (!Info) { Error = TEXT("User parameter missing after compilation."); return false; }
			Type = Info->Type;
			Actual = Info->DefaultValue;
		}
		else
		{
			FStackAddress Address(Scratch);
			if (!Entry.Emitter.IsEmpty()) { Address = Address.WithEmitter(FName(*Entry.Emitter)); }
			Address = Address.WithScript(FNiagaraAdapter::ScriptNameForStack(Entry.Stack));
			FScriptStackInfo Topology;
			if (!FNiagaraAdapter::GetScriptStackInfo(Address, Topology, Issues))
			{
				Error = TEXT("Cannot inspect the target stack. ") + FString::Join(Issues, TEXT(" | "));
				return false;
			}
			const FName Key(*Entry.Module);
			const FModuleInfo* Module = Topology.Modules.FindByPredicate([&](const FModuleInfo& M) { return M.ModuleName == Key; });
			if (!Module || !Module->bEnabled || Module->bIsSetParameters)
			{
				Error = TEXT("No enabled module with this exact name. Use a unique explicit alias.");
				return false;
			}
			const FString Wanted = NormalizeInputIdentifier(Entry.Name);
			const FInputInfo* Selected = nullptr;
			for (const FInputInfo& Input : Module->Inputs)
			{
				if (NormalizeInputIdentifier(Input.Name.ToString()) != Wanted) { continue; }
				if (Selected) { Error = TEXT("Ambiguous input in the active schema."); return false; }
				Selected = &Input;
			}
			if (!Selected || !Selected->bVisible || !Selected->bEditable || Selected->bStaticSwitch
				|| Selected->bDynamic || Selected->Type.IsStatic())
			{
				Error = TEXT("Only visible, editable, non-switch literal inputs are supported.");
				return false;
			}
			Type = Selected->Type;
			if (!FNiagaraAdapter::GetInput(Address.WithModule(Key).WithInput(Selected->Name), Actual, Issues))
			{
				Error = TEXT("Cannot read back compiled literal. ") + FString::Join(Issues, TEXT(" | "));
				return false;
			}
		}
		TypeName = FValueLowering::DescribeDeclaredType(Type);
		if (TypeName != TEXT("int") && TypeName != TEXT("bool") && TypeName != TEXT("float")
			&& TypeName != TEXT("Vector") && TypeName != TEXT("Vector2") && TypeName != TEXT("Vector4")
			&& TypeName != TEXT("Color"))
		{
			Error = TEXT("No literal edit support for ") + FValueLowering::DescribeType(Type);
			return false;
		}
		FInputValue Expected, Previous;
		FDiagnosticSink Diagnostics;
		if (!FValueLowering::Lower(Proposed, Type, Entry.Name, Diagnostics, Expected)
			|| !FValueLowering::Lower(*Entry.Value, Type, Entry.Name, Diagnostics, Previous)
			|| Expected.Mode != EInputValueMode::Literal || !Expected.Equals(Actual) || Previous.Equals(Expected))
		{
			Error = TEXT("The compiled literal is unchanged or differs from the requested value. ") + Diagnostics.FormatAll();
			return false;
		}
		return true;
	}

	static bool PlanLiteral(const FEntry& Entry, const FString& Text, const FString& NewValue,
		FString& Rewritten, TArray<TSharedPtr<FJsonValue>>& Patches, FValuePtr& Parsed, FString& Error)
	{
		// Use the real grammar, then insist that a single value occupies the complete supplied text.
		const FString Prefix = TEXT("System(Name=\"Literal\"){Properties={float P=");
		const FString Input = Prefix + NewValue + TEXT(";}}");
		FDiagnosticSink Diagnostics;
		FDocument Probe;
		if (NewValue.IsEmpty() || NewValue.Len() > 256 || NewValue.Contains(TEXT("/"))
			|| NewValue.Len() != FCString::Strlen(*NewValue)
			|| !FParser::ParseText(Input, TEXT("Literal.dfs"), Probe, Diagnostics) || Probe.Parameters.Num() != 1)
		{
			Error = TEXT("Expected one short numeric, boolean or tuple literal.");
			return false;
		}
		Parsed = Probe.Parameters[0].DefaultValue;
		const FValue& Old = *Entry.Value;
		if (!Parsed || Parsed->StartOffset != Prefix.Len() || Parsed->EndOffset != Prefix.Len() + NewValue.Len()
			|| Parsed->Kind != Old.Kind || Parsed->Elements.Num() != Old.Elements.Num())
		{
			Error = TEXT("A single literal of the declared shape is required.");
			return false;
		}
		Rewritten = Text;
		const int32 Count = FMath::Max(1, Old.Elements.Num());
		for (int32 I = Count - 1; I >= 0; --I)
		{
			const FValue& A = Count == 1 ? Old : *Old.Elements[I];
			const FValue& B = Count == 1 ? *Parsed : *Parsed->Elements[I];
			if (A.Kind != B.Kind || !FMath::IsFinite(B.Number) || FMath::Abs(B.Number) > MAX_flt
				|| (B.bIsIntegerLiteral && (B.Number < MIN_int32 || B.Number > MAX_int32))
				|| A.StartOffset < Old.StartOffset || A.EndOffset > Old.EndOffset || A.StartOffset >= A.EndOffset
				|| B.StartOffset < Parsed->StartOffset || B.EndOffset > Parsed->EndOffset || B.StartOffset >= B.EndOffset)
			{
				Error = TEXT("Invalid component or value outside the numeric range.");
				return false;
			}
			if (A.Number == B.Number && A.bBool == B.bBool) { continue; }
			if (Text.Mid(A.StartOffset, A.EndOffset - A.StartOffset).Contains(TEXT("/")))
			{
				Error = TEXT("Cannot replace a token containing a comment.");
				return false;
			}
			const FString Part = Input.Mid(B.StartOffset, B.EndOffset - B.StartOffset);
			Rewritten.RemoveAt(A.StartOffset, A.EndOffset - A.StartOffset, EAllowShrinking::No);
			Rewritten.InsertAt(A.StartOffset, Part);
			const auto Change = MakeShared<FJsonObject>();
			Change->SetNumberField(TEXT("start"), A.StartOffset);
			Change->SetNumberField(TEXT("end"), A.EndOffset);
			Change->SetStringField(TEXT("text"), Part);
			Patches.Add(MakeShared<FJsonValueObject>(Change));
		}
		if (Patches.IsEmpty()) { Error = TEXT("No changed value."); return false; }
		return true;
	}

	bool Preview(const FSnapshot& State, const FEntry& Entry, const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FProposal& Proposal, FString& Error)
	{
		DescribeImpact(State, Result);
		const FString Revision = State.Revision(Entry.Path);
		FString Reviewed;
		if (!Request->TryGetStringField(TEXT("revision"), Reviewed) || Reviewed != Revision)
		{
			Result->SetStringField(TEXT("conflict"), Entry.Path);
			Error = TEXT("Source, buffer, session or dependency changed. Read the scope and review again.");
			return false;
		}
		if (!Entry.bCandidate || !Entry.Value)
		{
			Error = TEXT("Select a unique local user default or enabled module input with an existing literal. ")
				TEXT("Override inherited declarations in the consuming source first.");
			return false;
		}
		if (!State.bBuffer && !State.ReadOnly.IsEmpty()) { Error = State.ReadOnly; return false; }
		if (!Request->HasTypedField<EJson::String>(TEXT("value")) || !Request->TryGetStringField(TEXT("value"), Proposal.Value))
		{
			Error = TEXT("Supply value as a DreamFX literal string.");
			return false;
		}
		Proposal.Value.TrimStartAndEndInline();
		TArray<TSharedPtr<FJsonValue>> Patches;
		FValuePtr Proposed;
		if (!PlanLiteral(Entry, State.Text, Proposal.Value, Proposal.Text, Patches, Proposed, Error)) { return false; }
		if (!State.bBuffer && !VerifyOriginal(State, Error)) { return false; }

		FDocument Candidate;
		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Proposal.Text, State.Source.Path, Candidate, Diagnostics))
		{
			Error = Diagnostics.FormatAll();
			return false;
		}
		FGenerateOptions Options;
		Options.bTemplatePreview = true;
		Options.bSave = false;
		Options.bStrictVersions = true;
		const FGenerateResult Built = FGenerator::Generate(Candidate, Options, Diagnostics);
		if (!Built.bSucceeded || !Built.System || Built.System->GetOutermost() != GetTransientPackage() || Diagnostics.HasErrors())
		{
			Error = TEXT("Isolated compile failed. ") + Diagnostics.FormatAll();
			return false;
		}
		FString Type;
		if (!CheckCompiledValue(Built.System, Entry, *Proposed, Type, Error)) { return false; }

		// Niagara compilation pumps work on the editor thread. Re-read even when the client only wants a patch.
		FSnapshot Latest;
		if (!Latest.Read(Request, Error) || Latest.Revision(Entry.Path) != Revision)
		{
			Result->SetStringField(TEXT("conflict"), Entry.Path);
			Error = TEXT("Target changed while compiling. Read and review again. ") + Error;
			return false;
		}
		const FValue& Old = *Entry.Value;
		Result->SetStringField(TEXT("oldValue"), State.Text.Mid(Old.StartOffset, Old.EndOffset - Old.StartOffset));
		Result->SetStringField(TEXT("newValue"), Proposal.Text.Mid(Old.StartOffset,
			Old.EndOffset - Old.StartOffset + Proposal.Text.Len() - State.Text.Len()));
		Result->SetStringField(TEXT("type"), Type);
		Result->SetStringField(TEXT("validation"), TEXT("transientCompileAndReadback"));
		Result->SetStringField(TEXT("diagnostics"), Diagnostics.FormatAll());
		Result->SetArrayField(TEXT("replacements"), Patches);
		Result->SetBoolField(TEXT("sourceWritten"), false);
		Result->SetBoolField(TEXT("clientApply"), State.bBuffer);
		if (State.bBuffer) { Result->SetStringField(TEXT("bufferRevision"), State.BufferRevision); }
		return true;
	}
}
