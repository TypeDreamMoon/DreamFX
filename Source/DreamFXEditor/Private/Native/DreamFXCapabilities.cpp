#include "Native/DreamFXCapabilities.h"

#include "Dom/JsonObject.h"
#include "DynamicRHI.h"
#include "Generation/DreamFXGraphSurgeon.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/App.h"
#include "Misc/EngineVersion.h"
#include "Misc/PackageName.h"
#include "NiagaraExternalSystemEditorUtilities.h"
#include "UObject/EnumProperty.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::Capabilities
{
	// These are native C++ calls, not UFUNCTIONs. Test the adapter's call forms including
	// default arguments, without invoking a mutator or relying on an engine version number.
	template<typename Utilities>
	static TSharedRef<FJsonObject> DescribeBackend()
	{
		const TSharedRef<FJsonObject> Backend = MakeShared<FJsonObject>();
		Backend->SetStringField(TEXT("edit"), DREAMFX_HAS_NIAGARA_EXTERNAL_EDIT ? TEXT("external") : TEXT("compat"));
		Backend->SetBoolField(TEXT("fastEditCompiled"), DREAMFX_HAS_NIAGARA_FAST_EDIT != 0);
		Backend->SetBoolField(TEXT("directGraphCompiled"), DREAMFX_HAS_CUSTOMHLSL_WRITE != 0);
		Backend->SetBoolField(TEXT("externalClassRegistered"),
			FindObject<UClass>(nullptr, TEXT("/Script/NiagaraEditor.NiagaraExternalEditUtilities")) != nullptr);

		const TSharedRef<FJsonObject> Signatures = MakeShared<FJsonObject>();
		Signatures->SetBoolField(TEXT("AddEmitter"), requires(FNiagaraExt_EmitterTopology& Out,
			FNiagaraExternalEditContext& Context) { Utilities::AddEmitter(nullptr, NAME_None, Out, Context); });
		Signatures->SetBoolField(TEXT("AddModule"), requires(const FNiagaraExt_StackItemReference& Ref,
			FNiagaraExt_ModuleTopology& Out, FNiagaraExternalEditContext& Context)
			{ Utilities::AddModule(Ref, nullptr, Out, Context); });
		Signatures->SetBoolField(TEXT("GetModuleTopology"), requires(const FNiagaraExt_StackItemReference& Ref,
			FNiagaraExt_ModuleTopology& Out, FNiagaraExternalEditContext& Context)
			{ Utilities::GetModuleTopology(Ref, Out, Context); });
		Signatures->SetBoolField(TEXT("ClearScriptStack"), requires(const FNiagaraExt_StackItemReference& Ref,
			FNiagaraExternalEditContext& Context) { Utilities::ClearScriptStack(Ref, Context); });
		Backend->SetObjectField(TEXT("callShapes"), Signatures);

		// Use the generator's selector, including its forced reflection option and transient
		// add-pin probe. No source or package is opened to discover the backend.
		FString Reason;
		const TUniquePtr<FGraphSurgeon> Surgeon = FGraphSurgeon::Create(Reason);
		Backend->SetStringField(TEXT("graph"), Surgeon ? Surgeon->Describe() : TEXT("degraded"));
		if (!Surgeon)
		{
			Backend->SetStringField(TEXT("graphReason"), Reason);
		}
		return Backend;
	}

	static FString ShapeOf(const FProperty* Field)
	{
		if (const FArrayProperty* Array = CastField<FArrayProperty>(Field))
		{
			return FString::Printf(TEXT("array<%s>"), *ShapeOf(Array->Inner));
		}
		if (const FMapProperty* Map = CastField<FMapProperty>(Field))
		{
			return FString::Printf(TEXT("map<%s,%s>"), *ShapeOf(Map->KeyProp), *ShapeOf(Map->ValueProp));
		}
		if (const FObjectProperty* Object = CastField<FObjectProperty>(Field))
		{
			return TEXT("object:") + GetPathNameSafe(Object->PropertyClass);
		}
		if (const FStructProperty* Struct = CastField<FStructProperty>(Field))
		{
			return TEXT("struct:") + GetPathNameSafe(Struct->Struct);
		}
		if (const FEnumProperty* Enum = CastField<FEnumProperty>(Field))
		{
			return TEXT("enum:") + GetPathNameSafe(Enum->GetEnum());
		}
		return Field->GetClass()->GetName();
	}

	static TSharedRef<FJsonObject> DescribeReflection()
	{
		const TSharedRef<FJsonObject> Report = MakeShared<FJsonObject>();
		auto Probe = [&Report](const TCHAR* Key, const TCHAR* OwnerPath, const TCHAR* Name, const TCHAR* Expected)
		{
			const UStruct* Owner = FindObject<UStruct>(nullptr, OwnerPath);
			const FProperty* Property = Owner ? Owner->FindPropertyByName(Name) : nullptr;
			const FString Actual = Property ? ShapeOf(Property) : FString();
			const TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("owner"), OwnerPath);
			Row->SetStringField(TEXT("field"), Name);
			Row->SetStringField(TEXT("expected"), Expected);
			Row->SetStringField(TEXT("actual"), Actual);
			Row->SetStringField(TEXT("status"), !Owner ? TEXT("ownerUnavailable") : !Property ? TEXT("fieldMissing")
				: Actual == Expected && Property->ArrayDim == 1 ? TEXT("match") : TEXT("shapeMismatch"));
			if (Property)
			{
				Row->SetNumberField(TEXT("arrayDim"), Property->ArrayDim);
				Row->SetBoolField(TEXT("editFlag"), Property->HasAnyPropertyFlags(CPF_Edit));
			}
			Report->SetObjectField(Key, Row);
		};

		Probe(TEXT("effectType"), TEXT("/Script/Niagara.NiagaraSystem"), TEXT("EffectType"),
			TEXT("object:/Script/Niagara.NiagaraEffectType"));
		Probe(TEXT("scratchScripts"), TEXT("/Script/Niagara.NiagaraSystem"), TEXT("ScratchPadScripts"),
			TEXT("array<object:/Script/Niagara.NiagaraScript>"));
		Probe(TEXT("customHlsl"), TEXT("/Script/NiagaraEditor.NiagaraNodeCustomHlsl"), TEXT("CustomHlsl"),
			TEXT("StrProperty"));
		Probe(TEXT("defaultPins"), TEXT("/Script/NiagaraEditor.NiagaraNodeParameterMapGet"),
			TEXT("PinOutputToPinDefaultPersistentId"), TEXT("map<struct:/Script/CoreUObject.Guid,struct:/Script/CoreUObject.Guid>"));
		Probe(TEXT("events"), TEXT("/Script/Niagara.VersionedNiagaraEmitterData"), TEXT("EventHandlerScriptProps"),
			TEXT("array<struct:/Script/Niagara.NiagaraEventScriptProperties>"));
		Probe(TEXT("emitterMode"), TEXT("/Script/Niagara.NiagaraEmitterHandle"), TEXT("EmitterMode"),
			TEXT("enum:/Script/Niagara.ENiagaraEmitterMode"));
		Probe(TEXT("statelessEmitter"), TEXT("/Script/Niagara.NiagaraEmitterHandle"), TEXT("StatelessEmitter"),
			TEXT("object:/Script/Niagara.NiagaraStatelessEmitter"));
		Probe(TEXT("statelessSpawns"), TEXT("/Script/Niagara.NiagaraStatelessEmitter"), TEXT("SpawnInfos"),
			TEXT("array<struct:/Script/Niagara.NiagaraStatelessSpawnInfo>"));
		Probe(TEXT("statelessModules"), TEXT("/Script/Niagara.NiagaraStatelessEmitter"), TEXT("Modules"),
			TEXT("array<object:/Script/Niagara.NiagaraStatelessModule>"));
		Probe(TEXT("collectionNamespace"), TEXT("/Script/Niagara.NiagaraParameterCollection"), TEXT("Namespace"),
			TEXT("NameProperty"));
		Probe(TEXT("collectionParent"), TEXT("/Script/Niagara.NiagaraParameterCollectionInstance"), TEXT("Collection"),
			TEXT("object:/Script/Niagara.NiagaraParameterCollection"));
		Probe(TEXT("dataChannel"), TEXT("/Script/Niagara.NiagaraDataChannelAsset"), TEXT("DataChannel"),
			TEXT("object:/Script/Niagara.NiagaraDataChannel"));
		return Report;
	}

	static void DescribePlugins(FJsonObject& Result)
	{
		TArray<TSharedRef<IPlugin>> Plugins = IPluginManager::Get().GetEnabledPlugins();
		Plugins.Sort([](const TSharedRef<IPlugin>& A, const TSharedRef<IPlugin>& B)
		{
			return A->GetName() < B->GetName();
		});
		TArray<TSharedPtr<FJsonValue>> Names;
		TArray<TSharedPtr<FJsonValue>> Content;
		for (const TSharedRef<IPlugin>& Plugin : Plugins)
		{
			Names.Add(MakeShared<FJsonValueString>(Plugin->GetName()));
			if (Plugin->GetName() == TEXT("DreamFX"))
			{
				Result.SetStringField(TEXT("pluginVersion"), Plugin->GetDescriptor().VersionName);
			}
			if (Plugin->CanContainContent())
			{
				const TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
				Entry->SetStringField(TEXT("name"), Plugin->GetName());
				Entry->SetStringField(TEXT("version"), Plugin->GetDescriptor().VersionName);
				Entry->SetStringField(TEXT("mount"), Plugin->GetMountedAssetPath());
				Entry->SetBoolField(TEXT("mountRegistered"), !Plugin->GetMountedAssetPath().IsEmpty()
					&& FPackageName::MountPointExists(Plugin->GetMountedAssetPath()));
				Content.Add(MakeShared<FJsonValueObject>(Entry));
			}
		}
		Result.SetArrayField(TEXT("enabledPlugins"), MoveTemp(Names));
		Result.SetArrayField(TEXT("contentPlugins"), MoveTemp(Content));
	}
}

