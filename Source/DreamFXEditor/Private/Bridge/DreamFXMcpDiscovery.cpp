#include "Bridge/DreamFXMcpDiscovery.h"

#include "Dom/JsonObject.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "Misc/Crc.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace UE::DreamFX::Editor::Mcp
{
	FDiscovery::FDiscovery(const FString& File)
		: Path(FPaths::ConvertRelativePathToFull(File))
		, MutexName(FString::Printf(TEXT("DreamFXMcpDiscovery_%08x"), FCrc::StrCrc32(*Path.ToLower())))
		, Instance(FGuid::NewGuid().ToString(EGuidFormats::Digits))
	{
	}

	static bool ReadOwner(const FString& Path, uint32& Pid, FString& Instance)
	{
		FString Text;
		TSharedPtr<FJsonObject> Entry;
		FString Id, Route;
		if (!FFileHelper::LoadFileToString(Text, *Path)
			|| !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Entry) || !Entry
			|| !Entry->TryGetStringField(TEXT("id"), Id) || Id != TEXT("fx")
			|| !Entry->TryGetStringField(TEXT("route"), Route) || Route != TEXT("/dream/fx")
			|| !Entry->HasTypedField<EJson::Number>(TEXT("pid"))
			|| !Entry->TryGetNumberField(TEXT("pid"), Pid) || !Pid || Entry->GetNumberField(TEXT("pid")) != Pid)
		{
			return false;
		}
		// Earlier versions had no instance ID. A dead legacy process can be replaced,
		// but no cleanup path may claim a legacy record.
		Entry->TryGetStringField(TEXT("instanceId"), Instance);
		return true;
	}

	bool FDiscovery::CanPublish() const
	{
		if (!IFileManager::Get().FileExists(*Path)) { return true; }
		uint32 Pid = 0;
		FString Owner;
		return ReadOwner(Path, Pid, Owner) && Pid != FPlatformProcess::GetCurrentProcessId()
			&& !FPlatformProcess::IsApplicationRunning(Pid);
	}

	bool FDiscovery::Publish(const TSharedRef<FJsonObject>& Entry, TFunctionRef<bool()> Prepare)
	{
		// Serialize all cooperating publishers and cleaners, including the final
		// ownership check and rename. Never displace an existing live editor or host.
		FSystemWideCriticalSection Lock(MutexName, FTimespan::FromSeconds(1));
		if (!Lock.IsValid() || bPublished || !CanPublish()) { return false; }
		IFileManager& Files = IFileManager::Get();
		if (!Files.MakeDirectory(*FPaths::GetPath(Path), true) || !Prepare()) { return false; }
		Entry->SetStringField(TEXT("instanceId"), Instance);
		Entry->SetNumberField(TEXT("pid"), FPlatformProcess::GetCurrentProcessId());
		FString Text;
		if (!FJsonSerializer::Serialize(Entry, TJsonWriterFactory<>::Create(&Text))) { return false; }
		const FString Temp = Path + TEXT(".") + Instance + TEXT(".tmp");
		if (FFileHelper::SaveStringToFile(Text, *Temp, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM)
			&& CanPublish() && Files.Move(*Path, *Temp, true))
		{
			bPublished = true;
			return true;
		}
		Files.Delete(*Temp, false, false, true);
		return false;
	}

	bool FDiscovery::Withdraw()
	{
		if (!bPublished) { return true; }
		FSystemWideCriticalSection Lock(MutexName, FTimespan::FromSeconds(1));
		if (!Lock.IsValid()) { return false; }
		IFileManager& Files = IFileManager::Get();
		if (Files.FileExists(*Path))
		{
			uint32 Pid = 0;
			FString Owner;
			if (!ReadOwner(Path, Pid, Owner)) { return false; }
			if (Pid == FPlatformProcess::GetCurrentProcessId() && Owner.Equals(Instance, ESearchCase::CaseSensitive)
				&& !Files.Delete(*Path, false, false, true))
			{
				// Keep ownership for a later pre-exit or module shutdown retry.
				return false;
			}
		}
		bPublished = false;
		return true;
	}
}
