#include "Workbench/DreamFXTemplates.h"

#include "DreamFXParser.h"
#include "NiagaraSystem.h"
#include "Workbench/DreamFXTuning.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "SourceFiles/DreamFXPaths.h"
#include "UI/DreamFXAssetCommands.h"
#include "Generation/DreamFXGenerator.h"
#include "Workspace/DreamFXOwnWriteLedger.h"
#include "Workspace/DreamFXSourceWatcher.h"

#define LOCTEXT_NAMESPACE "DreamFXTemplates"

namespace UE::DreamFX::Editor
{
	TConstArrayView<FWorkbenchTemplate> FWorkbenchTemplates::All()
	{
		static const FWorkbenchTemplate Catalog[] = {
			{ TEXT("NS_Cinder"), LOCTEXT("Cinder", "Cinder burst"),
				LOCTEXT("CinderHint", "Impact sparks  /  burst count, speed and gravity"), FLinearColor(1.f, .33f, .075f) },
			{ TEXT("NS_Tide"), LOCTEXT("Tide", "Tidal ring"),
				LOCTEXT("TideHint", "Expanding pulse  /  radius, twist and lifetime"), FLinearColor(.1f, .82f, .91f) },
			{ TEXT("NS_Orbit"), LOCTEXT("Orbit", "Orbital helix"),
				LOCTEXT("OrbitHint", "Continuous stream  /  rate, turns and height"), FLinearColor(.72f, .38f, 1.f) }
		};
		return MakeArrayView(Catalog);
	}

	bool FWorkbenchTemplates::Expand(int32 Index, const FString& Name, FString& Text, FString& Error)
	{
		Text.Reset();
		if (!All().IsValidIndex(Index) || Name.IsEmpty() || Name.Len() > 64 ||
			!FChar::IsAlpha(Name[0]) || Name.Len() != FCString::Strlen(*Name) ||
			Name.GetCharArray().ContainsByPredicate([](TCHAR C)
			{
				return C != 0 && (C > 127 || (!FChar::IsAlnum(C) && C != TEXT('_')));
			}))
		{
			Error = TEXT("Use 1-64 letters, digits or underscores, starting with a letter (ASCII).");
			return false;
		}

		if (Name.Equals(TEXT("None"), ESearchCase::IgnoreCase) || !FPaths::ValidatePath(Name))
		{
			Error = TEXT("That name is reserved. Choose another system name.");
			return false;
		}

		const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("DreamFX"));
		const FString& Id = All()[Index].Name;
		if (!Plugin || !FFileHelper::LoadFileToString(Text, *(Plugin->GetBaseDir() / TEXT("Resources/Workbench") / (Id + TEXT(".dfs")))))
		{
			Error = TEXT("Missing template file in DreamFX/Resources/Workbench: ") + Id;
			return false;
		}

		const FString Target = TEXT("Effects/") + Name;
		Text.ReplaceInline(*(TEXT("Effects/") + Id), *Target, ESearchCase::CaseSensitive);
		FDocument Doc;
		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Text, Name + TEXT(".dfs"), Doc, Diagnostics) ||
			Doc.Name != Target || Doc.Root != TEXT("Game") || Doc.Kind != EDocumentKind::System)
		{
			Error = TEXT("Invalid template header or source. ") + Diagnostics.FormatAll();
			return false;
		}
		return true;
	}

	UNiagaraSystem* FWorkbenchTemplates::Preview(int32 Index, FWorkbenchTuning& Tuning, FString& Error)
	{
		FString Text;
		if (!All().IsValidIndex(Index) || !Expand(Index, All()[Index].Name, Text, Error)) { return nullptr; }
		const FString Label = All()[Index].Name + TEXT(".dfs");
		FDocument Document;
		FDiagnosticSink Diagnostics;
		if (!FParser::ParseText(Text, Label, Document, Diagnostics)) { Error = Diagnostics.FormatAll(); return nullptr; }
		FGenerateOptions Options;
		Options.bSave = false;
		Options.bTemplatePreview = true;
		const FGenerateResult Result = FGenerator::Generate(Document, Options, Diagnostics);
		if (!Result.bSucceeded || !Result.System || Diagnostics.HasErrors())
		{
			Error = Diagnostics.FormatAll();
			return nullptr;
		}
		Tuning.Read(Result.System);
		Tuning.Source.Text = MoveTemp(Text);
		Tuning.Source.Path = Label;
		return Result.System;
	}

	UNiagaraSystem* FWorkbenchTemplates::Create(int32 Index, const FString& Name, FString& SourceFile, FString& Error,
		const FWorkbenchTuning* PreviewValues)
	{
		SourceFile.Reset();
		FString Text;
		if (!Expand(Index, Name, Text, Error))
		{
			return nullptr;
		}
		if (PreviewValues)
		{
			// Re-read the actual template before applying offsets from the preview.
			FString Baseline;
			if (!Expand(Index, All()[Index].Name, Baseline, Error) ||
				!Baseline.Equals(PreviewValues->Source.Text, ESearchCase::CaseSensitive))
			{
				Error = TEXT("The template changed. Reload it before creating the system.");
				return nullptr;
			}
			if (PreviewValues->CountChanges() != 0)
			{
				if (!PreviewValues->Rewrite(Text, Error)) { return nullptr; }
				Text.ReplaceInline(*(TEXT("Effects/") + All()[Index].Name), *(TEXT("Effects/") + Name), ESearchCase::CaseSensitive);
			}
		}
		const FString Destination = FDreamFXPaths::GetProjectSourceDirectory() / TEXT("Effects") / (Name + TEXT(".dfs"));
		const FString Package = TEXT("/Game/Effects/") + Name;
		auto HasPackage = [&Package]()
		{
			return FindPackage(nullptr, *Package) != nullptr || FPackageName::DoesPackageExist(Package);
		};

		FDiagnosticSink Diagnostics;
		if (HasPackage() || !FDreamFXCommands::ValidateAdoptDestination(Package, Destination, Diagnostics))
		{
			Error = TEXT("This asset or its source already exists. Choose another name. ") + Diagnostics.FormatAll();
			return nullptr;
		}
		if (!FDreamFXCommands::WriteNewAdoptSource(Destination, Text, Error))
		{
			return nullptr;
		}

		// Use only the reviewed text, including for watcher suppression. A concurrent edit is an ordinary save.
		SourceFile = Destination;
		const FTCHARToUTF8 Bytes(*Text);
		FSourceWatcher::IgnoreOwnWrite(SourceFile, FOwnWriteLedger::HashBytes(
			TArray<uint8>(reinterpret_cast<const uint8*>(Bytes.Get()), Bytes.Length())));
		FSourceWatcher::RefreshSourceRoots(false);
		FDocument Doc;
		FString Current;
		if (!FFileHelper::LoadFileToString(Current, *SourceFile) || !Current.Equals(Text, ESearchCase::CaseSensitive) ||
			!FParser::ParseText(Text, SourceFile, Doc, Diagnostics) || HasPackage())
		{
			Error = TEXT("Destination changed. Build stopped. Check ") + SourceFile;
			return nullptr;
		}
		const FGenerateResult Result = FGenerator::Generate(Doc, FGenerateOptions(), Diagnostics);
		if (!Result.bSucceeded || !Result.System)
		{
			Error = TEXT("Source created at ") + SourceFile + TEXT(". Build failed. ") + Diagnostics.FormatAll();
			return nullptr;
		}
		return Result.System;
	}
}
#undef LOCTEXT_NAMESPACE
