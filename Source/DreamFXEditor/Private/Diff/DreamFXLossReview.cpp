#include "Diff/DreamFXLossReview.h"

#include "Dom/JsonObject.h"
#include "Generation/DreamFXProvenance.h"
#include "HAL/FileManager.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/SecureHash.h"
#include "Serialization/JsonSerializer.h"

namespace UE::DreamFX::Editor
{
	namespace LossReview
	{
		// A sidecar can be larger than an array indexed by int32. Hash it in bounded chunks.
		static bool Fingerprint(const FString& Path, FLossReview::FFile& File)
		{
			TUniquePtr<FArchive> Reader(IFileManager::Get().CreateFileReader(*Path, FILEREAD_Silent));
			if (!Reader) { return false; }
			File.Size = Reader->TotalSize();
			if (File.Size < 0) { return false; }

			FSHA1 Hash;
			TArray<uint8> Buffer;
			Buffer.SetNumUninitialized(64 * 1024);
			for (int64 Left = File.Size; Left > 0;)
			{
				const int64 Count = FMath::Min<int64>(Left, Buffer.Num());
				Reader->Serialize(Buffer.GetData(), Count);
				if (Reader->IsError()) { return false; }
				Hash.Update(Buffer.GetData(), Count);
				Left -= Count;
			}
			if (!Reader->Close()) { return false; }
			Hash.Final();
			FSHAHash Digest;
			Hash.GetHash(Digest.Hash);
			File.Sha1 = Digest.ToString();
			return true;
		}

		static FString Sibling(const FString& Header, const FString& Extension)
		{
			return FPaths::GetBaseFilename(Header, false) + Extension;
		}

		static const TCHAR* Kind(const FBuildSafetyGate::FVerdict& Loss)
		{
			switch (Loss.Kind)
			{
			case FBuildSafetyGate::FVerdict::EKind::Deterministic: return TEXT("deterministic");
			case FBuildSafetyGate::FVerdict::EKind::Suspected: return TEXT("suspected");
			default: return TEXT("missing");
			}
		}

		static TSharedRef<FJsonObject> Metadata(const FLossReview& Review)
		{
			TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
			Object->SetNumberField(TEXT("version"), 1);
			Object->SetStringField(TEXT("lossId"), Review.LossId);
			Object->SetStringField(TEXT("assetPath"), Review.AssetPath);
			Object->SetStringField(TEXT("packageFile"), Review.PackageFile);
			return Object;
		}

		static bool WriteJson(const FString& Path, const TSharedRef<FJsonObject>& Object)
		{
			FString Json;
			FString ReadBack;
			return FJsonSerializer::Serialize(Object, TJsonWriterFactory<>::Create(&Json))
				&& FFileHelper::SaveStringToFile(Json, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM,
					&IFileManager::Get(), FILEWRITE_NoReplaceExisting)
				&& FFileHelper::LoadFileToString(ReadBack, *Path)
				&& ReadBack.Equals(Json, ESearchCase::CaseSensitive);
		}

		static TArray<TSharedPtr<FJsonValue>> FileList(const TArray<FLossReview::FFile>& Files)
		{
			TArray<TSharedPtr<FJsonValue>> Result;
			for (const FLossReview::FFile& File : Files)
			{
				TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
				Entry->SetStringField(TEXT("extension"), File.Extension);
				Entry->SetNumberField(TEXT("size"), File.Size);
				Entry->SetStringField(TEXT("sha1"), File.Sha1);
				Result.Add(MakeShared<FJsonValueObject>(Entry));
			}
			return Result;
		}
	}

	bool FLossReview::ReadPackage(const FString& Header, TArray<FFile>& OutFiles)
	{
		OutFiles.Reset();
		// EPackageExtension segments of a binary asset, in a fixed order. Never follow paths from JSON.
		for (const TCHAR* Extension : { TEXT(".uasset"), TEXT(".uexp"), TEXT(".ubulk"), TEXT(".uptnl"),
			TEXT(".m.ubulk"), TEXT(".upayload") })
		{
			const FString Path = LossReview::Sibling(Header, Extension);
			if (!OutFiles.IsEmpty() && !IFileManager::Get().FileExists(*Path))
			{
				if (IFileManager::Get().DirectoryExists(*Path)) { return false; }
				continue;
			}
			FFile& File = OutFiles.AddDefaulted_GetRef();
			File.Extension = Extension;
			if (!LossReview::Fingerprint(Path, File)) { return false; }
		}
		return OutFiles[0].Size > 0;
	}

