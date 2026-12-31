#include "Native/DreamFXStateless.h"
#include "Native/DreamFXStatelessCreate.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Misc/EngineVersion.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/PackageName.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor::Stateless
{
	using FObject = TSharedRef<FJsonObject>;
	using FValues = TArray<TSharedPtr<FJsonValue>>;

	static UClass* EmitterClass()
	{
		return FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraStatelessEmitter"));
	}

	static FObject Fields(const UStruct* Type, const void* Data)
	{
		FObject Out = MakeShared<FJsonObject>();
		for (TFieldIterator<FProperty> It(Type); It; ++It)
		{
			FProperty* Field = *It;
			if (!Field->HasAnyPropertyFlags(CPF_Edit)
				|| Field->HasAnyPropertyFlags(CPF_Transient | CPF_DuplicateTransient | CPF_Deprecated))
			{
				continue;
			}
			const FString Name = Field->GetName();
			FObject Entry = MakeShared<FJsonObject>();
			Entry->SetStringField(TEXT("type"), Field->GetCPPType());
			if (Data)
			{
				FString Text;
				Field->ExportText_InContainer(0, Text, Data, Data, nullptr, PPF_None);
				Entry->SetStringField(TEXT("text"), Text);
				if (const FStructProperty* Struct = CastField<FStructProperty>(Field))
				{
					if (Struct->Struct->GetName().StartsWith(TEXT("NiagaraDistribution")))
					{
						const void* Distribution = Struct->ContainerPtrToValuePtr<void>(Data);
						if (const FEnumProperty* Mode = FindFProperty<FEnumProperty>(Struct->Struct, TEXT("Mode")))
						{
							const int64 Value = Mode->GetUnderlyingProperty()->GetSignedIntPropertyValue(
								Mode->ContainerPtrToValuePtr<void>(Distribution));
							Entry->SetStringField(TEXT("mode"), Mode->GetEnum()->GetNameStringByValue(Value));
						}
					}
				}
			}
			Out->SetObjectField(Name, Entry);
		}
		return Out;
	}

	bool ReadTemplate(TArray<FString>& Modules)
	{
		Modules.Reset();
		const UClass* Type = FindObject<UClass>(nullptr, TEXT("/Script/Niagara.NiagaraStatelessEmitterDefault"));
		const UObject* Template = Type ? Type->GetDefaultObject(false) : nullptr;
		const FArrayProperty* Array = Type ? FindFProperty<FArrayProperty>(Type, TEXT("Modules")) : nullptr;
		const FObjectProperty* Object = Array ? CastField<FObjectProperty>(Array->Inner) : nullptr;
		if (!Template || !Object) { return false; }
		FScriptArrayHelper Entries(Array, Array->ContainerPtrToValuePtr<void>(Template));
		bool bRecognized = true;
		for (int32 Index = 0; Index < Entries.Num(); ++Index)
		{
			const UClass* Module = Cast<UClass>(Object->GetObjectPropertyValue(Entries.GetRawPtr(Index)));
			const FString Name = Module ? Module->GetPathName() : TEXT("<missing>");
			bRecognized &= Name.StartsWith(TEXT("/Script/Niagara.NiagaraStatelessModule_")) && !Modules.Contains(Name);
			Modules.Add(Name);
		}
		const int32 Init = Modules.IndexOfByKey(TEXT("/Script/Niagara.NiagaraStatelessModule_InitializeParticle"));
		const int32 Velocity = Modules.IndexOfByKey(TEXT("/Script/Niagara.NiagaraStatelessModule_AddVelocity"));
		const int32 Solve = Modules.IndexOfByKey(TEXT("/Script/Niagara.NiagaraStatelessModule_SolveVelocitiesAndForces"));
		return bRecognized && Init >= 0 && Velocity > Init && Solve > Velocity;
	}

	static void Schema(const FObject& Result)
	{
		FObject Classes = MakeShared<FJsonObject>();
		for (const TCHAR* Name : {
			TEXT("NiagaraStatelessEmitter"), TEXT("NiagaraStatelessSpawnInfo"), TEXT("NiagaraEmitterStateData"),
			TEXT("NiagaraStatelessModule_InitializeParticle"), TEXT("NiagaraStatelessModule_AddVelocity"),
			TEXT("NiagaraSpriteRendererProperties") })
		{
			if (const UStruct* Type = FindObject<UStruct>(nullptr, *(FString(TEXT("/Script/Niagara.")) + Name)))
			{
				Classes->SetObjectField(Name, Fields(Type, nullptr));
			}
		}
		Result->SetObjectField(TEXT("types"), Classes);
		Result->SetBoolField(TEXT("inspect"), EmitterClass() != nullptr);
		TArray<FString> Modules;
		Result->SetBoolField(TEXT("recognizedTemplate"), ReadTemplate(Modules));
		FValues Ordered;
		for (const FString& Module : Modules) { Ordered.Add(MakeShared<FJsonValueString>(Module)); }
		Result->SetArrayField(TEXT("defaultTemplateModules"), Ordered);
		CreationSchema(Result);
		Result->SetBoolField(TEXT("copy"), Result->GetBoolField(TEXT("create")));
	}

	// The engine's object model lives in Niagara/Internal. Inspect the persistent fields through
	// reflection, including disabled modules and inactive distribution settings. Never import text.
	static void DescribeEmitter(UObject* Emitter, const FObject& Row, TArray<FString>& Gaps)
	{
		if (!Emitter || !EmitterClass() || !Emitter->IsA(EmitterClass()))
		{
			Gaps.Add(TEXT("Missing lightweight emitter instance"));
			return;
		}
		const UClass* Class = Emitter->GetClass();
		for (const TCHAR* Name : { TEXT("EmitterState"), TEXT("Platforms"), TEXT("ScalabilityOverrides") })
		{
			if (const FStructProperty* Field = FindFProperty<FStructProperty>(Class, Name))
			{
				Row->SetObjectField(Name, Fields(Field->Struct, Field->ContainerPtrToValuePtr<void>(Emitter)));
			}
			else { Gaps.Add(Name); }
		}
		for (const TCHAR* Name : { TEXT("EmitterTemplate"), TEXT("FixedBounds"), TEXT("RandomSeed"),
			TEXT("bDeterministic"), TEXT("AllowedFeatureMask"), TEXT("bForceOutputAllAttributes"), TEXT("bForceOutputUniqueID") })
		{
			if (const FProperty* Field = Class->FindPropertyByName(Name))
			{
				FString Text;
				Field->ExportText_InContainer(0, Text, Emitter, Emitter, nullptr, PPF_None);
				Row->SetStringField(Name, Text);
				if (const FObjectProperty* Object = CastField<FObjectProperty>(Field))
				{
					if (!Object->GetObjectPropertyValue_InContainer(Emitter)) { Gaps.Add(Name); }
				}
			}
			else { Gaps.Add(Name); }
		}
		for (const TCHAR* Name : { TEXT("SpawnInfos"), TEXT("Modules"), TEXT("RendererProperties") })
		{
			const FArrayProperty* Array = FindFProperty<FArrayProperty>(Class, Name);
			if (!Array) { Gaps.Add(Name); continue; }
			FScriptArrayHelper Items(Array, Array->ContainerPtrToValuePtr<void>(Emitter));
			const FObjectProperty* Object = CastField<FObjectProperty>(Array->Inner);
			const FStructProperty* Struct = CastField<FStructProperty>(Array->Inner);
			FValues Rows;
			for (int32 Index = 0; Index < Items.Num(); ++Index)
			{
				FObject Item = MakeShared<FJsonObject>();
				void* Data = Items.GetRawPtr(Index);
				UObject* Child = Object ? Object->GetObjectPropertyValue(Data) : nullptr;
				if (Child)
				{
					Item->SetStringField(TEXT("class"), Child->GetClass()->GetPathName());
					Item->SetObjectField(TEXT("fields"), Fields(Child->GetClass(), Child));
					const TCHAR* Flag = FCString::Strcmp(Name, TEXT("Modules")) == 0 ? TEXT("bModuleEnabled") : TEXT("bIsEnabled");
					if (const FBoolProperty* Enabled = FindFProperty<FBoolProperty>(Child->GetClass(), Flag))
					{
						Item->SetBoolField(TEXT("enabled"), Enabled->GetPropertyValue_InContainer(Child));
					}
					else { Gaps.Add(FString::Printf(TEXT("%s[%d].%s"), Name, Index, Flag)); }
				}
				else if (Struct)
				{
					Item->SetObjectField(TEXT("fields"), Fields(Struct->Struct, Data));
				}
				else { Gaps.Add(FString::Printf(TEXT("%s[%d]"), Name, Index)); }
				Rows.Add(MakeShared<FJsonValueObject>(Item));
			}
			Row->SetArrayField(Name, Rows);
		}
	}

	void DescribeSystem(UNiagaraSystem& System, const FObject& Result)
	{
		FValues Rows;
		const UScriptStruct* HandleType = FindObject<UScriptStruct>(nullptr, TEXT("/Script/Niagara.NiagaraEmitterHandle"));
		const FEnumProperty* Mode = HandleType ? FindFProperty<FEnumProperty>(HandleType, TEXT("EmitterMode")) : nullptr;
		const FObjectProperty* Slot = HandleType ? FindFProperty<FObjectProperty>(HandleType, TEXT("StatelessEmitter")) : nullptr;
		for (const FNiagaraEmitterHandle& Handle : System.GetEmitterHandles())
		{
			FObject Row = MakeShared<FJsonObject>();
			Row->SetStringField(TEXT("name"), Handle.GetName().ToString());
			Row->SetStringField(TEXT("id"), Handle.GetId().ToString(EGuidFormats::DigitsWithHyphens));
			Row->SetBoolField(TEXT("enabled"), Handle.GetIsEnabled());
			TArray<FString> Gaps;
			const FString Kind = Mode && Mode->GetEnum()
				? Mode->GetEnum()->GetNameStringByValue(Mode->GetUnderlyingProperty()->GetSignedIntPropertyValue(
					Mode->ContainerPtrToValuePtr<void>(&Handle))) : FString();
			if (Kind == TEXT("Stateless"))
			{
				Row->SetStringField(TEXT("mode"), TEXT("Stateless"));
				DescribeEmitter(Slot ? Slot->GetObjectPropertyValue_InContainer(&Handle) : nullptr, Row, Gaps);
				Row->SetStringField(TEXT("sourceDiagnostic"), TEXT("DFX8017"));
			}
			else if (Kind == TEXT("Standard"))
			{
				Row->SetStringField(TEXT("mode"), TEXT("Standard"));
			}
			else
			{
				Row->SetStringField(TEXT("mode"), TEXT("Unknown"));
				Gaps.Add(TEXT("Unsupported emitter mode"));
			}
			FValues Missing;
			for (const FString& Gap : Gaps) { Missing.Add(MakeShared<FJsonValueString>(Gap)); }
			Row->SetArrayField(TEXT("gaps"), Missing);
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		Result->SetArrayField(TEXT("emitters"), Rows);
	}

	UNiagaraSystem* ResolveSystem(const FObject& Request, FString& Error)
	{
		FString Path;
		if (!Request->TryGetStringField(TEXT("asset"), Path) || !FPackageName::IsValidObjectPath(Path)
			|| !Path.Contains(TEXT(".")) || Path.Contains(TEXT(":")))
		{
			Error = TEXT("Supply a full Niagara system object path.");
			return nullptr;
		}
		UNiagaraSystem* System = FindObject<UNiagaraSystem>(nullptr, *Path);
		if (!System && FPackageName::DoesPackageExist(FPackageName::ObjectPathToPackageName(Path)))
		{
			System = LoadObject<UNiagaraSystem>(nullptr, *Path, nullptr, LOAD_NoWarn | LOAD_NoRedirects);
		}
		if (!System || !System->GetPathName().Equals(Path, ESearchCase::CaseSensitive))
		{
			Error = TEXT("No Niagara system at the exact asset path.");
			return nullptr;
		}
		return System;
	}

	static bool Inspect(const FObject& Request, const FObject& Result, FString& Error)
	{
		UNiagaraSystem* System = ResolveSystem(Request, Error);
		if (!System) { return false; }
		const bool bDirty = System->GetOutermost()->IsDirty();
		DescribeSystem(*System, Result);
		Result->SetBoolField(TEXT("dirty"), bDirty);
		if (System->GetOutermost()->IsDirty() != bDirty)
		{
			Error = TEXT("Package dirty state changed during inspection.");
			return false;
		}
		return true;
	}
}

bool UE::DreamFX::Editor::RunStatelessAction(const TSharedRef<FJsonObject>& Request,
	const TSharedRef<FJsonObject>& Result, FString& Error)
{
	Error.Reset();
	if (!IsInGameThread()) { Error = TEXT("Stateless actions require the game thread."); return false; }
	Result->SetStringField(TEXT("engine"), FEngineVersion::Current().ToString());
	Result->SetBoolField(TEXT("canReplace"), false);
	FString Operation;
	Request->TryGetStringField(TEXT("operation"), Operation);
	if (Operation == TEXT("schema")) { Stateless::Schema(Result); return true; }
	if (Operation == TEXT("inspect")) { return Stateless::Inspect(Request, Result, Error); }
	if (Operation == TEXT("create") || Operation == TEXT("validate"))
	{
		return Stateless::Create(Request, Result, Operation == TEXT("create"), [] { return true; }, Error);
	}
	if (Operation == TEXT("previewCopy") || Operation == TEXT("copy"))
	{
		return Stateless::CopySample(Request, Result, Operation == TEXT("copy"), Error);
	}
	Error = TEXT("Unknown stateless operation.");
	return false;
}
