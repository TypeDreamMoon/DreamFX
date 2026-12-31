#include "Workspace/DreamFXSourceDependencies.h"

#include "DreamFXParser.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "SourceFiles/DreamFXPaths.h"

namespace UE::DreamFX::Editor
{
	void FSourceDependencyIndex::Refresh(const TArray<FString>& SourceFiles)
	{
		Reset();
		TArray<FString> Pending;
		for (const FString& File : SourceFiles)
		{
			if (FPaths::GetExtension(File).Equals(TEXT("dfs"), ESearchCase::IgnoreCase))
			{
				const FString FullPath = FPaths::ConvertRelativePathToFull(File);
				TrackedSources.Add(FullPath);
				Pending.AddUnique(FullPath);
			}
		}
		TArray<FString> Visited;
		while (!Pending.IsEmpty())
		{
			const FString SourceFile = Pending.Pop();
			if (Visited.ContainsByPredicate([&SourceFile](const FString& File) { return FPaths::IsSamePath(File, SourceFile); }))
			{
				continue;
			}
			Visited.Add(SourceFile);
			FDocument Document;
			FDiagnosticSink Diagnostics;
			FString Text;
			if (!FFileHelper::LoadFileToString(Text, *SourceFile))
			{
				UncertainParents.Add(SourceFile);
				continue;
			}
			// A syntax error late in the body cannot invalidate a Parent already read from the
			// header, or a completed emitter's from path. Keep those partial results for the
			// reverse index only. Generation still requires a successful parse.
			if (!FParser::ParseText(Text, SourceFile, Document, Diagnostics))
			{
				// If we saw a possible Parent but could not parse its header unambiguously, a
				// source edit cannot prove that it is local. Do not fan out watcher builds for it.
				if (Text.Contains(TEXT("Parent"), ESearchCase::CaseSensitive))
				{
					FDocument Header;
					FDiagnosticSink HeaderDiagnostics;
					int32 Open = INDEX_NONE;
					if (!Text.FindChar(TEXT('{'), Open)
						|| !FParser::ParseText(Text.Left(Open) + TEXT("{}"), SourceFile, Header, HeaderDiagnostics)
						|| Header.ParentPath != Document.ParentPath)
					{
						UncertainParents.Add(SourceFile);
					}
				}
			}
			TArray<FString>& Dependencies = DependenciesBySource.FindOrAdd(SourceFile);
			auto AddReference = [&](const FString& Reference, const TCHAR* Extension, bool bVisitParent)
			{
				if (Reference.IsEmpty()) { return; }
				TArray<FString> Candidates;
				FDreamFXPaths::GetSourceReferenceCandidates(Reference, SourceFile, Extension, Candidates);
				// A missing earlier candidate can later take precedence over today's resolution.
				for (const FString& Candidate : Candidates)
				{
					Dependencies.AddUnique(Candidate);
					if (FPaths::FileExists(Candidate))
					{
						if (bVisitParent) { Pending.Add(Candidate); }
						break;
					}
				}
			};
			AddReference(Document.ParentPath, TEXT(".dfs"), true);
			for (const FEmitter& Emitter : Document.Emitters)
			{
				AddReference(Emitter.FromPath, TEXT(".dfe"), false);
			}
		}
	}

	void FSourceDependencyIndex::GetReferencedFiles(TArray<FString>& OutFiles) const
	{
		for (const TPair<FString, TArray<FString>>& Entry : DependenciesBySource)
		{
			OutFiles.AddUnique(Entry.Key);
			for (const FString& File : Entry.Value) { OutFiles.AddUnique(File); }
		}
	}

	void FSourceDependencyIndex::FindDependents(const TArray<FString>& ChangedFiles, TSet<FString>& OutSources) const
	{
		// Reach a fixed point so a .dfe edit also reaches grandchildren through a .dfs parent.
		// Keep this separate from source parsing: the old graph still works after a file is deleted.
		TArray<FString> Invalidated = ChangedFiles;
		bool bAdded;
		do
		{
			bAdded = false;
			for (const TPair<FString, TArray<FString>>& Source : DependenciesBySource)
			{
				if (Invalidated.ContainsByPredicate([&Source](const FString& File) { return FPaths::IsSamePath(File, Source.Key); }))
				{
					continue;
				}
				for (const FString& Dependency : Source.Value)
				{
					if (Invalidated.ContainsByPredicate([&Dependency](const FString& Changed)
						{ return FPaths::IsSamePath(Dependency, Changed); }))
					{
						Invalidated.Add(Source.Key);
						for (const FString& Tracked : TrackedSources)
						{
							if (FPaths::IsSamePath(Tracked, Source.Key)) { OutSources.Add(Tracked); break; }
						}
						bAdded = true;
						break;
					}
				}
			}
		}
		while (bAdded);
	}
}
