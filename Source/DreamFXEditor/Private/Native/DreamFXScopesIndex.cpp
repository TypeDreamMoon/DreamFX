#include "Native/DreamFXScopesInternal.h"

#include "Misc/Paths.h"

namespace UE::DreamFX::Editor::SourceScopes
{
	// Escape path components before concatenation. A qualified module name can itself contain slashes.
	static FString Child(const FString& Parent, const TCHAR* Category, const FString& Name)
	{
		FString Component = Name.Replace(TEXT("~"), TEXT("~0")).Replace(TEXT("/"), TEXT("~1"));
		return Parent + TEXT("/") + Category + TEXT("/") + Component;
	}

	template<typename T>
	static FString EventAddress(const FString& Owner, const T& Handler)
	{
		FString Path = Child(Child(Owner, TEXT("source"), Handler.Source), TEXT("event"), Handler.Event);
		if constexpr (requires { Handler.UsageId; })
		{
			if (Handler.UsageId.IsValid())
			{
				Path = Child(Path, TEXT("id"), Handler.UsageId.ToString(EGuidFormats::Digits));
			}
		}
		return Path;
	}

	static bool Literal(const FValuePtr& Value)
	{
		if (!Value) { return false; }
		if (Value->Kind == EValueKind::Number || Value->Kind == EValueKind::Bool) { return true; }
		if (Value->Kind != EValueKind::Vector || Value->Elements.Num() < 2 || Value->Elements.Num() > 4) { return false; }
		for (const FValuePtr& Part : Value->Elements)
		{
			if (!Part || Part->Kind != EValueKind::Number) { return false; }
		}
		return true;
	}

	static FString ValueType(const FValuePtr& V)
	{
		switch (V->Kind)
		{
		case EValueKind::Number: return TEXT("number");
		case EValueKind::Bool: return TEXT("bool");
		case EValueKind::Vector: return TEXT("tuple");
		case EValueKind::Name: return TEXT("name");
		case EValueKind::String: return TEXT("string");
		case EValueKind::Array: return TEXT("array");
		case EValueKind::Call: return TEXT("call");
		case EValueKind::Hlsl: return TEXT("hlsl");
		case EValueKind::Curve: return TEXT("curve");
		default: return TEXT("expression");
		}
	}

	const FString& FSnapshot::TextFor(const FString& File) const
	{
		return File == Source.Path ? Text : Files.FindChecked(File).Text;
	}

