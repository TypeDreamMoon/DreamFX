#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "UObject/StrongObjectPtr.h"

#include <initializer_list>

namespace UE::DreamFX::Editor::Standalone
{
	struct FBuild
	{
		FString Package;
		FGuid Version;
		TStrongObjectPtr<UObject> Candidate;
		FString SourceDigest;
		TMap<FString, FString> Dependencies;
		TMap<FString, TWeakObjectPtr<UObject>> DependencyObjects;
	};

	bool CheckKeys(const FJsonObject& Object, std::initializer_list<const TCHAR*> Keys, FString& Error);

	bool BuildEmitter(const FJsonObject& Declaration, FBuild& Build, FString& Error);
	bool PrepareEmitter(UObject* Object, const FBuild& Build, FString& Error);
	bool RecheckDependencies(const FBuild& Build, FString& Error);
	bool DescribeEmitter(UObject* Object, const TSharedRef<FJsonObject>& Result, FString& Error);
	bool BuildFunction(const FJsonObject& Declaration, FBuild& Build, FString& Error);
	bool DescribeFunction(UObject* Object, const TSharedRef<FJsonObject>& Result, FString& Error);
}