	bool FLossReview::Identify(const FString& LongName, const FString& SourceFile, const FString& EffectiveSourceHash,
		TArray<FString> Before, TArray<FString> After, const TArray<FBuildSafetyGate::FVerdict>& Losses)
	{
		AssetPath = LongName;
		SourceHash = EffectiveSourceHash;
		PackageFile = FPaths::ConvertRelativePathToFull(FPackageName::LongPackageNameToFilename(
			AssetPath, FPackageName::GetAssetPackageExtension()));
		if (SourceFile.IsEmpty() || SourceHash.IsEmpty() || !ReadPackage(PackageFile, Files)) { return false; }

		// Length-prefix every field, including fact text which can itself contain delimiters.
		FString Payload;
		auto Append = [](FString& Target, const FString& Value)
		{
			Target += FString::FromInt(Value.Len()) + TEXT(":") + Value;
		};
		Append(Payload, TEXT("DreamFX.Loss.v1"));
		Append(Payload, FProvenance::GetGeneratorVersion());
		Append(Payload, AssetPath);
		Append(Payload, PackageFile);
		Append(Payload, FPaths::ConvertRelativePathToFull(SourceFile));
		Append(Payload, SourceHash);
		Append(Payload, FString::FromInt(Files.Num()));
		for (const FFile& File : Files)
		{
			Append(Payload, File.Extension);
			Append(Payload, File.Sha1);
		}

		TArray<FString> Differences;
		for (const FBuildSafetyGate::FVerdict& Loss : Losses)
		{
			FString& Entry = Differences.AddDefaulted_GetRef();
			Append(Entry, Loss.Fact);
			Append(Entry, Loss.Display);
			Append(Entry, Loss.OldValue);
			Append(Entry, Loss.NewValue);
			Append(Entry, LossReview::Kind(Loss));
		}
		for (TArray<FString>* Group : { &Before, &After, &Differences })
		{
			Group->Sort([](const FString& A, const FString& B) { return A.Compare(B, ESearchCase::CaseSensitive) < 0; });
			Append(Payload, FString::FromInt(Group->Num()));
			for (const FString& Item : *Group) { Append(Payload, Item); }
		}
		const FTCHARToUTF8 Utf8(*Payload);
		LossId = FSHA1::HashBuffer(Utf8.Get(), Utf8.Length()).ToString();
		Directory = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("DreamFX/BuildSafety")
			/ LossId.Left(16) / FGuid::NewGuid().ToString(EGuidFormats::Digits));
		return IFileManager::Get().MakeDirectory(*Directory, true);
	}

	bool FLossReview::WriteReport(const TCHAR* Decision, const TArray<FBuildSafetyGate::FVerdict>& Losses) const
	{
		TSharedRef<FJsonObject> Report = LossReview::Metadata(*this);
		Report->SetStringField(TEXT("sourceHash"), SourceHash);
		Report->SetStringField(TEXT("decision"), Decision);
		TArray<TSharedPtr<FJsonValue>> Entries;
		for (const FBuildSafetyGate::FVerdict& Loss : Losses)
		{
			TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("fact"), Loss.Fact);
			Entry->SetStringField(TEXT("display"), Loss.Display);
			Entry->SetStringField(TEXT("oldValue"), Loss.OldValue);
			Entry->SetStringField(TEXT("newValue"), Loss.NewValue);
			Entry->SetStringField(TEXT("kind"), LossReview::Kind(Loss));
			Entries.Add(MakeShared<FJsonValueObject>(Entry));
		}
		Report->SetArrayField(TEXT("losses"), Entries);
		return LossReview::WriteJson(Directory / TEXT("report.json"), Report);
	}

	bool FLossReview::Backup() const
	{
		for (const FFile& File : Files)
		{
			const FString Original = LossReview::Sibling(PackageFile, File.Extension);
			const FString Copy = Directory / TEXT("original") + File.Extension;
			FFile Verified;
			Verified.Extension = File.Extension;
			if (IFileManager::Get().Copy(*Copy, *Original, /*Replace=*/false) != COPY_OK
				|| !LossReview::Fingerprint(Copy, Verified) || !(Verified == File))
			{
				return false;
			}
		}

		TArray<FFile> Current;
		if (!ReadPackage(PackageFile, Current) || Current != Files) { return false; }
		TSharedRef<FJsonObject> Manifest = LossReview::Metadata(*this);
		Manifest->SetArrayField(TEXT("files"), LossReview::FileList(Files));
		return LossReview::WriteJson(Directory / TEXT("manifest.json"), Manifest);
	}

	bool FLossReview::RecordSave() const
	{
		TArray<FFile> Saved;
		if (!ReadPackage(PackageFile, Saved)) { return false; }
		TSharedRef<FJsonObject> Result = LossReview::Metadata(*this);
		Result->SetArrayField(TEXT("postFiles"), LossReview::FileList(Saved));
		return LossReview::WriteJson(Directory / TEXT("result.json"), Result);
	}
}
