#include "Native/DreamFXChannelInternal.h"
#include "Native/DreamFXChannelPair.h"

#if DREAMFX_CHANNEL_API_AVAILABLE

#include "Engine/World.h"
#include "Misc/ScopeExit.h"
#include "NiagaraDataChannelAccessor.h"
#include "NiagaraDataChannelFunctionLibrary.h"
#include "NiagaraModule.h"
#include "PreviewScene.h"

namespace UE::DreamFX::Editor::Channel
{
	struct FPayloadValue
	{
		bool bBool = false;
		double Number = 0.0;
		FVector Triple = FVector::ZeroVector;

		bool Parse(const FFieldSpec& Field, const FJsonObject& Payload)
		{
			if (Field.Type == TEXT("bool"))
			{
				return Payload.HasTypedField<EJson::Boolean>(Field.Name) && Payload.TryGetBoolField(Field.Name, bBool);
			}
			if (Field.Type == TEXT("int") || Field.Type == TEXT("float"))
			{
				if (!Payload.HasTypedField<EJson::Number>(Field.Name) || !Payload.TryGetNumberField(Field.Name, Number)
					|| !FMath::IsFinite(Number)) { return false; }
				return Field.Type == TEXT("float") || (Number >= MIN_int32 && Number <= MAX_int32 && Number == static_cast<int32>(Number));
			}
			if (Field.Type != TEXT("position") && Field.Type != TEXT("vector")) { return false; }
			const TArray<TSharedPtr<FJsonValue>>* Values;
			if (!Payload.TryGetArrayField(Field.Name, Values) || Values->Num() != 3) { return false; }
			for (int32 Index = 0; Index < 3; ++Index)
			{
				const auto& Component = (*Values)[Index];
				if (!Component || Component->Type != EJson::Number || !Component->TryGetNumber(Triple[Index])
					|| !FMath::IsFinite(Triple[Index])) { return false; }
			}
			return true;
		}

		void Send(const FFieldSpec& Field, UNiagaraDataChannelWriter& Writer) const
		{
			const FName Name(*Field.Name);
			if (Field.Type == TEXT("bool")) { Writer.WriteBool(Name, 0, bBool); }
			else if (Field.Type == TEXT("int")) { Writer.WriteInt(Name, 0, static_cast<int32>(Number)); }
			else if (Field.Type == TEXT("float")) { Writer.WriteFloat(Name, 0, Number); }
			else if (Field.Type == TEXT("position")) { Writer.WritePosition(Name, 0, Triple); }
			else if (Field.Type == TEXT("vector")) { Writer.WriteVector(Name, 0, Triple); }
		}

		bool Receive(const FFieldSpec& Field, const UNiagaraDataChannelReader& Reader, FJsonObject& Received) const
		{
			const FName Name(*Field.Name);
			bool bValid = false;
			if (Field.Type == TEXT("bool"))
			{
				const bool Value = Reader.ReadBool(Name, 0, bValid);
				Received.SetBoolField(Field.Name, Value);
				return bValid && Value == bBool;
			}
			if (Field.Type == TEXT("int") || Field.Type == TEXT("float"))
			{
				const double Value = Field.Type == TEXT("int")
					? static_cast<double>(Reader.ReadInt(Name, 0, bValid)) : Reader.ReadFloat(Name, 0, bValid);
				Received.SetNumberField(Field.Name, Value);
				return bValid && Value == Number;
			}
			const FVector Value = Field.Type == TEXT("position")
				? Reader.ReadPosition(Name, 0, bValid) : Reader.ReadVector(Name, 0, bValid);
			TArray<TSharedPtr<FJsonValue>> Values;
			for (int32 Index = 0; Index < 3; ++Index) { Values.Add(MakeShared<FJsonValueNumber>(Value[Index])); }
			Received.SetArrayField(Field.Name, MoveTemp(Values));
			return bValid && Value == Triple;
		}
	};

