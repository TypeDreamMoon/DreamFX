#include "Workbench/DreamFXTuning.h"

#include "Diff/DreamFXBuildSafetyGate.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXGenerator.h"
#include "Generation/DreamFXPlanDigest.h"
#include "Generation/DreamFXProvenance.h"
#include "Generation/DreamFXValueLowering.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/Package.h"
#include "Workspace/DreamFXOwnWriteLedger.h"
#include "Workspace/DreamFXSourceWatcher.h"

namespace UE::DreamFX::Editor
{
	void FTuningParameter::SetPreview(UNiagaraComponent& Component) const
	{
		if (Value.IsEmpty()) { return; }
		if (Type == TEXT("int")) { Component.SetVariableInt(Name, static_cast<int32>(Value[0])); }
		else if (Type == TEXT("bool")) { Component.SetVariableBool(Name, Value[0] != 0); }
		else if (Type == TEXT("float")) { Component.SetVariableFloat(Name, static_cast<float>(Value[0])); }
		else if (Type == TEXT("Vector2")) { Component.SetVariableVec2(Name, FVector2D(Value[0], Value[1])); }
		else if (Type == TEXT("Vector")) { Component.SetVariableVec3(Name, FVector(Value[0], Value[1], Value[2])); }
		else if (Type == TEXT("Vector4")) { Component.SetVariableVec4(Name, FVector4(Value[0], Value[1], Value[2], Value[3])); }
		else if (Type == TEXT("Color")) { Component.SetVariableLinearColor(Name, FLinearColor(Value[0], Value[1], Value[2], Value[3])); }
	}

	void FWorkbenchTuning::Read(UNiagaraSystem* System)
	{
		*this = {};
		Original = System;
		if (!System) { return; }
		const FNiagaraUserRedirectionParameterStore& Store = System->GetExposedParameters();
		TArray<FNiagaraVariable> Variables;
		Store.GetParameters(Variables);
		for (const FNiagaraVariable& Var : Variables)
		{
			if (!Var.GetName().ToString().StartsWith(TEXT("User."))) { continue; }
			FTuningParameter& Row = Parameters.AddDefaulted_GetRef();
			Row.Name = Var.GetName();
			const FNiagaraTypeDefinition& TypeDef = Var.GetType();
			Row.Type = FValueLowering::DescribeDeclaredType(TypeDef);
			if (Row.Type.IsEmpty()) { Row.Type = TypeDef.GetName(); }
			if (TypeDef.IsUObject() || TypeDef.IsDataInterface()) { continue; }
			const uint8* Data = Store.GetParameterData(Var);
			if (!Data) { continue; }
			if (TypeDef == FNiagaraTypeDefinition::GetBoolDef() || TypeDef == FNiagaraTypeDefinition::GetIntDef())
			{
				int32 Raw;
				FMemory::Memcpy(&Raw, Data, sizeof(Raw));
				Row.Value.Add(Row.Type == TEXT("bool") ? (Raw != 0) : Raw);
			}
			else if (TypeDef == FNiagaraTypeDefinition::GetFloatDef() || TypeDef == FNiagaraTypeDefinition::GetVec2Def()
				|| TypeDef == FNiagaraTypeDefinition::GetVec3Def() || TypeDef == FNiagaraTypeDefinition::GetVec4Def()
				|| TypeDef == FNiagaraTypeDefinition::GetColorDef())
			{
				for (int32 I = 0; I < Var.GetSizeInBytes(); I += sizeof(float))
				{
					float Channel;
					FMemory::Memcpy(&Channel, Data + I, sizeof(Channel));
					if (!FMath::IsFinite(Channel)) { Row.Value.Reset(); break; }
					Row.Value.Add(Channel);
				}
			}
			Row.Default = Row.Value;
		}

		FProvenanceStamp Stamp;
		FString File;
		if (!FProvenance::Read(System, Stamp) || !FProvenance::ResolveSourceFile(Stamp, File)
			|| !FPaths::IsUnderDirectory(File, FDreamFXPaths::GetProjectSourceDirectory())
			|| !FPaths::GetExtension(File).Equals(TEXT("dfs"), ESearchCase::IgnoreCase))
		{
			ReadOnlyReason = TEXT("Preview only. Apply requires a generated system with a project .dfs.");
			return;
		}
		if (!Source.Load(File, ReadOnlyReason)) { return; }
		DigestAtOpen = Stamp.PlanDigest;
		if (DigestAtOpen.IsEmpty() || Stamp.GeneratorVersion != FProvenance::GetGeneratorVersion())
		{
			ReadOnlyReason = TEXT("Preview only. Rebuild with this version of DreamFX to enable Apply.");
		}
	}

	int32 FWorkbenchTuning::CountChanges() const
	{
		int32 Count = 0;
		for (const FTuningParameter& Row : Parameters) { Count += Row.Changed(); }
		return Count;
	}