namespace UE::DreamFX::Editor
{
	bool RunCapabilityAction(const TSharedRef<FJsonObject>& Request, const TSharedRef<FJsonObject>& Result,
		FString& Error)
	{
		Error.Reset();
		FString Action;
		if (!Request->TryGetStringField(TEXT("action"), Action) || !Action.Equals(TEXT("capabilities"), ESearchCase::IgnoreCase))
		{
			Error = TEXT("Expected action 'capabilities'.");
			return false;
		}
		if (!IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage())
		{
			Error = TEXT("Collect capabilities on the game thread outside garbage collection and package saves.");
			return false;
		}

		Result->SetNumberField(TEXT("capabilityVersion"), 1);
		Result->SetStringField(TEXT("engineVersion"), FEngineVersion::Current().ToString());
		Result->SetNumberField(TEXT("changelist"), FEngineVersion::Current().GetChangelist());
		Result->SetBoolField(TEXT("installedEngine"), FApp::IsEngineInstalled());
		Result->SetStringField(TEXT("platform"), FPlatformProperties::PlatformName());
		Result->SetStringField(TEXT("project"), FApp::GetProjectName());
		Result->SetBoolField(TEXT("commandlet"), IsRunningCommandlet());
		Result->SetStringField(TEXT("rhi"), GDynamicRHI ? GDynamicRHI->GetName() : TEXT("None"));
		Result->SetBoolField(TEXT("nullRhi"), GUsingNullRHI);
		Result->SetStringField(TEXT("gpu"), GRHIAdapterName);
		Result->SetBoolField(TEXT("renderContext"), GDynamicRHI && !GUsingNullRHI && FApp::CanEverRender()
			&& GIsClient && (!IsRunningCommandlet() || IsAllowCommandletRendering()));
		Result->SetObjectField(TEXT("backend"), Capabilities::DescribeBackend<UNiagaraExternalEditUtilities>());
		Result->SetObjectField(TEXT("reflection"), Capabilities::DescribeReflection());
		Capabilities::DescribePlugins(*Result);

		const TSharedRef<FJsonObject> Validation = MakeShared<FJsonObject>();
		for (const TCHAR* Stage : {TEXT("edit"), TEXT("coldRebuild"), TEXT("compile"), TEXT("gpuShaderMap"),
			TEXT("render"), TEXT("automation"), TEXT("package"), TEXT("targetRuntime")})
		{
			Validation->SetStringField(Stage, TEXT("notRun"));
		}
		Result->SetObjectField(TEXT("validation"), Validation);
		return true;
	}
}
