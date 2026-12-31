#include "Native/DreamFXScopesInternal.h"

#include "Diff/DreamFXBuildSafetyGate.h"
#include "Diff/DreamFXLossReview.h"
#include "DreamFXParser.h"
#include "Generation/DreamFXEmitterMerge.h"
#include "Generation/DreamFXProvenance.h"
#include "Generation/DreamFXSystemInheritance.h"
#include "HAL/FileManager.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Native/DreamFXPackageRevision.h"
#include "Materials/MaterialParameterCollection.h"
#include "NiagaraEffectType.h"
#include "NiagaraEmitter.h"
#include "NiagaraParameterCollection.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "Workspace/DreamFXSourceDependencies.h"

namespace UE::DreamFX::Editor::SourceScopes
{
	FString Digest(const FString& Value)
	{
		// This is a change detector. HashSourceText would erase changes in newline spelling.
		return FMD5::HashBytes(reinterpret_cast<const uint8*>(*Value), uint64(Value.Len()) * sizeof(TCHAR));
	}

	FString FSnapshot::Revision(const FString& Scope) const
	{
		return Digest(Fingerprint + Scope);
	}

	static FString BytesHash(const FReviewedSource& Source)
	{
		return FMD5::HashBytes(Source.Bytes.GetData(), Source.Bytes.Num());
	}

	static FString FileDigest(const FString& File)
	{
		const FMD5Hash Hash = FMD5Hash::HashFile(*File);
		return Hash.IsValid() ? BytesToHex(Hash.GetBytes(), Hash.GetSize()) : FString();
	}

	// An object property on the target records only a path. The referenced object can change in
	// memory while that path, the system facts and all files on disk remain identical.
	static void TrackObject(const UObject& Asset, TArray<FString>& Packages, TArray<FString>& Keys)
	{
		Packages.AddUnique(Asset.GetOutermost()->GetName());
		Keys.Add(Digest(Asset.GetPathName()) + FString::FromInt(GetTypeHash(FObjectKey(&Asset))));
	}