	bool FWorkbenchTuning::Rewrite(FString& Text, FString& Error) const
	{
		FDiagnosticSink Diagnostics;
		FDocument Document;
		if (!FParser::ParseText(Source.Text, Source.Path, Document, Diagnostics))
		{
			Error = Diagnostics.FormatAll();
			return false;
		}
		struct FEdit { int32 Start; int32 End; FString NewValue; };
		TArray<FEdit> Edits;
		for (const FTuningParameter& Row : Parameters)
		{
			if (!Row.Changed()) { continue; }
			const FString Key = Row.Name.ToString().RightChop(5);
			const FParameterDecl* Param = Document.Parameters.FindByPredicate(
				[&](const FParameterDecl& P) { return P.Name.Equals(Key, ESearchCase::IgnoreCase); });
			const FValue* Literal = Param ? Param->DefaultValue.Get() : nullptr;
			FNiagaraTypeDefinition Declared;
			bool bDI = false;
			Error = TEXT("Cannot apply User.") + Key + TEXT(". Reset it or edit its declaration in the source.");
			if (!Literal || !FValueLowering::ResolveDeclaredType(*Param, Diagnostics, Declared, bDI)
				|| FValueLowering::DescribeDeclaredType(Declared) != Row.Type || Row.Value.Num() != Row.Default.Num()
				|| (Row.Value.Num() > 1 && (Literal->Kind != EValueKind::Vector || Literal->Elements.Num() != Row.Value.Num())))
			{
				return false;
			}
			// Patch individual components. Comments between R, G and B are not part of any edit.
			for (int32 I = 0; I < Row.Value.Num(); ++I)
			{
				const FValue& V = Row.Value.Num() == 1 ? *Literal : *Literal->Elements[I];
				const bool bBool = Row.Type == TEXT("bool");
				const bool bInt = Row.Type == TEXT("int");
				const double Number = Row.Value[I];
				if (V.StartOffset < 0 || V.EndOffset <= V.StartOffset || V.EndOffset > Source.Text.Len()
					|| V.Kind != (bBool ? EValueKind::Bool : EValueKind::Number)
					|| !FMath::IsFinite(Number) || FMath::Abs(Number) > MAX_flt
					|| (bBool && (double(V.bBool) != Row.Default[I] || (Number != 0 && Number != 1)))
					|| (bInt && (V.Number != Row.Default[I] || Number < MIN_int32 || Number > MAX_int32 || FMath::TruncToDouble(Number) != Number))
					|| (!bBool && !bInt && double(float(V.Number)) != Row.Default[I]))
				{
					return false;
				}
				if (Number == Row.Default[I]) { continue; }
				const FString Old = Source.Text.Mid(V.StartOffset, V.EndOffset - V.StartOffset);
				if (Old.Contains(TEXT("/"))) { return false; } // Even a comment inside a signed number survives.
				FString NewValue = bBool ? (Number ? TEXT("true") : TEXT("false")) :
					bInt ? FString::FromInt(int32(Number)) : FString::Printf(TEXT("%.9g"), double(float(Number)));
				if (!bBool && !bInt && !NewValue.Contains(TEXT(".")) && !NewValue.Contains(TEXT("e")))
				{
					NewValue += TEXT(".0");
				}
				Edits.Add({V.StartOffset, V.EndOffset, MoveTemp(NewValue)});
			}
		}
		if (Edits.IsEmpty()) { Error = TEXT("No changed values."); return false; }
		Edits.Sort([](const FEdit& A, const FEdit& B) { return A.Start > B.Start; });
		Text = Source.Text;
		int32 Boundary = Text.Len();
		for (const FEdit& Edit : Edits)
		{
			if (Edit.End > Boundary) { Error = TEXT("Overlapping edits."); return false; }
			Text.RemoveAt(Edit.Start, Edit.End - Edit.Start, EAllowShrinking::No);
			Text.InsertAt(Edit.Start, Edit.NewValue);
			Boundary = Edit.Start;
		}
		FDocument Check;
		if (!FParser::ParseText(Text, Source.Path, Check, Diagnostics))
		{
			Error = Diagnostics.FormatAll();
			return false;
		}
		Error.Reset();
		return true;
	}