	bool FSnapshot::Index(FString& Error)
	{
		TMap<FString, TArray<int32>> Starts;
		auto Offset = [&](const FString& File, const FSourceLocation& Location) -> int32
		{
			if (!Location.IsValid() || (File != Source.Path && !Files.Contains(File))) { return INDEX_NONE; }
			TArray<int32>& Lines = Starts.FindOrAdd(File);
			if (Lines.IsEmpty())
			{
				Lines.Add(0);
				const FString& Contents = TextFor(File);
				for (int32 I = 0; I < Contents.Len(); ++I)
				{
					if (Contents[I] == TEXT('\r') && Contents[I + 1] == TEXT('\n')) { ++I; }
					if (Contents[I] == TEXT('\r') || Contents[I] == TEXT('\n')) { Lines.Add(I + 1); }
				}
			}
			return Lines.IsValidIndex(Location.Line - 1) ? Lines[Location.Line - 1] + Location.Column - 1 : INDEX_NONE;
		};
		auto Add = [&](const FString& Path, const FString& File, const TCHAR* Kind, const FString& Name,
			const FSourceLocation& Location, int32 End, int32 Start = INDEX_NONE) -> FEntry&
		{
			FEntry& Item = Entries.AddDefaulted_GetRef();
			Item.Path = Path;
			Item.File = File;
			Item.Kind = Kind;
			Item.Name = Name;
			Item.Location = Location;
			Item.Start = Start == INDEX_NONE ? Offset(File, Location) : Start;
			Item.End = End;
			return Item;
		};
		auto Properties = [&](const FString& Owner, const TCHAR* Kind, const TArray<FPropertyEntry>& List)
		{
			for (const FPropertyEntry& P : List)
			{
				FEntry& Entry = Add(Child(Owner, Kind, P.Name), P.SourceFile, Kind, P.Name, P.Location, P.Value->EndOffset);
				Entry.Value = P.Value;
				Entry.Type = ValueType(P.Value);
			}
		};
		auto Stack = [&](const FString& Owner, const FStack& Block, const FString& EmitterName)
		{
			const TCHAR* Kind = LexStackKind(Block.Kind);
			FString Path = Child(Owner, TEXT("stack"), Kind);
			if (Block.Kind == EStackKind::SimulationStage) { Path = Child(Owner, TEXT("stage"), Block.Stage.Name); }
			if (Block.Kind == EStackKind::EventHandler) { Path = EventAddress(Owner, Block.Handler); }
			Add(Path, Block.SourceFile, TEXT("stack"), Kind, Block.Location, Block.EndOffset);
			for (const FStatement& S : Block.Statements)
			{
				const bool bModule = S.Kind == EStatementKind::ModuleCall;
				const TCHAR* Category = bModule ? TEXT("module") : TEXT("assignment");
				const FString Key = S.InstanceName.IsEmpty() ? S.Name : S.InstanceName;
				const FString Statement = Child(Path, Category, Key);
				FEntry& Row = Add(Statement, S.SourceFile, Category, Key, S.Location, S.EndOffset, S.StartOffset);
				Row.Type = bModule ? S.Name : S.TypeName;
				Row.Value = S.Value;
				Row.Emitter = EmitterName;
				Row.Stack = Block.Kind;
				Row.Module = S.InstanceName.IsEmpty() ? FPaths::GetCleanFilename(S.Name) : S.InstanceName;
				for (const FNamedArgument& Arg : S.Arguments)
				{
					FEntry& Input = Add(Child(Statement, TEXT("input"), Arg.Name), S.SourceFile, TEXT("input"),
						Arg.Name, Arg.Location, Arg.Value->EndOffset);
					Input.Value = Arg.Value;
					Input.Emitter = EmitterName;
					Input.Stack = Block.Kind;
					Input.Module = S.InstanceName.IsEmpty() ? FPaths::GetCleanFilename(S.Name) : S.InstanceName;
					Input.Type = ValueType(Arg.Value);
					// Only ordinary, enabled module inputs are candidates for a schema check.
					Input.bCandidate = !S.bDisabled && Block.Kind != EStackKind::SimulationStage
						&& Block.Kind != EStackKind::EventHandler && Literal(Arg.Value);
				}
			}
		};
		auto Emitter = [&](const FEmitter& E, const FString& Owner)
		{
			Properties(Owner, TEXT("setting"), E.Settings);
			for (const FStatement& S : E.Defaults)
			{
				FEntry& D = Add(Child(Owner, TEXT("default"), S.Name), S.SourceFile, TEXT("default"), S.Name,
					S.Location, S.EndOffset, S.StartOffset);
				D.Value = S.Value;
				D.Type = S.TypeName;
			}
			for (const FStack& S : E.Stacks) { Stack(Owner, S, E.Name); }
			for (const FRenderer& R : E.Renderers)
			{
				const FString Key = R.Name.IsEmpty() ? R.TypeName : R.Name;
				const FString Path = Child(Owner, TEXT("renderer"), Key);
				Add(Path, R.SourceFile, TEXT("renderer"), Key, R.Location, R.EndOffset).Type = R.TypeName;
				Properties(Path, TEXT("property"), R.Properties);
				Properties(Path, TEXT("material"), R.MaterialParameters);
				for (const FRendererBinding& B : R.Bindings)
				{
					Add(Child(Path, TEXT("binding"), B.PropertyName), R.SourceFile, TEXT("binding"),
						B.PropertyName, B.Location, B.TargetEndOffset);
				}
			}
		};
		Add(TEXT("/"), Source.Path, LexDocumentKind(Raw.Kind), Raw.Name, {1, 1}, Text.Len(), 0);
		Properties(TEXT(""), TEXT("setting"), Effective.Settings);
		for (const FParameterDecl& P : Effective.Parameters)
		{
			const TCHAR* Category = Raw.Kind == EDocumentKind::System ? TEXT("user") : TEXT("parameter");
			FEntry& Entry = Add(Child(TEXT(""), Category, P.Name), P.SourceFile, Category, P.Name, P.Location, P.EndOffset);
			Entry.Value = P.DefaultValue;
			Entry.Type = P.TypeName;
			Entry.bCandidate = Raw.Kind == EDocumentKind::System && Literal(P.DefaultValue);
		}
		for (const FStack& S : Effective.Stacks) { Stack(TEXT(""), S, TEXT("")); }
		if (Effective.Kind == EDocumentKind::Emitter) { Emitter(Effective.EmitterDefinition, TEXT("")); }
		for (const FEmitter& E : Effective.Emitters)
		{
			const FString Owner = Child(TEXT(""), TEXT("emitter"), E.Name);
			const FString& File = EmitterOwners.FindChecked(FName(*E.Name));
			Add(Owner, File, TEXT("emitter"), E.Name, E.Location, E.EndOffset);
			Emitter(E, Owner);
		}
		for (const FDynamicMesh& Mesh : Effective.DynamicMeshes)
		{
			Add(Child(TEXT(""), TEXT("mesh"), Mesh.Name), Mesh.SourceFile, TEXT("mesh"),
				Mesh.Name, Mesh.Location, Mesh.EndOffset);
		}
		if (Raw.BodyLocation.IsValid())
		{
			const int32 Start = Offset(Source.Path, Raw.BodyLocation);
			Add(TEXT("/body"), Source.Path, TEXT("body"), TEXT("Body"), Raw.BodyLocation, Start + Raw.Body.Len() + 2);
		}

		// One duplicate owner also invalidates otherwise unique descendants of that owner.
		TMap<FString, int32> Counts;
		for (const FEntry& E : Entries)
		{
			if (E.Start < 0 || E.End <= E.Start || E.End > TextFor(E.File).Len())
			{
				Error = TEXT("Cannot verify declaration range for ") + E.Path;
				return false;
			}
			++Counts.FindOrAdd(E.Path.ToLower());
		}
		for (FEntry& E : Entries)
		{
			FString Key = E.Path.ToLower();
			do
			{
				if (Counts.FindRef(Key) > 1) { E.bAmbiguous = true; break; }
				int32 Slash = 0;
				if (!Key.FindLastChar(TEXT('/'), Slash)) { break; }
				Key.LeftInline(Slash);
			}
			while (!Key.IsEmpty());
			E.bCandidate &= !E.bAmbiguous && E.File == Source.Path && Raw.Kind == EDocumentKind::System;
		}
		return true;
	}
}
