#include "Native/DreamFXNativeEdit.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "Internationalization/Regex.h"
#include "Native/DreamFXNativeTransaction.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::DreamFX::Editor::NativeScopes
{
	static bool ParseGravity(FString Text, FVector3f& Value)
	{
		if (Text.Len() > 256) { return false; }
		Text.TrimStartAndEndInline();
		if (!Text.RemoveFromStart(TEXT("(")) || !Text.RemoveFromEnd(TEXT(")"))) { return false; }
		TArray<FString> Channels;
		Text.ParseIntoArray(Channels, TEXT(","), false);
		if (Channels.Num() != 3) { return false; }
		const FRegexPattern Decimal(TEXT("^[+-]?(?:[0-9]+(?:[.][0-9]*)?|[.][0-9]+)(?:[eE][+-]?[0-9]+)?$"));
		for (int32 I = 0; I < 3; ++I)
		{
			Channels[I].TrimStartAndEndInline();
			FRegexMatcher Matcher(Decimal, Channels[I]);
			if (!Matcher.FindNext()) { return false; }
			const double Number = FCString::Atod(*Channels[I]);
			if (!FMath::IsFinite(Number) || FMath::Abs(Number) > MAX_flt) { return false; }
			Value[I] = float(Number);
		}
		return true;
	}

	static bool ExactlySelected(const FObject& Request, const FString& Expected)
	{
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		return Request->TryGetArrayField(TEXT("selected"), Items) && Items && Items->Num() == 1
			&& (*Items)[0].IsValid() && (*Items)[0]->Type == EJson::String && (*Items)[0]->AsString() == Expected;
	}

	// Interpolated spawning maintains a second copy of the particle-update constant.
	// It is part of this same literal. Never synthesize an override or create a parameter.
	struct FGravity
	{
		FName Emitter;
		FName Module;
		FNiagaraVariable Variable;
		TArray<UNiagaraScript*> Scripts;

		bool Resolve(const FSnapshot& Snapshot, const FEntry& Input, const FVector3f& Expected)
		{
			if (!Input.Script || !Input.Script->IsIn(Snapshot.System)) { return false; }
			Variable = FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), Input.Parameter);
			Module = Input.Module;
			for (const FNiagaraEmitterHandle& Handle : Snapshot.System->GetEmitterHandles())
			{
				const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
				if (!Data || Data->UpdateScriptProps.Script != Input.Script) { continue; }
				if (!Scripts.IsEmpty()) { return false; }
				Emitter = Handle.GetName();
				Scripts.Add(Input.Script);
				if (Data->UsesInterpolatedSpawning()) { Scripts.Add(Data->SpawnScriptProps.Script); }
			}
			if (Scripts.IsEmpty()) { return false; }
			for (UNiagaraScript* Script : Scripts)
			{
				if (!Script || !Script->IsIn(Snapshot.System) || !Matches(*Script, Expected)) { return false; }
			}
			return true;
		}

		bool Matches(const UNiagaraScript& Script, const FVector3f& Value) const
		{
			const uint8* Data = Script.RapidIterationParameters.GetParameterData(Variable);
			return Data && FMemory::Memcmp(Data, &Value, sizeof(Value)) == 0;
		}

		bool Set(UNiagaraScript& Script, const FVector3f& Value) const
		{
			return Script.RapidIterationParameters.SetParameterData(reinterpret_cast<const uint8*>(&Value), Variable, false)
				&& Matches(Script, Value);
		}

		// Only the disposable system gets a view model. A graph override, a missing
		// input, a different type or a value hidden behind a switch must not pass.
		bool CheckLiveInput(UNiagaraSystem* Copy, const FVector3f& Expected, FString& Error) const
		{
			const FStackAddress Address = FStackAddress(Copy).WithEmitter(Emitter)
				.WithScript(TEXT("ParticleUpdateScript")).WithModule(Module).WithInput(TEXT("Gravity"));
			FInputSchema Schema;
			FInputValue Value;
			TArray<FString> Errors;
			if (!FNiagaraAdapter::GetInputSchema(Address, Schema, Errors)
				|| Schema.Name != TEXT("Gravity") || Schema.Type != FNiagaraTypeDefinition::GetVec3Def()
				|| !FNiagaraAdapter::GetInput(Address, Value, Errors) || Value.Mode != EInputValueMode::Literal
				|| Value.LiteralBytes.Num() != sizeof(Expected)
				|| FMemory::Memcmp(Value.LiteralBytes.GetData(), &Expected, sizeof(Expected)) != 0)
			{
				Error = TEXT("Gravity is unavailable, nonliteral or different on the live stack. ") + FString::Join(Errors, TEXT(" | "));
				return false;
			}
			return true;
		}
	};

	static bool Rehearse(const FSnapshot& Original, const FEntry& Entry, const FVector3f& Before, const FVector3f& After,
		TStrongObjectPtr<UNiagaraSystem>& Copy, const FObject& Result, FString& Error)
	{
		Copy.Reset(DuplicateObject<UNiagaraSystem>(Original.System, GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UNiagaraSystem::StaticClass(), TEXT("DreamFXDraft"))));
		if (!Copy.IsValid()) { Error = TEXT("Cannot duplicate the system for review."); return false; }
		Copy->ClearFlags(RF_Public | RF_Standalone);
		Copy->SetFlags(RF_Transient);
		FSnapshot Draft;
		Draft.Capture(*Copy.Get());
		const FEntry* Candidate = Draft.Entries.FindByPredicate([&](const FEntry& Item) { return Item.Path == Entry.Path; });
		FGravity Gravity;
		if (!Candidate || !Draft.Blocker.IsEmpty() || !Gravity.Resolve(Draft, *Candidate, Before))
		{
			Error = TEXT("Cannot uniquely resolve the same gravity literal on the copy. ") + Draft.Blocker;
			return false;
		}
		if (!Gravity.CheckLiveInput(Copy.Get(), Before, Error)) { return false; }
		for (UNiagaraScript* Script : Gravity.Scripts)
		{
			if (!Gravity.Matches(*Script, Before) || !Gravity.Set(*Script, After))
			{
				Error = TEXT("Cannot update the existing constant on the copy.");
				return false;
			}
		}
		FCompileStateInfo State;
		TArray<FString> Errors;
		FNiagaraAdapter::RequestCompileAsync(Copy.Get(), true);
		const bool bCompiled = FNiagaraAdapter::WaitAndCollect(Copy.Get(), false, State, Errors);
		Result->SetStringField(TEXT("draftCompile"), State.StatusName);
		Result->SetBoolField(TEXT("gpuVerified"), false);
		if (!bCompiled)
		{
			Error = TEXT("Draft VM compilation failed. ") + FString::Join(Errors, TEXT(" | "));
			return false;
		}
		if (!Gravity.CheckLiveInput(Copy.Get(), After, Error)) { return false; }
		FSnapshot Current;
		Current.Capture(*Original.System);
		if (Current.Stamp != Original.Stamp)
		{
			Error = TEXT("Original changed during draft validation. Read the scope again.");
			return false;
		}
		return true;
	}

	struct FReview
	{
		FString Id;
		FString Binding;
		TWeakObjectPtr<UNiagaraSystem> System;
		double Deadline = 0;
	};

	bool Edit(const FObject& Request, const FObject& Result, const FSnapshot& Snapshot, const FEntry& Entry, FString& Error)
	{
		const bool bApply = Request->GetStringField(TEXT("action")) == TEXT("applyEdit");
		FString Revision, Value, Target = TEXT("transient");
		if (Snapshot.bManaged) { Error = TEXT("Managed asset. Review its source instead."); return false; }
		if (!Snapshot.Blocker.IsEmpty()) { Error = Snapshot.Blocker; return false; }
		if (!Entry.Script) { Error = TEXT("Only an existing unbound CPU GravityForce.Gravity literal is editable."); return false; }
		if (!Request->TryGetStringField(TEXT("revision"), Revision) || Revision != Snapshot.Revision(Entry.Path))
		{
			Error = TEXT("Revision conflict at ") + Entry.Path + TEXT(". Read the scope again.");
			return false;
		}
		if (Request->HasField(TEXT("target")) && !Request->TryGetStringField(TEXT("target"), Target))
		{
			Error = TEXT("Invalid edit target.");
			return false;
		}
		const bool bNative = Target == TEXT("native");
		if (!bNative && Target != TEXT("transient")) { Error = TEXT("Unsupported edit target."); return false; }
		FString EditorIdentity;
		if (bNative && !CanTransact(Snapshot, EditorIdentity, Error)) { return false; }
		const FString Previous = Entry.Detail->GetStringField(TEXT("value"));
		FVector3f Before, After;
		FGravity Gravity;
		if (!Request->HasTypedField<EJson::String>(TEXT("value")) || !Request->TryGetStringField(TEXT("value"), Value)
			|| !ParseGravity(Previous, Before) || !ParseGravity(Value, After) || Before == After
			|| !Gravity.Resolve(Snapshot, Entry, Before))
		{
			Error = TEXT("Expected a changed, finite (x, y, z) Gravity literal and matching rapid iteration stores.");
			return false;
		}
		static TMap<FString, FReview> Reviews;
		const FString Asset = Snapshot.System->GetPathName();
		const FString Binding = Digest(Revision + EditorIdentity + Target + Value);
		FString ReviewId;
		if (bApply)
		{
			const FReview* Review = Reviews.Find(Asset);
			if (!ExactlySelected(Request, Entry.Path) || !Request->TryGetStringField(TEXT("reviewId"), ReviewId)
				|| !Review || Review->Id != ReviewId || Review->Binding != Binding || Review->System.Get() != Snapshot.System
				|| Review->Deadline <= FPlatformTime::Seconds())
			{
				Error = TEXT("Select exactly the reviewed scope and provide a current, unused reviewId.");
				return false;
			}
			Reviews.Remove(Asset);
		}
		TStrongObjectPtr<UNiagaraSystem> Hold(Snapshot.System), Copy;
		if (!Rehearse(Snapshot, Entry, Before, After, Copy, Result, Error)) { return false; }
		Result->SetStringField(TEXT("oldValue"), Previous);
		Result->SetStringField(TEXT("newValue"), Value);
		Result->SetStringField(TEXT("target"), Target);
		Result->SetBoolField(TEXT("pendingSave"), false);
		Result->SetBoolField(TEXT("saved"), false);
		if (!bApply)
		{
			for (auto It = Reviews.CreateIterator(); It; ++It)
			{
				if (!It.Value().System.IsValid() || It.Value().Deadline <= FPlatformTime::Seconds()) { It.RemoveCurrent(); }
			}
			if (Reviews.Num() >= 64 && !Reviews.Contains(Asset)) { Error = TEXT("Too many active native reviews."); return false; }
			FReview& Review = Reviews.FindOrAdd(Asset);
			Review.Id = FGuid::NewGuid().ToString();
			Review.System = Snapshot.System;
			Review.Binding = Binding;
			Review.Deadline = FPlatformTime::Seconds() + 300;
			Result->SetStringField(TEXT("reviewId"), Review.Id);
			return true;
		}

		if (bNative) { return Apply(Snapshot, Entry, Gravity.Scripts, Before, After, EditorIdentity, Result, Error); }

		// Keep the latest applied draft inspectable without creating a package on disk.
		static TStrongObjectPtr<UNiagaraSystem> LastDraft;
		LastDraft = MoveTemp(Copy);
		Result->SetStringField(TEXT("draftAsset"), LastDraft->GetPathName());
		return true;
	}
}