	bool FWorkbenchTuning::BuildReviewed(UNiagaraSystem* System, const FReviewedSource& Reviewed, const FString& Package, FString& Error)
	{
		Error.Reset();
		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Reviewed.Text, Reviewed.Path, Document, Diagnostics))
		{
			Error = Diagnostics.FormatAll();
			return false;
		}

		FString Mount, Why;
		FString RelativeName = Document.Name;
		RelativeName.RemoveFromStart(TEXT("/"));
		if (!IsValid(System) || Document.Kind != EDocumentKind::System || Package.IsEmpty()
			|| !FDreamFXPaths::ResolveRootMountPoint(Document.Root, Mount, Why) || (Mount / RelativeName) != Package
			|| Package != System->GetOutermost()->GetName() || FDreamFXPaths::ToObjectPath(Package) != System->GetPathName()
			|| !FProvenance::IsSourceLocationCurrent(System, Reviewed.Path) || !Reviewed.IsCurrent()
			|| System->GetOutermost()->IsDirty())
		{
			Error = TEXT("Source or destination changed, or the system has unsaved edits. Review again. ") + Why;
			return false;
		}
		FGenerateOptions Options;
		Options.bSave = true;
		Options.bForce = true;
		Options.bStrictVersions = true;
		const FGenerateResult Built = FGenerator::Generate(Document, Options, Diagnostics);
		if (!Built.bSucceeded || Built.bSkipped || Diagnostics.HasErrors() || Built.System != System || Built.AssetPath != Package)
		{
			Error = TEXT("The reviewed system build failed. ") + Diagnostics.FormatAll();
			return false;
		}
		if (!Reviewed.IsCurrent() || !IsValid(System) || System->GetOutermost()->IsDirty())
		{
			Error = TEXT("The reviewed build finished but the source or asset changed during compilation. Inspect both before continuing.");
			return false;
		}
		return true;
	}

	bool FWorkbenchTuning::Apply(UNiagaraSystem* System, FString& Backup, FString& Error) const
	{
		Backup.Reset();
		FProvenanceStamp Stamp;
		FPlanDigest Digest;
		FString Why, Rewritten, Package;
		if (!ReadOnlyReason.IsEmpty()) { Error = ReadOnlyReason; return false; }
		if (!System || System != Original.Get() || System->GetOutermost()->IsDirty() || !Source.IsCurrent()
			|| !FProvenance::IsSourceLocationCurrent(System, Source.Path)
			|| !FProvenance::Read(System, Stamp) || Stamp.PlanDigest != DigestAtOpen
			|| !FPlanDigest::FromJson(DigestAtOpen, Digest, Why) || Digest.Version != FPlanDigest::CurrentVersion)
		{
			Error = TEXT("Source or asset changed. Resolve any unsaved edits and reload.");
			return false;
		}
		if (!Rewrite(Rewritten, Error)) { return false; }

		// Verify the original target first. Verify mode also resolves source dependencies.
		FDiagnosticSink Diagnostics;
		FDocument Doc;
		if (!FParser::ParseText(Source.Text, Source.Path, Doc, Diagnostics)
			|| !FDreamFXPaths::ResolveAssetPath(Doc.Name, Doc.Root, Package, Why)
			|| Package != System->GetOutermost()->GetName())
		{
			Error = TEXT("The source no longer targets this system.");
			return false;
		}
		FGenerateOptions Verify;
		Verify.bVerifyOnly = true;
		Verify.bStrictVersions = true;
		const FGenerateResult Check = FGenerator::Generate(Doc, Verify, Diagnostics);
		const FBuildSafetySnapshot Current = FBuildSafetyGate::Capture(System);
		if (!Check.bSucceeded || Check.System != System || !Current.bCaptured || System->GetOutermost()->IsDirty()
			|| FBuildSafetyGate::HashFacts(Current.Facts) != Digest.FactsHash)
		{
			Error = TEXT("Asset, source or dependencies drifted. Review edits before rebuilding. ") + Diagnostics.FormatAll();
			return false;
		}
		Backup = FPaths::ProjectSavedDir() / TEXT("DreamFX/Workbench") /
			(System->GetName() + TEXT("-") + FGuid::NewGuid().ToString(EGuidFormats::Digits) + TEXT(".dfs.bak"));
		if (!Source.Save(Rewritten, Backup, Error)) { return false; }

		// Load verifies a round trip to the original bytes. Also reject a simultaneous encoding
		// change so the watcher never suppresses another editor's replacement of this file.
		auto Encoding = [](const TArray<uint8>& Bytes)
		{
			if (Bytes.Num() >= 2 && Bytes[0] == 0xff && Bytes[1] == 0xfe) { return 1; }
			if (Bytes.Num() >= 2 && Bytes[0] == 0xfe && Bytes[1] == 0xff) { return 2; }
			if (Bytes.Num() >= 3 && Bytes[0] == 0xef && Bytes[1] == 0xbb && Bytes[2] == 0xbf) { return 3; }
			return 0;
		};
		FReviewedSource Written;
		if (!Written.Load(Source.Path, Error) || !Written.Text.Equals(Rewritten, ESearchCase::CaseSensitive)
			|| Encoding(Written.Bytes) != Encoding(Source.Bytes))
		{
			Error = TEXT("Cannot verify saved text. Build cancelled. Inspect the current source and backup at ") + Backup + TEXT(". ") + Error;
			return false;
		}
		// The watcher should still process a different save made while compilation is waiting.
		const FString Hash = FOwnWriteLedger::HashBytes(Written.Bytes);
		FSourceWatcher::IgnoreOwnWrite(Written.Path, Hash);
		const bool bBuilt = BuildReviewed(System, Written, Package, Error);
		if (Written.IsCurrent()) { FSourceWatcher::IgnoreOwnWrite(Written.Path, Hash); }
		if (!bBuilt) { Error += TEXT(" Source backup: ") + Backup; }
		return bBuilt;
	}
}