	static void TrackEffectType(const UNiagaraEffectType& Effect, TArray<FString>& Packages, TArray<FString>& Keys)
	{
		TrackObject(Effect, Packages, Keys);
		// ExportText can round nearby float values to the same decimal spelling.
		for (const FNiagaraSystemScalabilitySettings& Tier : Effect.GetSystemScalabilitySettings().Settings)
		{
			const float Budget = Tier.BudgetScaling.MaxGlobalBudgetUsage;
			Keys.Add(FMD5::HashBytes(reinterpret_cast<const uint8*>(&Budget), sizeof(Budget)));
		}
		for (TFieldIterator<FProperty> It(Effect.GetClass()); It; ++It)
		{
			if (!It->HasAnyPropertyFlags(CPF_Edit) || It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated)) { continue; }
			for (int32 I = 0; I < It->ArrayDim; ++I)
			{
				FString Value;
				It->ExportText_InContainer(I, Value, &Effect, &Effect, nullptr, PPF_Delimited);
				Keys.Add(Digest(It->GetName() + TEXT("=") + Value));
			}
		}
	}

	static void TrackInstance(const UNiagaraParameterCollectionInstance& Instance,
		TArray<FString>& Packages, TArray<FString>& Keys)
	{
		TrackObject(Instance, Packages, Keys);
		const FNiagaraParameterStore& Store = Instance.GetParameterStore();
		const TArray<uint8>& Data = Store.GetParameterDataArray();
		if (!Data.IsEmpty()) { Keys.Add(FMD5::HashBytes(Data.GetData(), Data.Num())); }
		for (const FNiagaraVariableWithOffset& Var : Store.ReadParameterVariables())
		{
			Keys.Add(Digest(Var.GetName().ToString() + TEXT(":") + Var.GetType().GetName()));
		}
		for (const FNiagaraVariable& Var : Instance.OverridenParameters)
		{
			Keys.Add(TEXT("override:") + Digest(Var.GetName().ToString()));
		}
		for (const TObjectPtr<UObject>& Object : Store.GetUObjects())
		{
			Keys.Add(Digest(GetPathNameSafe(Object.Get())));
		}
	}

	static void TrackCollection(const UNiagaraParameterCollection& Collection,
		TArray<FString>& Packages, TArray<FString>& Keys)
	{
		TrackObject(Collection, Packages, Keys);
		Keys.Add(Digest(Collection.GetNamespace().ToString()));
		if (const auto* Defaults = Collection.GetDefaultInstance()) { TrackInstance(*Defaults, Packages, Keys); }
		if (const auto* Material = Collection.GetSourceCollection()) { TrackObject(*Material, Packages, Keys); }
	}

	// The live script getter may load an asset and remove paths from the compiled script. Inspect
	// the existing array directly instead. The system override list likewise has no public enumerator.
	static bool ObjectArray(const UObject& Owner, const TCHAR* Field, TFunctionRef<void(UObject*)> Visit)
	{
		const auto* Array = FindFProperty<FArrayProperty>(Owner.GetClass(), Field);
		const auto* Object = Array ? CastField<FObjectPropertyBase>(Array->Inner) : nullptr;
		if (!Object) { return false; }
		FScriptArrayHelper Values(Array, Array->ContainerPtrToValuePtr<void>(&Owner));
		for (int32 I = 0; I < Values.Num(); ++I) { Visit(Object->GetObjectPropertyValue(Values.GetRawPtr(I))); }
		return true;
	}

	static void TrackParentAndCollectionReferences(UNiagaraSystem& Target, TArray<FString>& Packages,
		TArray<FString>& Keys, FString& ReadOnly)
	{
		TSet<const UNiagaraParameterCollection*> Seen;
		auto Collection = [&](const UNiagaraParameterCollection* Asset)
		{
			if (!Asset || Seen.Contains(Asset)) { return; }
			Seen.Add(Asset);
			TrackCollection(*Asset, Packages, Keys);
		};
		auto Instance = [&](UObject* Object)
		{
			if (const auto* Override = Cast<UNiagaraParameterCollectionInstance>(Object))
			{
				TrackInstance(*Override, Packages, Keys);
				Collection(Override->GetParent());
			}
			else if (Object) { Collection(Cast<UNiagaraParameterCollection>(Object)); }
		};
		if (!ObjectArray(Target, TEXT("ParameterCollectionOverrides"), Instance))
		{
			ReadOnly = TEXT("Cannot verify parameter collection overrides on this engine.");
		}
		for (const TObjectPtr<UObject>& Object : Target.GetExposedParameters().GetUObjects()) { Instance(Object.Get()); }

		TArray<UNiagaraScript*> Scripts = { Target.GetSystemSpawnScript(), Target.GetSystemUpdateScript() };
		for (const FNiagaraEmitterHandle& Handle : Target.GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			TSet<UNiagaraEmitter*> Chain;
			while (Data)
			{
				Data->GetScripts(Scripts, false);
				const FVersionedNiagaraEmitter Parent = Data->GetParent();
				if (!Parent.Emitter) { break; }
				if (Chain.Contains(Parent.Emitter.Get()) || !Parent.Emitter->FindVersionData(Parent.Version))
				{
					ReadOnly = TEXT("Cannot resolve native parent chain: ") + Parent.Emitter->GetPathName();
					break;
				}
				Chain.Add(Parent.Emitter.Get());
				TrackObject(*Parent.Emitter.Get(), Packages, Keys);
				Keys.Add(Parent.Version.ToString() + Parent.Emitter->GetChangeId().ToString());
				Data = Parent.GetEmitterData();
				if (!Data) { ReadOnly = TEXT("Missing native parent data."); }
			}
		}
		for (const UNiagaraScript* Script : Scripts)
		{
			if (!Script) { continue; }
			if (!ObjectArray(*Script, TEXT("CachedParameterCollectionReferences"), Instance))
			{
				ReadOnly = TEXT("Cannot verify compiled collection references on this engine.");
			}
			for (const FString& Path : Script->GetVMExecutableData().ParameterCollectionPaths)
			{
				Packages.AddUnique(FPackageName::ObjectPathToPackageName(Path));
				Collection(FindObject<UNiagaraParameterCollection>(nullptr, *Path));
			}
		}
	}

	static bool UniqueSource(const FString& Name, const TArray<FString>& Paths, FString& Resolved, FString& Error)
	{
		if (Name.IsEmpty()) { Error = TEXT("Expected source file."); return false; }
		const FString Full = FPaths::ConvertRelativePathToFull(FPaths::ConvertRelativePathToFull(FPaths::ProjectDir()), Name);
		const bool bShort = FPaths::GetCleanFilename(Name) == Name;
		TArray<FString> Matches;
		for (const FString& Candidate : Paths)
		{
			if (FPaths::IsSamePath(Candidate, Full)
				|| (bShort && FPaths::GetCleanFilename(Candidate).Equals(Name, ESearchCase::IgnoreCase)))
			{
				Matches.AddUnique(Candidate);
			}
		}
		if (Matches.Num() != 1)
		{
			Error = Matches.IsEmpty() ? TEXT("Source must exist in a configured DreamFX source root: ") + Name
				: TEXT("Ambiguous source. Supply an exact path: ") + FString::Join(Matches, TEXT(", "));
			return false;
		}
		Resolved = Matches[0];
		return true;
	}

	bool FSnapshot::Read(const TSharedRef<FJsonObject>& Request, FString& Error)
	{
		FString Name, File;
		TArray<FString> Paths;
		FDreamFXPaths::FindSourceFiles(Paths);
		Request->TryGetStringField(TEXT("source"), Name);
		if (!UniqueSource(Name, Paths, File, Error) || !Source.Load(File, Error)) { return false; }
		bBuffer = Request->HasField(TEXT("buffer")) || Request->HasField(TEXT("bufferRevision"));
		if (bBuffer)
		{
			if (!Request->HasTypedField<EJson::String>(TEXT("buffer"))
				|| !Request->HasTypedField<EJson::String>(TEXT("bufferRevision"))
				|| !Request->TryGetStringField(TEXT("buffer"), Text)
				|| !Request->TryGetStringField(TEXT("bufferRevision"), BufferRevision) || BufferRevision.IsEmpty()
				|| FCString::Strlen(*Text) != Text.Len())
			{
				Error = TEXT("Supply buffer and its non-empty bufferRevision together as strings.");
				return false;
			}
		}
		else { Text = Source.Text; }

		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Text, File, Raw, Diagnostics)) { Error = Diagnostics.FormatAll(); return false; }

		// Resolve only references inside discovery roots, including references from a supplied buffer.
		// Collect the layers before flattening so emitter declarations keep their own file and end.
		TMap<FName, int32> EmitterEnds;
		auto Reference = [&](const FString& Ref, const FString& Origin, const TCHAR* Extension, FString& Resolved)
		{
			if (!FDreamFXPaths::ResolveSourceReference(Ref, Origin, Extension, Resolved, Error)) { return false; }
			if (!Paths.ContainsByPredicate([&](const FString& Known) { return FPaths::IsSamePath(Known, Resolved); }))
			{
				Error = TEXT("Dependency is outside the discovered DreamFX sources: ") + Ref;
				return false;
			}
			if (!Files.Contains(Resolved))
			{
				FReviewedSource Other;
				if (!Other.Load(Resolved, Error)) { return false; }
				Files.Add(Resolved, MoveTemp(Other));
				Dependencies.Add(Resolved);
			}
			return true;
		};
		FDocument Layer = Raw;
		TSet<FString> Seen;
		for (;;)
		{
			if (Seen.Contains(Layer.SourceFilePath) || Seen.Num() >= 128)
			{
				Error = TEXT("Cyclic or too deep source inheritance at ") + Layer.SourceFilePath;
				return false;
			}
			Seen.Add(Layer.SourceFilePath);
			for (const FEmitter& E : Layer.Emitters)
			{
				const FName Key(*E.Name);
				if (!EmitterOwners.Contains(Key))
				{
					EmitterOwners.Add(Key, Layer.SourceFilePath);
					EmitterEnds.Add(Key, E.EndOffset);
				}
			}
			if (Layer.ParentPath.IsEmpty()) { break; }
			FString Parent;
			if (!Reference(Layer.ParentPath, Layer.SourceFilePath, TEXT(".dfs"), Parent)) { return false; }
			Layer = {};
			if (!FParser::ParseText(Files.FindChecked(Parent).Text, Parent, Layer, Diagnostics))
			{
				Error = Diagnostics.FormatAll();
				return false;
			}
		}
		if (!ResolveSystemInheritance(Raw, Effective, Diagnostics)) { Error = Diagnostics.FormatAll(); return false; }
		TArray<FString> PackageDependencies;
		for (FEmitter& E : Effective.Emitters)
		{
			if (!E.FromPath.IsEmpty())
			{
				FString Ref;
				if (!Reference(E.FromPath, E.FromSourceFile, TEXT(".dfe"), Ref)) { return false; }
				FDocument Fragment;
				FEmitter Merged;
				if (!FParser::ParseText(Files.FindChecked(Ref).Text, Ref, Fragment, Diagnostics)
					|| Fragment.Kind != EDocumentKind::Emitter
					|| !MergeEmitterDefinitions(Fragment.EmitterDefinition, E, Merged, Diagnostics))
				{
					Error = TEXT("Cannot merge emitter from ") + Ref + TEXT(". ") + Diagnostics.FormatAll();
					return false;
				}
				E = MoveTemp(Merged);
			}
			const int32* End = EmitterEnds.Find(FName(*E.Name));
			if (!End) { Error = TEXT("Emitter changed while reading. Read again."); return false; }
			E.EndOffset = *End;
			if (!E.NativeParentPath.IsEmpty())
			{
				FString Parent, Why;
				if (FDreamFXPaths::ResolveAssetPath(E.NativeParentPath, Raw.Root, Parent, Why))
				{
					PackageDependencies.AddUnique(FPackageName::ObjectPathToPackageName(Parent));
				}
				else { ReadOnly = Why; }
			}
		}
		if (!Index(Error)) { return false; }

		FSourceDependencyIndex IndexOfConsumers;
		IndexOfConsumers.Refresh(Paths);
		TSet<FString> Affected;
		IndexOfConsumers.FindDependents({ File }, Affected);
		const TSet<FString>& Uncertain = IndexOfConsumers.GetUncertainParents();
		Consumers = Affected.Array();
		Consumers.Sort();

		static const FString Session = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		TArray<FString> Keys = { Session, Digest(FPaths::ConvertRelativePathToFull(FPaths::ProjectDir())),
			Digest(File), Digest(BufferRevision) };
		for (const FString& Dependency : Dependencies)
		{
			const FReviewedSource& Other = Files.FindChecked(Dependency);
			if (!Other.IsCurrent()) { Error = TEXT("Dependency changed while reading: ") + Dependency; return false; }
			Keys.Add(Digest(Dependency) + BytesHash(Other));
		}
		for (const FString& Consumer : Consumers) { Keys.Add(Digest(Consumer)); }
		TArray<FString> Unknown = Uncertain.Array();
		Unknown.Sort();
		for (const FString& Path : Unknown) { Keys.Add(TEXT("?") + Digest(Path)); }
		// A .dfm may be referenced through short-name lookup. A new match can change resolution.
		for (const FString& Path : Paths)
		{
			if (!Path.EndsWith(TEXT(".dfm"))) { continue; }
			const FString Hash = FileDigest(Path);
			if (Hash.IsEmpty()) { ReadOnly = TEXT("Cannot fingerprint module source: ") + Path; }
			Keys.Add(Digest(Path) + Hash);
		}

		FString Mount, TargetError;
		if (Raw.Kind != EDocumentKind::System) { ReadOnly = TEXT("Only a local system declaration can be edited."); }
		else if (!FDreamFXPaths::ResolveRootMountPoint(Raw.Root, Mount, TargetError)) { ReadOnly = TargetError; }
		else
		{
			FString Relative = Raw.Name;
			Relative.RemoveFromStart(TEXT("/"));
			Package = Mount / Relative;
			if (!FPackageName::IsValidLongPackageName(Package))
			{
				Error = TEXT("Invalid target package: ") + Package;
				return false;
			}
			PackageDependencies.AddUnique(Package);
			System = FindObject<UNiagaraSystem>(nullptr, *FDreamFXPaths::ToObjectPath(Package));
			if (System.IsValid())
			{
				TrackParentAndCollectionReferences(*System.Get(), PackageDependencies, Keys, ReadOnly);
				if (const UNiagaraEffectType* Effect = System->GetEffectType())
				{
					TrackEffectType(*Effect, PackageDependencies, Keys);
				}
			}
			FProvenanceStamp Stamp;
			if (!System.IsValid()) { ReadOnly = TEXT("Open the generated system in this editor before disk edits."); }
			else if (!FProvenance::Read(System.Get(), Stamp) || !FProvenance::IsSourceLocationCurrent(System.Get(), File))
			{
				ReadOnly = TEXT("Target is unmanaged or belongs to a different source.");
			}
			else
			{
				Keys.Add(FString::FromInt(GetTypeHash(FObjectKey(System.Get()))));
				Keys.Add(Digest(Stamp.SourceHash + Stamp.PlanDigest + Stamp.GeneratorVersion));
				Keys.Add(FBuildSafetyGate::HashFacts(FBuildSafetyGate::Capture(System.Get()).Facts));
				if (const UNiagaraEffectType* Type = System->GetEffectType())
				{
					PackageDependencies.AddUnique(Type->GetOutermost()->GetName());
				}
				for (const FString& Path : Stamp.ModuleDependencies)
				{
					PackageDependencies.AddUnique(FPackageName::ObjectPathToPackageName(Path));
				}
			}
		}
		PackageDependencies.Sort();
		for (const FString& Path : PackageDependencies)
		{
			FString Filename;
			FString Hash;
			TArray<FLossReview::FFile> Segments;
			if (FPackageName::TryConvertLongPackageNameToFilename(Path, Filename, FPackageName::GetAssetPackageExtension())
				&& FLossReview::ReadPackage(Filename, Segments))
			{
				for (const FLossReview::FFile& Segment : Segments) { Hash += Segment.Extension + Segment.Sha1; }
			}
			if (Hash.IsEmpty()) { ReadOnly = TEXT("Missing or unreadable package: ") + Path; }
			UPackage* Loaded = FindPackage(nullptr, *Path);
			FString Reason;
			if (Loaded && !HasCurrentSavedPackage(Loaded, Reason))
			{
				ReadOnly = Reason;
				// A newly loaded stale object must invalidate a review even if
				// the disk files did not change during transient compilation.
				Keys.Add(Digest(Path + Reason));
			}
			const bool bModified = Loaded && Loaded->IsDirty();
			if (Path == Package) { bDirty = bModified; }
			else { Dependencies.AddUnique(Path); }
			if (bModified) { ReadOnly = TEXT("Unsaved package: ") + Path; }
			Keys.Add(Digest(Path) + Hash + (bModified ? TEXT("+") : TEXT("-")));
		}
		if (!Effective.DynamicMeshes.IsEmpty()) { ReadOnly = TEXT("DynamicMesh generation requires a separate build."); }
		if (!Unknown.IsEmpty()) { ReadOnly = TEXT("Cannot verify possible source parents. Check ") + Unknown[0]; }
		if (!Consumers.IsEmpty()) { ReadOnly = TEXT("Shared definition. Override it in a single consumer."); }
		if (!FPaths::IsUnderDirectory(File, FDreamFXPaths::GetProjectSourceDirectory())
			|| !Package.StartsWith(TEXT("/Game/")) || !File.EndsWith(TEXT(".dfs")))
		{
			ReadOnly = TEXT("Disk edits require a project .dfs targeting /Game.");
		}
		if (IFileManager::Get().IsReadOnly(*File)) { ReadOnly = TEXT("Source is read-only."); }
		if (IsRunningCommandlet() && !GIsAutomationTesting)
		{
			ReadOnly = TEXT("Use the connected editor for disk edits.");
		}
		if (bBuffer) { ReadOnly = TEXT("The caller owns the buffer. Apply the returned replacements there."); }
		if (!Source.IsCurrent()) { Error = TEXT("Source changed while reading. Read again."); return false; }
		Context = Digest(FString::Join(Keys, TEXT("|")));
		Fingerprint = Digest(Context + BytesHash(Source) + Digest(Text));
		return true;
	}
}
