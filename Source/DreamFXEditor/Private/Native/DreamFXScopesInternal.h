#pragma once

#include "Dom/JsonObject.h"
#include "DreamFXTypes.h"
#include "WriteBack/DreamFXReviewedSource.h"

class UNiagaraSystem;

namespace UE::DreamFX::Editor::SourceScopes
{
	/** Paths identify declarations in the composed system. Spans always belong to one physical source. */
	struct FEntry
	{
		FString Path, File, Kind, Name, Type;
		FString Emitter, Module;
		EStackKind Stack = EStackKind::ParticleUpdate;
		FSourceLocation Location;
		int32 Start = INDEX_NONE, End = INDEX_NONE;
		FValuePtr Value;
		bool bAmbiguous = false;
		bool bCandidate = false;
	};

	struct FSnapshot
	{
		FReviewedSource Source;
		FString Text, BufferRevision, Package, Fingerprint, Context, ReadOnly;
		FDocument Raw, Effective;
		TMap<FString, FReviewedSource> Files;
		TMap<FName, FString> EmitterOwners;
		TArray<FString> Dependencies, Consumers;
		TArray<FEntry> Entries;
		TWeakObjectPtr<UNiagaraSystem> System;
		bool bBuffer = false, bDirty = false;

		bool Read(const TSharedRef<FJsonObject>& Request, FString& Error);
		bool Index(FString& Error);
		const FString& TextFor(const FString& File) const;
		FString Revision(const FString& Scope) const;
		const FEntry* Find(const FString& Path, const TSharedRef<FJsonObject>& Result, FString& Error) const;
	};

	struct FProposal
	{
		FString Value, Text;
	};

	bool Preview(const FSnapshot& State, const FEntry& Entry, const TSharedRef<FJsonObject>& Request,
		const TSharedRef<FJsonObject>& Result, FProposal& Proposal, FString& Error);

	bool Edit(const FString& Action, const FSnapshot& State, const FEntry& Entry,
		const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result, FString& Error);

	FString Digest(const FString& Value);
	void DescribeImpact(const FSnapshot& State, const TSharedRef<FJsonObject>& Result);
}
