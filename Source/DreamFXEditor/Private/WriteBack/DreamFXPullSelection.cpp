#include "WriteBack/DreamFXPullSelection.h"

#include "DreamFXParser.h"
#include "Generation/DreamFXProvenance.h"
#include "Misc/Paths.h"
#include "NiagaraSystem.h"
#include "SourceFiles/DreamFXPaths.h"
#include "Workspace/DreamFXSourceWatcher.h"

namespace UE::DreamFX::Editor
{
	bool FPullSelection::Read(UNiagaraSystem* System, FString& Error)
	{
		*this = {};
		FProvenanceStamp Stamp;
		FString File;
		if (!IsValid(System) || !FProvenance::Read(System, Stamp) || !FProvenance::ResolveSourceFile(Stamp, File)
			|| !FPaths::GetExtension(File).Equals(TEXT("dfs"), ESearchCase::IgnoreCase))
		{
			Error = TEXT("This system has no generated .dfs source available on disk.");
			return false;
		}
		if (!Source.Load(File, Error) || !Baseline.Load(FPuller::BaselinePathFor(Source.Path), Error))
		{
			return false;
		}
		Error.Reset(); // No baseline on the first run is expected.
		Diagnostics.SetFile(Source.Path);
		FString Ignored;
		if (!FPuller::PullText(Source.Text, Source.Path, nullptr, FPullOptions(), Baseline, Diagnostics, Preview, Ignored)
			|| Diagnostics.HasErrors())
		{
			Error = Diagnostics.FormatAll();
			return false;
		}
		if (FDreamFXPaths::ToObjectPath(Preview.AssetPath) != System->GetPathName())
		{
			Error = TEXT("This .dfs now targets a different system. Check its Name and Root before writing back.");
			return false;
		}
		return true;
	}

	bool FPullSelection::Apply(UNiagaraSystem* System, const TSet<int32>& Selected, FString& Backup, FString& Message) const
	{
		Backup.Reset();
		Message.Reset();
		if (!Preview.bSucceeded || Selected.IsEmpty())
		{
			Message = TEXT("Select at least one value before saving.");
			return false;
		}

		// Re-run the read so that a change in the live Niagara system, source bytes, or the
		// bridge's baseline cannot silently redirect a checkbox to another field.
		FPullSelection Current;
		if (!Current.Read(System, Message))
		{
			return false;
		}
		const FPullResult& Fresh = Current.Preview;
		if (!FPaths::IsSamePath(Source.Path, Current.Source.Path) || Source.Bytes != Current.Source.Bytes
			|| Preview.AssetPath != Fresh.AssetPath || Baseline.bLoaded != Current.Baseline.bLoaded
			|| !Baseline.Records.OrderIndependentCompareEqual(Current.Baseline.Records)
			|| !Preview.ObservedRecords.OrderIndependentCompareEqual(Fresh.ObservedRecords)
			|| Preview.Changes.Num() != Fresh.Changes.Num())
		{
			Message = TEXT("The source, baseline or asset changed. Refresh and review your selection.");
			return false;
		}

		FPullBaseline Next;
		Next.Path = Baseline.Path;
		Next.Records = Fresh.ObservedRecords;
		FString Rewritten = Source.Text;
		int32 Written = 0;
		int32 Boundary = Rewritten.Len();
		for (int32 Index = Fresh.Changes.Num() - 1; Index >= 0; --Index)
		{
			const FPullChange& Change = Fresh.Changes[Index];
			const FPullChange& Seen = Preview.Changes[Index];
			if (Change.Start != Seen.Start || Change.End != Seen.End || Change.Start < 0 || Change.End > Boundary
				|| Change.Scope != Seen.Scope || Change.Key != Seen.Key || Change.Address != Seen.Address
				|| !Change.Text.Equals(Seen.Text, ESearchCase::CaseSensitive)
				|| !Change.Old.Equals(Seen.Old, ESearchCase::CaseSensitive))
			{
				Message = TEXT("The edits changed or overlap. Refresh and review your selection.");
				return false;
			}
			Boundary = Change.Start;
			if (!Selected.Contains(Index))
			{
				Next.Retain(Change.Scope, Change.Key, Baseline);
				continue;
			}
			Rewritten = Rewritten.Left(Change.Start) + Change.Text + Rewritten.Mid(Change.End);
			++Written;
		}
		if (Written != Selected.Num() || Rewritten.Equals(Source.Text, ESearchCase::CaseSensitive))
		{
			Message = TEXT("Selection is no longer valid. Refresh the preview.");
			return false;
		}

		FDocument Checked;
		FDiagnosticSink Check;
		if (!FParser::ParseText(Rewritten, Source.Path, Checked, Check) || Check.HasErrors())
		{
			Message = TEXT("The selected edits do not parse. Source unchanged.\n") + Check.FormatAll();
			return false;
		}
		const FString Destination = FPaths::ProjectSavedDir() / TEXT("DreamFX/Pull/Reviews")
			/ FGuid::NewGuid().ToString(EGuidFormats::Digits) / FPaths::GetCleanFilename(Source.Path);
		if (!Source.Save(Rewritten, Destination, Message))
		{
			return false;
		}
		Backup = FPaths::ConvertRelativePathToFull(Destination);
		FSourceWatcher::IgnoreOwnWrite(Source.Path);
		FString Why;
		if (!Next.Save(Why))
		{
			// Source already committed. A second click is not a recovery action.
			Message = TEXT("Source saved, but its baseline could not be updated. ") + Why;
		}
		return true;
	}
}
