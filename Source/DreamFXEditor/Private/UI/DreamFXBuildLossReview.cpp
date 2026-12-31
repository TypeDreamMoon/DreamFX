#include "UI/DreamFXBuildLossReview.h"

#include "Dom/JsonObject.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace UE::DreamFX::Editor
{
	namespace BuildLossReview
	{
		bool ReadJson(const FString& File, TSharedPtr<FJsonObject>& Object)
		{
			FString Text;
			return FFileHelper::LoadFileToString(Text, *File)
				&& FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Object) && Object.IsValid();
		}

		bool IsVersionOne(const FJsonObject& Object)
		{
			double Version = 0;
			return Object.TryGetNumberField(TEXT("version"), Version) && Version == 1;
		}

		bool HasSaveRecord(const FString& Directory, const FString& AssetPath, const FString& PackageFile,
			const FString& LossId)
		{
			TSharedPtr<FJsonObject> Result;
			FString Asset, Package, Id;
			const TArray<TSharedPtr<FJsonValue>>* Files = nullptr;
			const FString Path = Directory / TEXT("result.json");
			if (!FPaths::FileExists(Path) || !ReadJson(Path, Result) || !IsVersionOne(*Result)
				|| !Result->TryGetStringField(TEXT("assetPath"), Asset) || Asset != AssetPath
				|| !Result->TryGetStringField(TEXT("packageFile"), Package) || Package != PackageFile
				|| !Result->TryGetStringField(TEXT("lossId"), Id) || Id != LossId
				|| !Result->TryGetArrayField(TEXT("postFiles"), Files))
			{
				return false;
			}
			for (const auto& Entry : *Files)
			{
				const TSharedPtr<FJsonObject>* File = nullptr;
				FString Extension, Hash;
				double Size = 0;
				if (Entry.IsValid() && Entry->TryGetObject(File)
					&& (*File)->TryGetStringField(TEXT("extension"), Extension) && Extension == TEXT(".uasset")
					&& (*File)->TryGetNumberField(TEXT("size"), Size) && Size > 0
					&& (*File)->TryGetStringField(TEXT("sha1"), Hash) && Hash.Len() == 40)
				{
					return true;
				}
			}
			return false;
		}
	}

	bool FBuildLossReview::ReadLatest(const FString& Directory, const FString& AssetPath, FString& Error)
	{
		*this = {};
		Error.Reset();
		IFileManager& Files = IFileManager::Get();
		TArray<FString> Reports;
		Files.FindFilesRecursive(Reports, *Directory, TEXT("report.json"), true, false);
		TSharedPtr<FJsonObject> Latest;
		for (const FString& Path : Reports)
		{
			const FDateTime Stamp = Files.GetTimeStamp(*Path);
			if (Latest.IsValid() && Stamp <= Recorded)
			{
				continue;
			}
			const FString Run = FPaths::GetCleanFilename(FPaths::GetPath(Path));
			FGuid Guid;
			TSharedPtr<FJsonObject> Report;
			FString Target;
			if (FGuid::ParseExact(Run, EGuidFormats::Digits, Guid) && BuildLossReview::ReadJson(Path, Report)
				&& Report->TryGetStringField(TEXT("assetPath"), Target) && Target == AssetPath)
			{
				Latest = Report;
				Recorded = Stamp;
				ReportPath = Path;
			}
		}
		if (!Latest.IsValid())
		{
			Error = TEXT("No readable build safety report found for this system.");
			return false;
		}

		const FString Folder = FPaths::GetPath(ReportPath);
		FString PackageFile;
		const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
		if (!BuildLossReview::IsVersionOne(*Latest)
			|| !Latest->TryGetStringField(TEXT("lossId"), LossId) || LossId.Len() != 40
			|| FPaths::GetCleanFilename(FPaths::GetPath(Folder)) != LossId.Left(16)
			|| !Latest->TryGetStringField(TEXT("decision"), Decision)
			|| (Decision != TEXT("refused") && Decision != TEXT("backupFailed") && Decision != TEXT("confirmed"))
			|| !Latest->TryGetStringField(TEXT("packageFile"), PackageFile) || PackageFile.IsEmpty()
			|| !Latest->TryGetArrayField(TEXT("losses"), Entries) || Entries->IsEmpty())
		{
			Error = TEXT("Incomplete or unsupported build safety report. ") + ReportPath;
			return false;
		}
		for (const auto& Entry : *Entries)
		{
			const TSharedPtr<FJsonObject>* Object = nullptr;
			FLoss Loss;
			if (!Entry.IsValid() || !Entry->TryGetObject(Object)
				|| !(*Object)->TryGetStringField(TEXT("fact"), Loss.Fact)
				|| !(*Object)->TryGetStringField(TEXT("display"), Loss.Display)
				|| !(*Object)->TryGetStringField(TEXT("oldValue"), Loss.OldValue)
				|| !(*Object)->TryGetStringField(TEXT("newValue"), Loss.NewValue)
				|| !(*Object)->TryGetStringField(TEXT("kind"), Loss.Kind))
			{
				Error = TEXT("Incomplete build safety change. ") + ReportPath;
				Losses.Reset();
				return false;
			}
			Losses.Add(MoveTemp(Loss));
		}
		bSaveRecorded = Decision == TEXT("confirmed")
			&& BuildLossReview::HasSaveRecord(Folder, AssetPath, PackageFile, LossId);
		return true;
	}
}
