#include "Native/DreamFXObservation.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Commandlet/DreamFXCapturePass.h"
#include "Commandlet/DreamFXCaptureSettings.h"
#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "NiagaraSystem.h"
#include "Serialization/JsonSerializer.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor
{
	TSharedRef<FJsonObject> InspectCompile(UNiagaraSystem* Copy, bool bStrictGpu)
	{
		FCompileStateInfo State;
		TArray<FString> Errors;
		for (int32 Pass = 0; Pass < 2; ++Pass)
		{
			FNiagaraAdapter::RequestCompileAsync(Copy, true);
			if (!FNiagaraAdapter::WaitAndCollect(Copy, true, State, Errors, bStrictGpu)) { break; }
			TArray<FString> Stale;
			if (FNiagaraAdapter::VerifyCompiledStateCurrent(Copy, Stale)) { break; }
			if (Pass == 1)
			{
				State.Validation.bSucceeded = false;
				State.Validation.CpuVm = ECompileCheck::Failed;
				Errors.Add(TEXT("Stale after renderer binding refresh: ") + FString::Join(Stale, TEXT(", ")));
			}
		}
		auto Report = State.Validation.ToJson();
		Report->SetStringField(TEXT("status"), State.StatusName);
		Report->SetStringField(TEXT("diagnostics"), FString::Join(Errors, TEXT("\n")));
		return Report;
	}
}

namespace UE::DreamFX::Editor::Observation
{
	using FObject = TSharedRef<FJsonObject>;
	using FValues = TArray<TSharedPtr<FJsonValue>>;

	struct FSample
	{
		FObject Report = MakeShared<FJsonObject>();
		TArray<TArray<FColor>> Pixels;
		bool bVisible = false;
		bool bChanging = false;
	};

	static UNiagaraSystem* Resolve(const FObject& Request, const TCHAR* Field, FString& Error)
	{
		FString Path;
		if (!Request->HasTypedField<EJson::String>(Field) || !Request->TryGetStringField(Field, Path)
			|| Path.IsEmpty() || Path.Contains(TEXT(":")))
		{
			Error = FString(Field) + TEXT(" must be an exact top-level Niagara system path.");
			return nullptr;
		}
		if (!Path.Contains(TEXT(".")) && FPackageName::IsValidLongPackageName(Path, true))
		{
			Path += TEXT(".") + FPackageName::GetShortName(Path);
		}
		const FString Package = FPackageName::ObjectPathToPackageName(Path);
		if (!FPackageName::IsValidObjectPath(Path) || !FPackageName::IsValidLongPackageName(Package, true)
			|| Path != Package + TEXT(".") + FPackageName::GetShortName(Package))
		{
			Error = TEXT("Invalid package or object path: ") + Path;
			return nullptr;
		}
		auto* System = FindObject<UNiagaraSystem>(nullptr, *Path);
		if (!System && FPackageName::DoesPackageExist(Package))
		{
			System = LoadObject<UNiagaraSystem>(nullptr, *Path, nullptr, LOAD_NoRedirects | LOAD_NoWarn);
		}
		if (!IsValid(System) || !System->IsAsset() || System->GetPathName() != Path || System->IsTemplate())
		{
			Error = TEXT("No exact live Niagara system at ") + Path;
			return nullptr;
		}
		return System;
	}

	static TStrongObjectPtr<UNiagaraSystem> Isolate(UNiagaraSystem* Asset)
	{
		TStrongObjectPtr<UNiagaraSystem> Copy(DuplicateObject<UNiagaraSystem>(Asset, GetTransientPackage()));
		if (Copy)
		{
			Copy->ClearFlags(RF_Public | RF_Standalone);
			Copy->SetFlags(RF_Transient);
		}
		return Copy;
	}