	bool FPair::SetPayload(const FJsonObject& Payload, FString& Error)
	{
		if (Payload.Values.Num() != Decl.Fields.Num())
		{
			Error = TEXT("Consumer payload must exactly match the declared fields.");
			return false;
		}
		for (const FFieldSpec& Field : Decl.Fields)
		{
			const FName Name(*Field.Name);
			if (Name == TEXT("Emit") || Name == TEXT("Index") || Name == TEXT("Success") || Name == TEXT("Add"))
			{
				Error = TEXT("Field conflicts with a Niagara data interface pin: ") + Field.Name;
				return false;
			}
			FPayloadValue Value;
			if (!Value.Parse(Field, Payload))
			{
				Error = TEXT("Expected a typed value for payload.") + Field.Name;
				return false;
			}
			// Module pins and CPU particle data use simulation types, unlike the game API.
			FNiagaraVariable Literal(FNiagaraTypeHelper::GetSWCType(Field.Native), Name);
			if (Field.Type == TEXT("bool")) { Literal.SetValue(FNiagaraBool(Value.bBool)); }
			else if (Field.Type == TEXT("int")) { Literal.SetValue(static_cast<int32>(Value.Number)); }
			else if (Field.Type == TEXT("float") && FMath::Abs(Value.Number) <= MAX_flt)
			{
				Literal.SetValue(static_cast<float>(Value.Number));
			}
			else if ((Field.Type == TEXT("position") || Field.Type == TEXT("vector")) && Value.Triple.GetAbsMax() <= MAX_flt)
			{
				Literal.SetValue(FVector3f(Value.Triple));
			}
			if (!Literal.IsDataAllocated())
			{
				Error = TEXT("Value exceeds the Niagara simulation range: ") + Field.Name;
				return false;
			}
			Values.Add(MoveTemp(Literal));
		}
		return true;
	}

	bool Probe(const FDeclaration& Decl, UNiagaraDataChannelAsset& Asset, const FJsonObject& Payload,
		FJsonObject& Result, FString& Error)
	{
		if (!INiagaraModule::DataChannelsEnabled())
		{
			Error = TEXT("Niagara Data Channels are disabled.");
			return false;
		}
		if (Payload.Values.Num() != Decl.Fields.Num())
		{
			Error = TEXT("payload must include exactly one value for each declared field.");
			return false;
		}
		TArray<FPayloadValue> Values;
		for (const FFieldSpec& Field : Decl.Fields)
		{
			if (!Values.AddDefaulted_GetRef().Parse(Field, Payload))
			{
				Error = TEXT("Invalid or missing payload.") + Field.Name + TEXT(" of type ") + Field.Type;
				return false;
			}
		}

		// Never publish a verification record to the user's editor or game world.
		FPreviewScene Scene(FPreviewScene::ConstructionValues().SetTransactional(false).SetCreateDefaultLighting(false));
		UWorld* World = Scene.GetWorld();
		using Library = UNiagaraDataChannelLibrary;
		auto* Handler = World ? Library::GetNiagaraDataChannel(World, &Asset) : nullptr;
		if (!Handler || Handler->GetWorld() != World)
		{
			Error = TEXT("No Niagara Data Channel handler in the isolated preview world.");
			return false;
		}
		constexpr float Step = 1.0f / 60.0f;
		Handler->BeginFrame(Step);
		ON_SCOPE_EXIT { Handler->EndFrame(Step); };
		auto Read = [&]()
		{
			return Library::ReadFromNiagaraDataChannel_WithContext(World, &Asset,
				Library::GetUsableAccessContextFromNDC(&Asset), /*bReadPreviousFrame=*/false);
		};
		auto* Before = Read();
		if (!Before || Before->Num() != 0)
		{
			Error = TEXT("The probe needs a fresh empty game-side reader.");
			return false;
		}

		auto* Writer = Library::WriteToNiagaraDataChannel_WithContext(World, &Asset,
			Library::GetUsableAccessContextFromNDC(&Asset), 1, true, false, false, TEXT("DreamFX channelProbe"));
		if (!Writer || Writer->Num() != 1)
		{
			Error = TEXT("Niagara could not allocate a one-record game-side writer.");
			return false;
		}
		for (int32 Index = 0; Index < Values.Num(); ++Index) { Values[Index].Send(Decl.Fields[Index], *Writer); }
		Handler->Tick(Step, TG_PrePhysics);
		auto* Reader = Read();
		if (!Reader || Reader->Num() != 1)
		{
			Error = TEXT("Expected one published Data Channel record in the current frame.");
			return false;
		}
		auto Received = MakeShared<FJsonObject>();
		for (int32 Index = 0; Index < Values.Num(); ++Index)
		{
			if (!Values[Index].Receive(Decl.Fields[Index], *Reader, *Received))
			{
				Error = TEXT("Missing or different Data Channel value for ") + Decl.Fields[Index].Name;
				return false;
			}
		}
		Result.SetStringField(TEXT("asset"), Decl.Package);
		Result.SetStringField(TEXT("channelVersion"), Asset.Get()->GetVersion().ToString());
		Result.SetStringField(TEXT("transport"), TEXT("game"));
		Result.SetNumberField(TEXT("records"), Reader->Num());
		Result.SetObjectField(TEXT("received"), Received);
		return true;
	}
}

#endif