	static bool ReadFrames(UNiagaraSystem* Copy, UNiagaraSystem* Original, FSample& Sample, const FString& Folder,
		const FString& Label, FString& Error)
	{
		Capture::FSettings Settings;
		Settings.Asset = Original->GetPathName();
		Settings.Seed = 42;
		Settings.Frames = 12;
		Settings.Width = 448;
		Settings.Height = 252;
		Settings.Step = 1.0 / 60.0;
		Settings.Stride = 2;
		Settings.Warmup = 1;
		Settings.Describe(*Sample.Report);
		Sample.Report->SetNumberField(TEXT("version"), 1);
		Sample.Report->SetStringField(TEXT("rhi"), GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None"));
		Sample.Report->SetStringField(TEXT("gpu"), GRHIAdapterName);
		Sample.Report->SetStringField(TEXT("role"), Label);
		FValues Frames;
		const FString Directory = Folder.IsEmpty() ? FString() : Folder / Label;
		if (!Directory.IsEmpty() && (IFileManager::Get().DirectoryExists(*Directory)
			|| !IFileManager::Get().MakeDirectory(*Directory, true)))
		{
			Error = TEXT("Cannot reserve the capture directory.");
			return false;
		}
		Error = Capture::RenderPass(Copy, Settings, Directory, *Sample.Report, Frames, &Sample.Pixels);
		for (int32 I = 0; I < Sample.Pixels.Num(); ++I)
		{
			Sample.bVisible |= !Frames[I]->AsObject()->GetBoolField(TEXT("blank"));
			Sample.bChanging |= I && Sample.Pixels[I] != Sample.Pixels[I-1];
		}
		Sample.Report->SetBoolField(TEXT("visible"), Sample.bVisible);
		Sample.Report->SetBoolField(TEXT("changing"), Sample.bChanging);
		if (Error.IsEmpty() && Sample.Pixels.Num() != Settings.Frames) { Error = TEXT("Incomplete capture."); }
		Sample.Report->SetArrayField(TEXT("frames"), Frames);
		Sample.Report->SetBoolField(TEXT("ok"), Error.IsEmpty());
		Sample.Report->SetStringField(TEXT("error"), Error);
		if (!Directory.IsEmpty())
		{
			FString Text;
			if (!FJsonSerializer::Serialize(Sample.Report, TJsonWriterFactory<>::Create(&Text))
				|| !FFileHelper::SaveStringToFile(Text, *(Directory / TEXT("capture.json")),
					FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_NoReplaceExisting))
			{
				Error = TEXT("Could not save the capture manifest. Retain the directory for inspection.");
				return false;
			}
		}
		return Error.IsEmpty();
	}

	// The fast in-editor check uses exact RGB equality and no lossy codec. The offline
	// visual-diff command can also score the saved captures with configurable tolerances.
	static FObject Compare(const FSample& Base, const FSample& Other)
	{
		auto Stats = MakeShared<FJsonObject>();
		int32 First = INDEX_NONE, Worst = INDEX_NONE, MaxDelta = 0;
		int64 Largest = 0;
		FValues Rows;
		for (int32 Frame = 0; Frame < Base.Pixels.Num(); ++Frame)
		{
			int32 Changed = 0, Peak = 0;
			int64 Sum = 0;
			for (int32 I = 0; I < Base.Pixels[Frame].Num(); ++I)
			{
				const FColor A = Base.Pixels[Frame][I], B = Other.Pixels[Frame][I];
				const int32 R = FMath::Abs(int32(A.R) - int32(B.R));
				const int32 G = FMath::Abs(int32(A.G) - int32(B.G));
				const int32 Blue = FMath::Abs(int32(A.B) - int32(B.B));
				const int32 D = FMath::Max3(R, G, Blue);
				Peak = FMath::Max(Peak, D);
				Sum += R + G + Blue;
				Changed += D > 0;
			}
			if (Changed && First == INDEX_NONE) { First = Frame; }
			if (Sum > Largest) { Largest = Sum; Worst = Frame; }
			MaxDelta = FMath::Max(MaxDelta, Peak);
			const auto Row = MakeShared<FJsonObject>();
			Row->SetNumberField(TEXT("index"), Frame);
			Row->SetNumberField(TEXT("differentPixels"), Changed);
			Row->SetNumberField(TEXT("maximumChannelDelta"), Peak);
			Row->SetNumberField(TEXT("meanAbsoluteError"), double(Sum) / (Base.Pixels[Frame].Num() * 3.0));
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Stats->SetArrayField(TEXT("frames"), Rows);
		Stats->SetNumberField(TEXT("firstDifference"), First);
		Stats->SetNumberField(TEXT("worstFrame"), Worst);
		Stats->SetNumberField(TEXT("maximumChannelDelta"), MaxDelta);
		Stats->SetBoolField(TEXT("exact"), First == INDEX_NONE);
		return Stats;
	}
}

bool UE::DreamFX::Editor::RunObservationAction(const TSharedRef<FJsonObject>& Request,
	const TSharedRef<FJsonObject>& Result, FString& Error)
{
	using namespace Observation;
	const FString Action = Request->GetStringField(TEXT("action"));
	const bool bRender = Action == TEXT("preview") || Action == TEXT("visualDiff");
	const bool bCompare = Action == TEXT("visualDiff");
	for (const auto& Item : Request->Values)
	{
		const FString Key(Item.Key);
		if (Key != TEXT("action") && Key != TEXT("requestId") && Key != TEXT("protocol") && Key != TEXT("asset")
			&& Key != TEXT("validation") && !(bRender && Key == TEXT("saveFrames")) && !(bCompare && Key == TEXT("reference")))
		{
			Error = TEXT("Unexpected validation field: ") + Key;
			return false;
		}
	}
	FString Mode = TEXT("cpu");
	bool bSave = false;
	if ((Request->HasField(TEXT("validation")) && (!Request->HasTypedField<EJson::String>(TEXT("validation"))
		|| !Request->TryGetStringField(TEXT("validation"), Mode) || (Mode != TEXT("cpu") && Mode != TEXT("strictGpu"))))
		|| (Request->HasField(TEXT("saveFrames")) && (!Request->HasTypedField<EJson::Boolean>(TEXT("saveFrames"))
		|| !Request->TryGetBoolField(TEXT("saveFrames"), bSave))))
	{
		Error = TEXT("Expected validation cpu or strictGpu and a boolean saveFrames.");
		return false;
	}
	Result->SetStringField(TEXT("verdict"), TEXT("unavailable"));
	if (bRender && (GUsingNullRHI || !GDynamicRHI || !FApp::CanEverRender()
		|| (IsRunningCommandlet() && !IsAllowCommandletRendering())))
	{
		Error = TEXT("No rendering RHI. Use a graphics editor or native -RenderNative.");
		return false;
	}
	TStrongObjectPtr<UNiagaraSystem> Asset(Resolve(Request, TEXT("asset"), Error));
	if (!Asset) { return false; }
	TStrongObjectPtr<UNiagaraSystem> Reference(bCompare ? Resolve(Request, TEXT("reference"), Error) : nullptr);
	if (bCompare && !Reference) { return false; }
	const bool bDirty = Asset->GetOutermost()->IsDirty();
	const bool bRefDirty = Reference && Reference->GetOutermost()->IsDirty();
	Result->SetStringField(TEXT("asset"), Asset->GetPathName());
	Result->SetBoolField(TEXT("unsaved"), bDirty);
	auto Candidate = Isolate(Asset.Get());
	auto Baseline = bCompare ? Isolate(Reference.Get()) : TStrongObjectPtr<UNiagaraSystem>();
	if (!Candidate || (bCompare && !Baseline)) { Error = TEXT("Cannot create the transient systems."); return false; }
	auto Check = [&](UNiagaraSystem* Copy, const TCHAR* Field)
	{
		const auto Report = InspectCompile(Copy, Mode == TEXT("strictGpu"));
		Result->SetObjectField(Field, Report);
		if (!Report->GetBoolField(TEXT("succeeded")))
		{
			Result->SetStringField(TEXT("verdict"), TEXT("compileFailed"));
			Error = FString(Field) + TEXT(": ") + Report->GetStringField(TEXT("status")) + TEXT(" ") + Report->GetStringField(TEXT("diagnostics"));
			return false;
		}
		return true;
	};
	if (!Check(Candidate.Get(), TEXT("compileReport")) || (bCompare && !Check(Baseline.Get(), TEXT("referenceCompileReport")))) { return false; }
	if (!bRender)
	{
		Result->SetStringField(TEXT("verdict"), TEXT("compiled"));
		return true;
	}
	FString Directory;
	if (bSave)
	{
		Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("DreamFX/Observations")
			/ FGuid::NewGuid().ToString(EGuidFormats::Digits));
		if (IFileManager::Get().DirectoryExists(*Directory) || !IFileManager::Get().MakeDirectory(*Directory, true))
		{
			Error = TEXT("Could not create an isolated observations directory.");
			return false;
		}
		Result->SetStringField(TEXT("directory"), Directory);
	}
	const auto Captures = MakeShared<FJsonObject>();
	Result->SetObjectField(TEXT("captures"), Captures);
	auto Record = [&](UNiagaraSystem* Copy, UNiagaraSystem* Original, const TCHAR* Label, FSample& Sample)
	{
		Captures->SetObjectField(Label, Sample.Report);
		if (!ReadFrames(Copy, Original, Sample, Directory, Label, Error))
		{
			if (!Sample.bVisible && !Sample.Pixels.IsEmpty()) { Result->SetStringField(TEXT("verdict"), TEXT("blank")); }
			return false;
		}
		return true;
	};
	FSample A1, A2, B;
	if (bCompare)
	{
		// Each pass gets an independent world, component and particle stores.
		if (!Record(Baseline.Get(), Reference.Get(), TEXT("reference"), A1)
			|| !Record(Baseline.Get(), Reference.Get(), TEXT("control"), A2)) { return false; }
	}
	if (!Record(Candidate.Get(), Asset.Get(), TEXT("candidate"), B)) { return false; }
	if (Asset->GetOutermost()->IsDirty() != bDirty || (Reference && Reference->GetOutermost()->IsDirty() != bRefDirty))
	{
		Error = TEXT("The live package changed during capture. Review again.");
		return false;
	}
	if (bCompare)
	{
		const auto Replay = Compare(A1, A2);
		const auto Comparison = Compare(A1, B);
		Result->SetObjectField(TEXT("baselineReplay"), Replay);
		Result->SetObjectField(TEXT("comparison"), Comparison);
		if (!Replay->GetBoolField(TEXT("exact")) || !A1.bChanging || !A2.bChanging)
		{
			Result->SetStringField(TEXT("verdict"), TEXT("inconclusive"));
			Error = TEXT("The reference is frozen or differs from its own replay.");
			return false;
		}
		if (!Comparison->GetBoolField(TEXT("exact")))
		{
			Result->SetStringField(TEXT("verdict"), B.bChanging ? TEXT("different") : TEXT("frozen"));
			Error = TEXT("Candidate RGB differs from the stable reference.");
			return false;
		}
	}
	if (!B.bChanging)
	{
		Result->SetStringField(TEXT("verdict"), TEXT("frozen"));
		Error = TEXT("The captured sequence did not change.");
		return false;
	}
	Result->SetStringField(TEXT("verdict"), bCompare ? TEXT("exact") : TEXT("preview"));
	return true;
}
