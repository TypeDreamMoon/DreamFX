#include "DreamFXGenerator.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

#include "Adapter/DreamFXNiagaraAdapter.h"
#include "DreamFXExpressions.h"
#include "DreamFXDynamicMesh.h"
#include "DreamFXEmitterMerge.h"
#include "DreamFXSystemInheritance.h"
#include "DreamFXModule.h"
#include "DreamFXParser.h"
#include "DreamFXProvenance.h"
#include "DreamFXPreviewHistory.h"
#include "DreamFXValueLowering.h"
#include "Diff/DreamFXAssetFacts.h"
#include "Diff/DreamFXBuildSafetyGate.h"
#include "Diff/DreamFXLossReview.h"
#include "Generation/DreamFXModuleGenerator.h"
#include "Generation/DreamFXPlanDigest.h"
#include "Lint/DreamFXLint.h"
#include "Native/DreamFXPackageRevision.h"
#include "Schema/DreamFXModuleLibrary.h"
#include "Schema/DreamFXSettings.h"
#include "Schema/DreamFXSettingsRecords.h"
#include "NiagaraEffectType.h"
#include "Schema/DreamFXModuleLibraryCache.h"
#include "SourceFiles/DreamFXPaths.h"
#include "WriteBack/DreamFXSourceValue.h"

#include "Dom/JsonObject.h"
#include "JsonObjectConverter.h"
#include "Misc/EngineVersionComparison.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "NiagaraCommon.h"
#include "NiagaraMeshRendererProperties.h"
#include "NiagaraEmitter.h"
#include "NiagaraEmitterHandle.h"
#include "NiagaraScript.h"
#include "NiagaraSystem.h"
#include "NiagaraSystemFactoryNew.h"
#include "PackageTools.h"
#include "UObject/Package.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonWriter.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

namespace UE::DreamFX::Editor
{
	namespace
	{
		/**
		 * Every module and dynamic input asset a build touched, with the version each exposed at the
		 * time (R7, plan-v2 W3).
		 *
		 * Collected during planning rather than read back afterwards, because the asset pointer is in
		 * hand exactly once -- at resolution -- and turning a path back into an asset later would mean
		 * loading it again to ask a question that was already answerable.
		 */
		struct FDependencySet
		{
			TArray<FString> Paths;
			/** Asset path -> "Major.Minor:Guid". */
			TMap<FString, FString> Versions;
			/** Selected script versions and their transitive compile inputs, not just exposed version labels. */
			TMap<FString, FString> CompileInputs;

			void Add(const UNiagaraScript* Asset, const FGuid& SelectedVersion)
			{
				if (Asset == nullptr)
				{
					return;
				}
				const FString Path = Asset->GetPathName();
				Paths.AddUnique(Path);
				Versions.Add(Path, FNiagaraAdapter::GetScriptVersion(Asset).ToStampString());
				FNiagaraVMExecutableDataId CompileId;
#if UE_VERSION_OLDER_THAN(5, 9, 0)
				Asset->ComputeVMCompilationId(CompileId, SelectedVersion);
#else
				Asset->ComputeVMCompilationId(CompileId, SelectedVersion, /*TargetPlatform=*/nullptr);
#endif
				FString CompileKey;
				CompileId.AppendKeyString(CompileKey);
				CompileInputs.Add(TEXT("module:") + Path + TEXT("@") + SelectedVersion.ToString(), HashSourceText(CompileKey));
			}
		};

		/**
		 * One resolved write, addressed by its input-name path relative to the owning module.
		 *
		 * A path rather than a name because a dynamic input chain is just a deeper address:
		 * `SpriteSizeMin = ToonPulse(Frequency = RandomRangeFloat(Min = 1))` becomes three writes at
		 * [SpriteSizeMin], [SpriteSizeMin, Frequency] and [SpriteSizeMin, Frequency, Min]. Written in
		 * that order, each level exists before the next one addresses through it.
		 */
		struct FPlannedInput
		{
			TArray<FName> Path;
			FInputValue Value;
			FSourceLocation Location;

			/** For a dynamic input write, the script version its node is rebound to (R1b). */
			FGuid DynamicInputVersion;

			/**
			 * Whether this write is a static switch (plan-v6 P1).
			 *
			 * Recorded here because this is where it is known: the module schema is in hand while
			 * planning and gone by the time the write happens. Writing a switch changes which *other*
			 * inputs exist, so it ends the write scope's structural epoch -- the same reason the
			 * switch pass runs before the value pass a few lines below.
			 */
			bool bIsStaticSwitch = false;

			/**
			 * The input's Niagara variable name, for the static switch pin write.
			 *
			 * Recorded for the same reason as the flag above -- the schema is in hand while planning
			 * and gone by the time the write happens -- and recorded for *every* input, not just the
			 * ones the schema calls switches, because that flag is not reliable: it comes back false
			 * for modules whose stack topology could not be probed, and those inputs then took the
			 * path that cannot carry a switch. Asking the module node whether it declares a switch by
			 * this name is a fact; the flag is a report.
			 *
			 * Distinct from `Path`, which carries the spelling the external edit API addresses by --
			 * `Life Cycle Mode`, not `LifeCycleMode`. Neither is derivable from the other.
			 */
			FName NiagaraName;

			/**
			 * The input's declared type, kept because its static flag is the routing signal.
			 *
			 * `bIsStaticSwitch` above is a *report* and comes back false whenever the module's stack
			 * topology could not be probed; the type comes straight from that topology and carries
			 * `TF_Static` whenever the engine considers the input static -- which is exactly the
			 * condition under which the external edit API will refuse to write it.
			 */
			FNiagaraTypeDefinition InputType;
		};

		/**
		 * Flags everything one argument planned as a static switch write.
		 *
		 * A range rather than a single entry because one argument can plan several writes, and the
		 * caller records the start index before planning so it does not have to know how many.
		 */
		void MarkStaticSwitch(TArray<FPlannedInput>& Inputs, int32 FirstIndex, bool bIsStaticSwitch,
			FName NiagaraName, const FNiagaraTypeDefinition& InputType)
		{
			// Name and type are recorded whatever the flag says. The schema cannot always tell that an
			// input is a switch -- only FNiagaraExt_StackInputTopology::bIsStaticSwitch reports it, and
			// it comes back false for modules whose topology could not be probed -- so the write path
			// routes on the type's static flag and asks the graph, rather than trusting the flag.
			for (int32 Index = FirstIndex; Index < Inputs.Num(); ++Index)
			{
				Inputs[Index].NiagaraName = NiagaraName;
				Inputs[Index].InputType = InputType;
				if (bIsStaticSwitch)
				{
					Inputs[Index].bIsStaticSwitch = true;
				}
			}
		}

		/** One entry of a folded Set Parameters module (L2). */
		struct FPlannedSetParameter
		{
			FName Name;
			FNiagaraTypeDefinition Type;
			FInputValue Value;
			FSourceLocation Location;

			/** As FPlannedInput: the entry's own value may itself be a pinned dynamic input (R1b). */
			FGuid DynamicInputVersion;

			/** Writes below the entry itself: the dynamic input chain hanging off it, if any. */
			TArray<FPlannedInput> NestedInputs;
		};

		struct FPlannedModule
		{
			FString SourceName;
			UNiagaraScript* Asset = nullptr;
			TArray<FPlannedInput> Inputs;
			FSourceLocation Location;

			/** `Foo() as Foo003`: the node name the rebuilt module must land on (see FStatement). */
			FString InstanceName;

			/** `Foo@1.2(...)`: the version the module is rebound to after it is added (R1b). */
			FGuid VersionGuid;

			/** When true this is a Set Parameters module and Parameters holds its entries. */
			bool bIsSetParameters = false;
			TArray<FPlannedSetParameter> Parameters;

			/** `disabled Foo(...)`: added to the stack, then switched off (plan-v3 E4-2). */
			bool bDisabled = false;
		};

		struct FPlannedStack
		{
			EStackKind Kind = EStackKind::ParticleUpdate;
			FName ScriptName;
			TArray<FPlannedModule> Modules;
			FSourceLocation Location;
		};

		struct FPlannedBinding
		{
			FString PropertyName;
			FName Target;
			FSourceLocation Location;
		};

		struct FPlannedRenderer
		{
			UClass* Class = nullptr;
			FString PropertiesJson;
			TArray<FPlannedBinding> Bindings;
			FSourceLocation Location;
		};

		/** One `Defaults = { … }` entry: what reading this parameter produces when nothing set it. */
		struct FPlannedParameterDefault
		{
			FNiagaraVariableBase Variable;
			FParameterDefault::EMode Mode = FParameterDefault::EMode::Value;
			FName Binding;
			FInputValue Value;
			FSourceLocation Location;
		};

		/**
		 * An `OnEvent(...)` block: the handler's spec plus its module stack. Applied after every
		 * emitter exists, because the spec names a source emitter that may be declared later.
		 */
		struct FPlannedEventHandler
		{
			FEventHandlerSpec Spec;
			FPlannedStack Stack;
			FSourceLocation Location;
		};

		/**
		 * A `Stage name(...)` block: the stage's spec plus its module stack. Applied one stage at a
		 * time through the zero-usage-id slice, in declaration order, which is also stage run order.
		 */
		struct FPlannedSimulationStage
		{
			FSimulationStageSpec Spec;
			FPlannedStack Stack;
			FSourceLocation Location;
		};

		struct FPlannedEmitter
		{
			FName Name;
			UNiagaraEmitter* Parent = nullptr;
			FGuid ParentVersion;
			TArray<FPlannedStack> Stacks;
			TArray<FPlannedEventHandler> EventHandlers;
			TArray<FPlannedSimulationStage> SimulationStages;
			TArray<FPlannedRenderer> Renderers;
			TArray<FPlannedParameterDefault> ParameterDefaults;
			TArray<FParameterDefault> InheritedParameterDefaults;
			TSet<FString> ImplicitSettingResets;
			FString PropertiesJson;
			FSourceLocation Location;
		};

		struct FPlannedUserVariable
		{
			FName Name;
			FNiagaraTypeDefinition Type;
			FString Description;
			FInputValue DefaultValue;
			/** A `DI<T>` parameter's declared configuration, verbatim. Empty for every other type. */
			FString DataInterfaceJson;
			/** Composed group path ("Outer|Inner"), from [Group=..] or a Group("Name") { ... } scope. Empty = top level. */
			FString GroupPath;
			/** Explicit [SortPriority=..]; INDEX_NONE = none written, plan order decides. */
			int32 SortPriority = INDEX_NONE;
			FSourceLocation Location;
		};

		struct FPlan
		{
			FString PackagePath;
			FString AssetName;
			FString FullAssetPath;
			FString SystemPropertiesJson;
			TSet<FString> ImplicitSettingResets;
			TArray<FPlannedUserVariable> UserVariables;
			TArray<FPlannedStack> SystemStacks;
			TArray<FPlannedEmitter> Emitters;
			FDependencySet Dependencies;
			FString EffectiveSourceHash;
		};

		/** Converts a literal AST value into JSON for the object-property blob writers. */
		bool ValueToJson(const FValue& Value, const FString& DefaultRoot, const FString& PropertyName,
			FDiagnosticSink& Diagnostics, TSharedPtr<FJsonValue>& OutJson)
		{
			switch (Value.Kind)
			{
			case EValueKind::Number:
				OutJson = MakeShared<FJsonValueNumber>(Value.Number);
				return true;

			case EValueKind::Bool:
				OutJson = MakeShared<FJsonValueBoolean>(Value.bBool);
				return true;

			case EValueKind::Name:
				// Enum entries serialise as their name; the JSON-to-struct converter resolves them.
				OutJson = MakeShared<FJsonValueString>(Value.Text);
				return true;

			case EValueKind::String:
			{
				// plan-v5 R4. A quoted structured value is spliced in as JSON rather than written as a
				// JSON *string*, which is how `MaterialParameters` and the other struct-shaped renderer
				// properties survive a round trip (see TryWriteJsonBlob in the decompiler).
				//
				// Gated on the leading brace and on the parse succeeding, so an ordinary string
				// property is unaffected: no renderer property in the engine holds a string that both
				// starts with `{`/`[` and is valid JSON, and one that did would have been written by
				// this same pair of rules anyway.
				if (Value.Text.StartsWith(TEXT("{")) || Value.Text.StartsWith(TEXT("[")))
				{
					TSharedPtr<FJsonValue> Parsed;
					const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Value.Text);
					if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
					{
						OutJson = Parsed;
						return true;
					}
				}

				// A quoted string in a property block is an asset reference often enough that resolving
				// the DreamFX root prefix is the useful default; plain strings pass through unchanged
				// because resolution only rewrites references that carry a root or look like a path.
				FString Resolved;
				FString Error;
				if (Value.Text.Contains(TEXT(":")) || Value.Text.StartsWith(TEXT("/")))
				{
					if (!FDreamFXPaths::ResolveAssetPath(Value.Text, DefaultRoot, Resolved, Error))
					{
						Diagnostics.Error(TEXT("DFX3010"), Value.Location,
							FString::Printf(TEXT("Property '%s': %s"), *PropertyName, *Error));
						return false;
					}
					// The external edit API's JSON importer rejects bare package paths -- its reference
					// converter demands the Package.Object form. ResolveAssetPath already assumes the
					// asset shares the package's short name when it strips a suffix, so appending it
					// back is lossless.
					OutJson = MakeShared<FJsonValueString>(
						FString::Printf(TEXT("%s.%s"), *Resolved, *FPackageName::GetShortName(Resolved)));
					return true;
				}
				OutJson = MakeShared<FJsonValueString>(Value.Text);
				return true;
			}

			case EValueKind::Vector:
			{
				// Vector-shaped properties are structs with X/Y/Z/W (or R/G/B/A) members. Component
				// count picks the naming, matching how the engine serialises FVector2D / FLinearColor.
				static const TCHAR* const XyzwNames[] = { TEXT("X"), TEXT("Y"), TEXT("Z"), TEXT("W") };
				static const TCHAR* const RgbaNames[] = { TEXT("R"), TEXT("G"), TEXT("B"), TEXT("A") };

				if (Value.Elements.Num() < 2 || Value.Elements.Num() > 4)
				{
					Diagnostics.Error(TEXT("DFX4002"), Value.Location,
						FString::Printf(TEXT("Property '%s': a vector literal must have 2 to 4 components."), *PropertyName));
					return false;
				}

				const bool bColor = Value.Elements.Num() == 4 && PropertyName.Contains(TEXT("Color"));
				const TCHAR* const* Names = bColor ? RgbaNames : XyzwNames;

				TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
				for (int32 Index = 0; Index < Value.Elements.Num(); ++Index)
				{
					const FValuePtr& Element = Value.Elements[Index];
					if (!Element.IsValid() || Element->Kind != EValueKind::Number)
					{
						Diagnostics.Error(TEXT("DFX4005"), Value.Location,
							FString::Printf(TEXT("Property '%s': component %d is not a number."), *PropertyName, Index));
						return false;
					}
					Object->SetNumberField(Names[Index], Element->Number);
				}
				OutJson = MakeShared<FJsonValueObject>(Object);
				return true;
			}

			case EValueKind::Array:
			{
				TArray<TSharedPtr<FJsonValue>> Elements;
				for (const FValuePtr& Element : Value.Elements)
				{
					TSharedPtr<FJsonValue> ElementJson;
					if (!Element.IsValid() || !ValueToJson(*Element, DefaultRoot, PropertyName, Diagnostics, ElementJson))
					{
						return false;
					}
					Elements.Add(ElementJson);
				}
				OutJson = MakeShared<FJsonValueArray>(Elements);
				return true;
			}

			default:
				Diagnostics.Error(TEXT("DFX4005"), Value.Location,
					FString::Printf(TEXT("Property '%s': only literal values are allowed in a property block."), *PropertyName));
				return false;
			}
		}

		/** `ModulePaths` configures DreamFX itself and never reaches the asset. */
		bool IsGeneratorOnlySetting(const FString& Name)
		{
			return Name.Equals(TEXT("ModulePaths"), ESearchCase::IgnoreCase);
		}

		/** `box(minX, minY, minZ, maxX, maxY, maxZ)` -> the JSON shape FBox serialises to. */
		bool BoxCallToJson(const FValue& Value, const FString& PropertyName, FDiagnosticSink& Diagnostics,
			TSharedPtr<FJsonValue>& OutJson)
		{
			if (Value.Elements.Num() != 6)
			{
				Diagnostics.Error(TEXT("DFX4023"), Value.Location,
					FString::Printf(TEXT("Property '%s': box() takes 6 numbers -- minX, minY, minZ, maxX, maxY, maxZ."),
						*PropertyName));
				return false;
			}

			double Components[6] = {};
			for (int32 Index = 0; Index < 6; ++Index)
			{
				const FValuePtr& Element = Value.Elements[Index];
				if (!Element.IsValid() || Element->Kind != EValueKind::Number)
				{
					Diagnostics.Error(TEXT("DFX4023"), Value.Location,
						FString::Printf(TEXT("Property '%s': box() argument %d is not a number."), *PropertyName, Index));
					return false;
				}
				Components[Index] = Element->Number;
			}

			auto MakePoint = [](double X, double Y, double Z)
			{
				TSharedRef<FJsonObject> Point = MakeShared<FJsonObject>();
				Point->SetNumberField(TEXT("X"), X);
				Point->SetNumberField(TEXT("Y"), Y);
				Point->SetNumberField(TEXT("Z"), Z);
				return Point;
			};

			TSharedRef<FJsonObject> Box = MakeShared<FJsonObject>();
			Box->SetObjectField(TEXT("Min"), MakePoint(Components[0], Components[1], Components[2]));
			Box->SetObjectField(TEXT("Max"), MakePoint(Components[3], Components[4], Components[5]));
			// FBox is ignored entirely unless IsValid is set; a box that reads as invalid silently does
			// nothing, which is the worst possible failure mode for a bounds setting.
			Box->SetNumberField(TEXT("IsValid"), 1);
			OutJson = MakeShared<FJsonValueObject>(Box);
			return true;
		}

		FString SerializeJsonObject(const TSharedRef<FJsonObject>& Object)
		{
			FString Result;
			const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Result);
			FJsonSerializer::Serialize(Object, Writer);
			return Result;
		}

		/** Translates a `Settings = { }` block into the JSON blob the property writers take. */
		/**
		 * Writes Value at a dotted property path, creating the objects along the way.
		 *
		 * `Platforms.QualityLevelMask` has to arrive as a nested object because that is what
		 * SetObjectProperties reads it back out of -- FNiagaraPlatformSet is a struct, and the mask is
		 * one int32 inside it. A path with no dot is the ordinary case and lands as a plain field.
		 */
		void SetJsonFieldByPath(const TSharedRef<FJsonObject>& Root, const FString& Path,
			const TSharedPtr<FJsonValue>& Value)
		{
			TArray<FString> Segments;
			Path.ParseIntoArray(Segments, TEXT("."));
			if (Segments.Num() <= 1)
			{
				Root->SetField(Path, Value);
				return;
			}

			TSharedRef<FJsonObject> Object = Root;
			for (int32 Index = 0; Index < Segments.Num() - 1; ++Index)
			{
				const TSharedPtr<FJsonObject>* Existing = nullptr;
				if (Object->TryGetObjectField(Segments[Index], Existing) && Existing != nullptr && Existing->IsValid())
				{
					Object = Existing->ToSharedRef();
					continue;
				}
				const TSharedRef<FJsonObject> Child = MakeShared<FJsonObject>();
				Object->SetObjectField(Segments[Index], Child);
				Object = Child;
			}
			Object->SetField(Segments.Last(), Value);
		}

		// Do this before AcquireSystem. A failed load must not be imported as a null reference.
		bool ResolveEffectType(const FValue& Value, const FString& Root, FDiagnosticSink& Diagnostics,
			TSharedPtr<FJsonValue>& Out)
		{
			auto Reject = [&](const FString& Why)
			{
				Diagnostics.Error(TEXT("DFX3010"), Value.Location,
					FString::Printf(TEXT("EffectType '%s': %s"), *Value.Text, *Why));
				return false;
			};
			if ((Value.Kind == EValueKind::Name || Value.Kind == EValueKind::String)
				&& Value.Text.Equals(TEXT("None"), ESearchCase::IgnoreCase))
			{
				Out = MakeShared<FJsonValueString>(TEXT("None"));
				return true;
			}
			if (Value.Kind != EValueKind::String)
			{
				return Reject(TEXT("expected a quoted Niagara Effect Type path or None"));
			}
			FString Resolved, Why;
			if (!FDreamFXPaths::ResolveAssetPath(Value.Text, Root, Resolved, Why)) { return Reject(Why); }
			if (Resolved.Contains(TEXT(":")) || Resolved.Contains(TEXT(".")))
			{
				return Reject(TEXT("use a top-level package path or its matching Package.Object path"));
			}
			if (!FPackageName::IsValidLongPackageName(Resolved, true) || !FPackageName::DoesPackageExist(Resolved))
			{
				return Reject(TEXT("the package is missing or its content root is not mounted"));
			}
			const FString ObjectPath = Resolved + TEXT(".") + FPackageName::GetShortName(Resolved);
			UObject* Found = StaticLoadObject(UObject::StaticClass(), nullptr, *ObjectPath, nullptr, LOAD_NoWarn | LOAD_Quiet | LOAD_NoRedirects);
			if (!IsValid(Found) || !Found->IsA<UNiagaraEffectType>() || !Found->IsAsset()
				|| Found->GetPathName() != ObjectPath)
			{
				return Reject(TEXT("the declared asset is not a Niagara Effect Type"));
			}
			Out = MakeShared<FJsonValueString>(Found->GetPathName());
			return true;
		}

		bool PlanSettings(const TArray<FPropertyEntry>& Settings, TArrayView<const FSettingMapping> Mappings,
			const FString& DefaultRoot, const TCHAR* ScopeLabel, FDiagnosticSink& Diagnostics, FString& OutJson,
			const TSharedPtr<FJsonObject>& Defaults, TSet<FString>& OutImplicitResets)
		{
			bool bOk = true;
			TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
			TSet<FString> DeclaredProperties;
			const bool bOwnsPlatform = Mappings.ContainsByPredicate([](const FSettingMapping& Field)
				{ return Field.Kind == ESettingKind::PlatformSet && Field.CanGenerate(); });
			TArray<const TCHAR*> Companions;

			// A rebuild owns the supported settings, including ones removed from the source. Seed
			// only these fields from a fresh asset; copying the whole default blob would reset GUIDs,
			// graphs, renderers and other state outside Settings' ownership.
			for (const FSettingMapping& Mapping : Mappings)
			{
				if (!Defaults.IsValid()) { break; } // Native children retain omitted parent settings.
				if (!Mapping.CanGenerate() || (bOwnsPlatform && Mapping.Kind == ESettingKind::Mask)) { continue; }
				const TSharedPtr<FJsonValue> Value = Mapping.Read(Defaults);
				if (!Value.IsValid())
				{
					Diagnostics.Error(TEXT("DFX3020"), FSourceLocation(),
						FString::Printf(TEXT("Cannot read the default for %s setting '%s'."), ScopeLabel, Mapping.SourceName));
					return false;
				}
				FString Reason;
				if (!Mapping.CheckExtensionValue(Value, Reason))
				{
					Diagnostics.Error(TEXT("DFX3020"), FSourceLocation(),
						FString::Printf(TEXT("Unsupported %s default for %s. %s"), ScopeLabel, Mapping.SourceName, *Reason));
					return false;
				}
				if (Mapping.bReviewImplicitReset) { OutImplicitResets.Add(Mapping.PropertyName); }
				SetJsonFieldByPath(Properties, Mapping.PropertyName, Value);
			}

			for (const FPropertyEntry& Setting : Settings)
			{
				const FString PreviousFile = Diagnostics.GetFile();
				if (!Setting.SourceFile.IsEmpty()) { Diagnostics.SetFile(Setting.SourceFile); }
				ON_SCOPE_EXIT { Diagnostics.SetFile(PreviousFile); };
				if (IsGeneratorOnlySetting(Setting.Name))
				{
					continue;
				}

				const FSettingMapping* Mapping = Mappings.FindByPredicate([&Setting](const FSettingMapping& Candidate)
				{
					return Candidate.CanGenerate() && Setting.Name.Equals(Candidate.SourceName, ESearchCase::IgnoreCase);
				});

				if (Mapping == nullptr)
				{
					TArray<FString> Available;
					for (const FSettingMapping& Candidate : Mappings)
					{
						if (Candidate.CanGenerate()) { Available.Add(Candidate.SourceName); }
					}
					Diagnostics.Error(TEXT("DFX3020"), Setting.Location,
						FString::Printf(TEXT("Unknown %s setting '%s'. Available settings: %s"),
							ScopeLabel, *Setting.Name, *FString::Join(Available, TEXT(", "))));
					bOk = false;
					continue;
				}

				if (!Setting.Value.IsValid())
				{
					continue;
				}

				TSharedPtr<FJsonValue> Json;
				if (Mapping->Kind == ESettingKind::EffectType)
				{
					if (!ResolveEffectType(*Setting.Value, DefaultRoot, Diagnostics, Json))
					{
						bOk = false;
						continue;
					}
				}
				else if (Mapping->IsRecord())
				{
					FString RecordError;
					if (!SettingsRecords::Lower(*Mapping, *Setting.Value, Json, RecordError))
					{
						Diagnostics.Error(TEXT("DFX3020"), Setting.Location,
							FString::Printf(TEXT("Invalid %s setting %s. %s"), ScopeLabel, Mapping->SourceName, *RecordError));
						bOk = false;
						continue;
					}
				}
				else if (Setting.Value->Kind == EValueKind::Call && Setting.Value->Text.Equals(TEXT("box"), ESearchCase::IgnoreCase))
				{
					if (!BoxCallToJson(*Setting.Value, Setting.Name, Diagnostics, Json))
					{
						bOk = false;
						continue;
					}
				}
				else if (!ValueToJson(*Setting.Value, DefaultRoot, Setting.Name, Diagnostics, Json))
				{
					bOk = false;
					continue;
				}

				// Enum-shaped settings are written as friendly words; map them to the enumerator name
				// the JSON reader expects.
				if (Mapping->ValueAliases != nullptr && Json.IsValid() && Json->Type == EJson::String)
				{
					Json = MakeShared<FJsonValueString>(Mapping->ToNativeToken(Json->AsString()));
				}

				FString Reason;
				if (!Mapping->CheckExtensionValue(Json, Reason))
				{
					Diagnostics.Error(TEXT("DFX3020"), Setting.Location,
						FString::Printf(TEXT("Invalid %s setting %s. %s"), ScopeLabel, Mapping->SourceName, *Reason));
					bOk = false;
					continue;
				}
				if (Mapping->IsOverrides() && DeclaredProperties.Contains(Mapping->PropertyName))
				{
					Diagnostics.Error(TEXT("DFX3020"), Setting.Location,
						TEXT("Declare one ScalabilityOverrides array per Settings block."));
					bOk = false;
					continue;
				}
				if (Mapping->IsPlatform())
				{
					if (DeclaredProperties.Contains(TEXT("Platforms")) || DeclaredProperties.Contains(TEXT("Platforms.QualityLevelMask")))
					{
						Diagnostics.Error(TEXT("DFX3020"), Setting.Location,
							TEXT("Declare either PlatformSet or QualityLevelMask once per Settings block."));
						bOk = false;
						continue;
					}
					// A mask declaration owns one leaf. Never submit default profile or CVar
					// arrays with it, especially when updating an existing platform set.
					Properties->RemoveField(TEXT("Platforms"));
					OutImplicitResets.Remove(TEXT("Platforms"));
				}
				OutImplicitResets.Remove(Mapping->PropertyName);
				SetJsonFieldByPath(Properties, Mapping->PropertyName, Json);
				DeclaredProperties.Add(Mapping->PropertyName);
				if (Mapping->CompanionBool != nullptr)
				{
					Companions.AddUnique(Mapping->CompanionBool);
				}
			}

			// A declared box turns its override on, unless the source spells the override itself:
			// `UseFixedBounds = false;` keeps an authored box inert on purpose, and is what the
			// decompiler writes for an asset that holds a box with the flag off.
			for (const TCHAR* Companion : Companions)
			{
				if (!DeclaredProperties.Contains(Companion))
				{
					Properties->SetBoolField(Companion, true);
				}
			}

			OutJson = Properties->Values.Num() > 0 ? SerializeJsonObject(Properties) : FString();
			return bOk;
		}

		/**
		 * The property names a planned settings JSON will write, which is what the source declared.
		 *
		 * Review implicit resets separately. For legacy fields, top-level keys are the declaration. Reading them
		 * back is exact, where re-deriving them from the settings table would be a second copy of that
		 * table with nothing keeping the two in step. A nested path (`Platforms.QualityLevelMask`) is
		 * filed under its top-level property, which is also the name the fact carries -- the fact walk
		 * exports the property, not the path.
		 *
		 * Used by the build-safety gate: a fact whose value changed is drift only when the source does
		 * not name it, and this is how "named" is answered for anything the Settings blocks write.
		 */
		void CollectDeclaredProperties(const FString& PropertiesJson, const FString& Scope,
			FDeclaredFacts& Out, const TSet<FString>* ImplicitResets = nullptr)
		{
			if (PropertiesJson.IsEmpty())
			{
				return;
			}

			TSharedPtr<FJsonObject> Object;
			const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(PropertiesJson);
			if (!FJsonSerializer::Deserialize(Reader, Object) || !Object.IsValid())
			{
				return;
			}

			for (const TPair<FString, TSharedPtr<FJsonValue>>& Entry : Object->Values)
			{
				// Do not let seeding a new field with its default authorize replacing an old
				// package value. Only an explicit source declaration may suppress that loss.
				if (!ImplicitResets || !ImplicitResets->Contains(Entry.Key)) { Out.Add(Scope, Entry.Key); }
			}
		}

		/** Builds "ModuleName.InputName" for diagnostics. */
		FString DescribeInput(const FString& ModuleName, const FString& InputName)
		{
			return FString::Printf(TEXT("%s.%s"), *ModuleName, *InputName);
		}

		/** Suggests the closest schema input name when an author mistypes one. */
		FString SuggestInputName(const FModuleSchema& Schema, const FString& Written)
		{
			FString Best;
			int32 BestScore = MAX_int32;
			for (const FInputSchema& Input : Schema.Inputs)
			{
				const FString Candidate = ToInputIdentifier(Input.Name);
				if (Candidate.Equals(Written, ESearchCase::IgnoreCase))
				{
					return Candidate;
				}
				// Cheap proxy for edit distance: shared prefix length against total length. Good enough
				// to catch case slips and single-character typos without dragging in a real metric.
				int32 Shared = 0;
				while (Shared < Candidate.Len() && Shared < Written.Len()
					&& FChar::ToLower(Candidate[Shared]) == FChar::ToLower(Written[Shared]))
				{
					++Shared;
				}
				const int32 Score = Candidate.Len() + Written.Len() - 2 * Shared;
				if (Shared >= 3 && Score < BestScore)
				{
					BestScore = Score;
					Best = Candidate;
				}
			}
			return Best;
		}

		/** Everything a stack needs from outside itself to be planned. */
		struct FStackContext
		{
			FModuleLibrary* Modules = nullptr;
			FString DefaultRoot;
			/** Declared user parameters, so `= User.Foo` can be typed without loading the asset. */
			const TMap<FName, FNiagaraTypeDefinition>* UserVariableTypes = nullptr;
			/** Custom attributes already declared by an earlier assignment (L2 "first write declares"). */
			TMap<FName, FNiagaraTypeDefinition>* DeclaredAttributes = nullptr;
			/** The package this build is writing, so a reference into a *different* one can be caught. */
			FString SystemPackageName;
		};

		/**
		 * Finds a `refPath` in a data-interface blob that names a private subobject of another asset.
		 *
		 * The `:` is what distinguishes a subobject reference (`/Game/X.X:Emitter_0.Renderer_2`) from an
		 * ordinary asset reference (`/Game/X.X`). The first is legal only inside the package that owns
		 * it; written into a different package, SavePackage aborts the process. The second is fine and
		 * must keep working -- meshes, materials and textures are all referenced that way.
		 */
		bool FindForeignSubobjectReference(const FString& Json, const FString& OwnPackageName, FString& OutOffender)
		{
			int32 Cursor = 0;
			const FString Needle(TEXT("\"refPath\""));
			while (true)
			{
				const int32 Key = Json.Find(Needle, ESearchCase::IgnoreCase, ESearchDir::FromStart, Cursor);
				if (Key == INDEX_NONE)
				{
					return false;
				}

				int32 Open = Json.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, Key + Needle.Len());
				if (Open == INDEX_NONE)
				{
					return false;
				}
				++Open;
				const int32 Close = Json.Find(TEXT("\""), ESearchCase::CaseSensitive, ESearchDir::FromStart, Open);
				if (Close == INDEX_NONE)
				{
					return false;
				}

				const FString Path = Json.Mid(Open, Close - Open);
				int32 Colon = INDEX_NONE;
				if (Path.FindChar(TEXT(':'), Colon))
				{
					const FString Package = Path.Left(Path.Find(TEXT("."), ESearchCase::CaseSensitive) == INDEX_NONE
						? Path.Len()
						: Path.Find(TEXT("."), ESearchCase::CaseSensitive));
					if (!OwnPackageName.IsEmpty() && Package != OwnPackageName)
					{
						OutOffender = Path;
						return true;
					}
				}

				Cursor = Close + 1;
			}
		}

		/**
		 * Types an assignment's right-hand side.
		 *
		 * A linked reference carries no type of its own, so it has to be looked up: user parameters
		 * come from the Properties block, and attributes this file already assigned come from the
		 * running declaration map. Anything else is refused rather than guessed -- a wrong guess here
		 * produces an effect that compiles and misbehaves.
		 */
		bool ResolveAssignmentType(const FValue& Value, const FString& TargetName, const FStackContext& Context,
			FDiagnosticSink& Diagnostics, FNiagaraTypeDefinition& OutType)
		{
			if (Value.Kind == EValueKind::Name && FValueLowering::IsNamespacedName(Value.Text))
			{
				const FName SourceName(*Value.Text);

				if (Context.UserVariableTypes != nullptr)
				{
					if (const FNiagaraTypeDefinition* Found = Context.UserVariableTypes->Find(SourceName))
					{
						OutType = *Found;
						return true;
					}
				}
				if (Context.DeclaredAttributes != nullptr)
				{
					if (const FNiagaraTypeDefinition* Found = Context.DeclaredAttributes->Find(SourceName))
					{
						OutType = *Found;
						return true;
					}
				}

				Diagnostics.Error(TEXT("DFX4024"), Value.Location,
					FString::Printf(TEXT("Cannot type '%s = %s': the type of '%s' is not known here. Declare it in Properties, or assign a literal first so the type is explicit."),
						*TargetName, *Value.Text, *Value.Text));
				return false;
			}

			return FValueLowering::InferType(Value, TargetName, Diagnostics, OutType);
		}

		/**
		 * Checks a linked parameter against the input it drives.
		 *
		 * A link binds a parameter straight to an input -- there is no conversion step, so the two
		 * types must actually match. Only links whose source type DreamFX already knows (a declared
		 * user parameter, or an attribute this file assigned) can be checked; engine attributes like
		 * Particles.Velocity are taken on trust and Niagara's own compile catches those.
		 */
		bool ValidateLinkedType(const FInputValue& Value, const FNiagaraTypeDefinition& TargetType,
			const FStackContext& Context, const FString& DisplayName, const FSourceLocation& Location,
			FDiagnosticSink& Diagnostics)
		{
			if (Value.Mode != EInputValueMode::Linked)
			{
				return true;
			}

			const FName SourceName = Value.LinkedVariable.GetName();
			const FNiagaraTypeDefinition* SourceType = nullptr;
			if (Context.UserVariableTypes != nullptr)
			{
				SourceType = Context.UserVariableTypes->Find(SourceName);
			}
			if (SourceType == nullptr && Context.DeclaredAttributes != nullptr)
			{
				SourceType = Context.DeclaredAttributes->Find(SourceName);
			}
			if (SourceType == nullptr || *SourceType == TargetType)
			{
				return true;
			}

			// This was briefly a warning for same-layout types, on the theory that Niagara links by
			// reinterpreting bytes and a Vector4f fed into a LinearColor input therefore builds. It
			// does not: the translator rejects it with "变量 Pillar001.ccC 之前已被定义，但其类型不同！
			// Vector 4 != 线性颜色", and the only thing the downgrade achieved was moving the failure
			// from a diagnostic that names the source line to a Niagara compile error that does not.
			// Same-size is not same-type here, so it stays an error (plan-v5 item C).
			Diagnostics.Error(TEXT("DFX4027"), Location,
				FString::Printf(TEXT("'%s' is %s, but '%s' is %s. Linking binds a parameter directly -- there is no conversion. Declare '%s' as %s, or drive the input another way."),
					*SourceName.ToString(), *FValueLowering::DescribeType(*SourceType),
					*DisplayName, *FValueLowering::DescribeType(TargetType),
					*SourceName.ToString(), *FValueLowering::DescribeType(TargetType)));
			return false;
		}

		/**
		 * The input a written identifier means, when more than one input answers to it.
		 *
		 * plan-v5 R2. Niagara names an inline edit condition after the input it gates -- `ScaleRGB`
		 * the checkbox next to `Scale RGB` the value -- and the DSL's space-insensitive matching makes
		 * those one name. Taking the first match wrote a colour into the checkbox and failed with the
		 * engine's own "值必须是NiagaraBool".
		 *
		 * The value decides. A boolean literal means the checkbox; anything else means the value. The
		 * test is the real lowering, run into a scratch sink, so it stays right for whatever pair of
		 * types collides next; values with no lowering of their own -- a dynamic input chain, an hlsl
		 * block -- fall back to "not the bool", which is what those can never be.
		 */
		const FInputSchema* ResolveInput(const FModuleSchema& Schema, const FNamedArgument& Argument)
		{
			TArray<const FInputSchema*> Candidates;
			Schema.FindInputsByIdentifier(Argument.Name, Candidates);

			if (Candidates.Num() <= 1 || !Argument.Value.IsValid())
			{
				return Candidates.Num() > 0 ? Candidates[0] : nullptr;
			}

			for (const FInputSchema* Candidate : Candidates)
			{
				FDiagnosticSink Scratch;
				FInputValue Lowered;
				if (FValueLowering::Lower(*Argument.Value, Candidate->Type, Argument.Name, Scratch, Lowered))
				{
					return Candidate;
				}
			}

			for (const FInputSchema* Candidate : Candidates)
			{
				if (Candidate->Type != FNiagaraTypeDefinition::GetBoolDef())
				{
					return Candidate;
				}
			}

			return Candidates[0];
		}

		/**
		 * Resolves one value into the flat list of writes it needs, recursing through dynamic input
		 * chains. Nothing is written here -- this is still the plan phase.
		 */
		bool PlanInputValue(const FValue& Value, const FNiagaraTypeDefinition& TargetType,
			const TArray<FName>& Path, const FString& DisplayName, const FStackContext& Context,
			FDiagnosticSink& Diagnostics, TArray<FPlannedInput>& OutInputs, FDependencySet& OutDependencies)
		{
			auto Emit = [&OutInputs, &Path, &Value](FInputValue&& InputValue)
			{
				FPlannedInput Planned;
				Planned.Path = Path;
				Planned.Value = MoveTemp(InputValue);
				Planned.Location = Value.Location;
				OutInputs.Add(MoveTemp(Planned));
			};

			if (Value.Kind == EValueKind::Hlsl)
			{
				FString Hlsl;
				if (!FExpressions::PrepareRawBlock(Value, DisplayName, Diagnostics, Hlsl))
				{
					return false;
				}
				Emit(FInputValue::MakeHlsl(Hlsl));
				return true;
			}

			if (Value.Kind == EValueKind::Curve)
			{
				FString Json;
				if (!FExpressions::RenderCurve(Value, TargetType, DisplayName, Diagnostics, Json))
				{
					return false;
				}
				Emit(FInputValue::MakeDataInterface(TargetType.GetClass(), Json));
				return true;
			}

			// plan-v5 R4 step 3, the read side of the decompiler's verbatim data interface blob. A
			// data-interface input given a quoted JSON object is configured with it; the same input
			// given a quoted anything-else still falls through to the normal lowering, where a string
			// on a non-asset input is the DFX4001 it has always been.
			if (Value.Kind == EValueKind::String && TargetType.IsDataInterface()
				&& Value.Text.StartsWith(TEXT("{")))
			{
				TSharedPtr<FJsonObject> Parsed;
				const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Value.Text);
				if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
				{
					// plan-v5 R3's acceptance guard, in the one channel that can still carry such a
					// reference. A `refPath` naming a *subobject* (the `:` is what makes it one) of some
					// other asset cannot legally live in this system: SavePackage rejects a reference to
					// another package's private object with `appError`, which kills the process instead
					// of reporting anything. The decompiler no longer writes these, but a hand-written
					// or older file still can, and a crash is not an acceptable way to find out.
					FString Offender;
					if (FindForeignSubobjectReference(Value.Text, Context.SystemPackageName, Offender))
					{
						Diagnostics.Error(TEXT("DFX3010"), Value.Location,
							FString::Printf(TEXT("Input '%s' configures a data interface with a reference to '%s', which is a private subobject of another asset. Saving a system that holds one aborts the editor rather than failing, so DreamFX refuses it here. Reference an asset, not a subobject inside one."),
								*DisplayName, *Offender));
						return false;
					}

					Emit(FInputValue::MakeDataInterface(TargetType.GetClass(), Value.Text));
					return true;
				}
			}

			// L6: arithmetic and builtin calls collapse into one HLSL expression rather than growing an
			// operator-node backend.
			if (Value.Kind == EValueKind::Call && Value.Text == TEXT("int") && Value.Arguments.IsEmpty()
				&& Value.Elements.Num() == 1 && Value.Elements[0].IsValid() && Value.Elements[0]->Kind == EValueKind::Number)
			{
				FInputValue Literal;
				if (!FValueLowering::Lower(Value, TargetType, DisplayName, Diagnostics, Literal)) { return false; }
				Emit(MoveTemp(Literal));
				return true;
			}
			if (FExpressions::RequiresHlslLowering(Value))
			{
				FString Hlsl;
				if (!FExpressions::Render(Value, TargetType, DisplayName, Diagnostics, Hlsl))
				{
					return false;
				}
				Emit(FInputValue::MakeHlsl(Hlsl));
				return true;
			}

			if (Value.Kind == EValueKind::Call)
			{
				FString Error;
				UNiagaraScript* DynamicInput = Context.Modules->FindDynamicInput(Value.Text, Error);
				if (DynamicInput == nullptr)
				{
					Diagnostics.Error(TEXT("DFX3006"), Value.Location,
						FString::Printf(TEXT("'%s' is neither an allowed inline function (%s) nor a dynamic input: %s"),
							*Value.Text, *FExpressions::ListBuiltins(), *Error));
					return false;
				}

				// R1b, the dynamic input half. `MakeFloatFromLinearColor@1.0` and the same call with
				// no pin are different scripts as far as their inputs are concerned: the revision
				// moved `Channel` from one enum asset to another, so `Channel = R` is valid on one and
				// meaningless on the other.
				FGuid PinnedVersion;
				if (!Value.VersionPin.IsEmpty())
				{
					const TArray<FScriptVersion> Available = FNiagaraAdapter::GetAvailableScriptVersions(DynamicInput);
					const FScriptVersion* Match = Available.FindByPredicate(
						[&Value](const FScriptVersion& Candidate) { return Candidate.ToLabel() == Value.VersionPin; });

					if (Match == nullptr)
					{
						TArray<FString> Labels;
						for (const FScriptVersion& Candidate : Available)
						{
							Labels.AddUnique(Candidate.ToLabel());
						}
						Diagnostics.Error(TEXT("DFX3009"), Value.Location,
							FString::Printf(TEXT("Dynamic input '%s' is pinned to version %s, which its asset does not offer. Available version(s): %s."),
								*Value.Text, *Value.VersionPin,
								Labels.Num() > 0 ? *FString::Join(Labels, TEXT(", ")) : TEXT("(this asset does not use versioning)")));
						return false;
					}
					PinnedVersion = Match->Guid;
				}
				OutDependencies.Add(DynamicInput, PinnedVersion);

				// The *stack* schema, not the asset one: a static switch on the dynamic input exists
				// only on a live chain, and planning against the asset schema is what made
				// `Absolute = true` a "no input named" error (plan-v3 E4-1). TargetType is what the
				// probe plugs the dynamic input into.
				const FModuleSchema* Schema = Context.Modules->GetDynamicInputStackSchema(
					DynamicInput, TargetType, PinnedVersion, Error);
				if (Schema == nullptr)
				{
					Diagnostics.Error(TEXT("DFX3007"), Value.Location,
						FString::Printf(TEXT("Could not read the input schema of dynamic input '%s': %s"),
							*Value.Text, *Error));
					return false;
				}

				if (Value.Elements.Num() > 0)
				{
					Diagnostics.Error(TEXT("DFX2008"), Value.Elements[0]->Location,
						FString::Printf(TEXT("Dynamic input '%s' was given a positional argument. Its inputs must be written as 'Name = Value'."),
							*Value.Text));
					return false;
				}

				// The chain node itself is written before its children, because addressing a child
				// means addressing *through* the node that owns it.
				{
					FPlannedInput Planned;
					Planned.Path = Path;
					Planned.Value = FInputValue::MakeDynamicInput(DynamicInput);
					Planned.DynamicInputVersion = PinnedVersion;
					Planned.Location = Value.Location;
					OutInputs.Add(MoveTemp(Planned));
				}

				bool bOk = true;
				TSet<FName> Seen;

				// Static switches first, source order preserved within each group.
				//
				// Not a style choice: a switch reshapes which of its siblings are part of the graph at
				// all, and SetStackInputData refuses a write to an input the current switch state hides
				// ("该输入被静态开关/条件逻辑隐藏"). Writing `EvaluationType` before the `RandomnessMode`
				// that reveals it fails on a chain that was perfectly valid when it was exported.
				// Ordering here rather than in the decompiler means a hand-written file is under no
				// obligation to know this (plan-v3 E4-1).
				auto PlanArguments = [&](bool bStaticSwitchPass)
				{
					for (const FNamedArgument& Argument : Value.Arguments)
					{
						const FInputSchema* InputSchema = ResolveInput(*Schema, Argument);
						if (InputSchema == nullptr)
						{
							if (bStaticSwitchPass)
							{
								continue; // reported once, on the second pass
							}
							TArray<FString> Available;
							for (const FInputSchema& Candidate : Schema->Inputs)
							{
								Available.Add(ToInputIdentifier(Candidate.Name));
							}
							Diagnostics.Error(TEXT("DFX3008"), Argument.Location,
								FString::Printf(TEXT("Dynamic input '%s' has no input named '%s'. Available inputs: %s"),
									*Value.Text, *Argument.Name,
									Available.Num() > 0 ? *FString::Join(Available, TEXT(", ")) : TEXT("(none)")));
							bOk = false;
							continue;
						}

						if (InputSchema->bIsStaticSwitch != bStaticSwitchPass)
						{
							continue;
						}

						if (Seen.Contains(InputSchema->Name))
						{
							Diagnostics.Error(TEXT("DFX4010"), Argument.Location,
								FString::Printf(TEXT("Input '%s' is set more than once on dynamic input '%s'."),
									*Argument.Name, *Value.Text));
							bOk = false;
							continue;
						}
						Seen.Add(InputSchema->Name);

						TArray<FName> ChildPath = Path;
						ChildPath.Add(InputSchema->Name);

						const int32 FirstPlanned = OutInputs.Num();

						if (!Argument.Value.IsValid()
							|| !PlanInputValue(*Argument.Value, InputSchema->Type, ChildPath,
								FString::Printf(TEXT("%s.%s"), *Value.Text, *Argument.Name),
								Context, Diagnostics, OutInputs, OutDependencies))
						{
							bOk = false;
						}

						MarkStaticSwitch(OutInputs, FirstPlanned, InputSchema->bIsStaticSwitch, InputSchema->Name, InputSchema->Type);
					}
				};

				PlanArguments(/*bStaticSwitchPass=*/true);
				PlanArguments(/*bStaticSwitchPass=*/false);
				return bOk;
			}

			FInputValue Lowered;
			if (!FValueLowering::Lower(Value, TargetType, DisplayName, Diagnostics, Lowered))
			{
				return false;
			}
			if (!ValidateLinkedType(Lowered, TargetType, Context, DisplayName, Value.Location, Diagnostics))
			{
				return false;
			}
			Emit(MoveTemp(Lowered));
			return true;
		}

		bool PlanStack(const FStack& Stack, const FStackContext& Context,
			FDiagnosticSink& Diagnostics, FPlannedStack& OutStack, FDependencySet& OutDependencies)
		{
			FModuleLibrary& Modules = *Context.Modules;
			const FString& DefaultRoot = Context.DefaultRoot;

			// A merged emitter's stacks can come from a different file than the document being built,
			// and a line number reported against the wrong path is worse than no line number.
			const FString PreviousFile = Diagnostics.GetFile();
			if (!Stack.SourceFile.IsEmpty() && Stack.SourceFile != PreviousFile)
			{
				Diagnostics.SetFile(Stack.SourceFile);
			}
			ON_SCOPE_EXIT { Diagnostics.SetFile(PreviousFile); };
			OutStack.Kind = Stack.Kind;
			OutStack.Location = Stack.Location;
			OutStack.ScriptName = FNiagaraAdapter::ScriptNameForStack(Stack.Kind);

			if (OutStack.ScriptName == NAME_None)
			{
				Diagnostics.Error(TEXT("DFX5001"), Stack.Location,
					FString::Printf(TEXT("Stack '%s' has no Niagara script usage mapping."), LexStackKind(Stack.Kind)));
				return false;
			}

			bool bOk = true;

			for (const FStatement& Statement : Stack.Statements)
			{
				if (Statement.Kind == EStatementKind::Assignment)
				{
					// L2: consecutive assignments fold into one Set Parameters module, and any module
					// call between them starts a new group. Appending to the trailing planned module
					// when it is already a Set Parameters module is exactly that rule.
					const FName TargetName(*Statement.Name);

					if (!FValueLowering::IsNamespacedName(Statement.Name))
					{
						Diagnostics.Error(TEXT("DFX4025"), Statement.Location,
							FString::Printf(TEXT("'%s' is not a valid assignment target. Parameter names are namespace-qualified, e.g. Particles.MyValue or Emitter.MyCounter."),
								*Statement.Name));
						bOk = false;
						continue;
					}

					if (!Statement.Value.IsValid())
					{
						Diagnostics.Error(TEXT("DFX4005"), Statement.Location,
							FString::Printf(TEXT("'%s' has no value."), *Statement.Name));
						bOk = false;
						continue;
					}

					FNiagaraTypeDefinition TargetType;
					if (!Statement.TypeName.IsEmpty())
					{
						// An explicit type wins over both the running declaration map and inference:
						// writing it is the author saying what this attribute is.
						FParameterDecl AsDeclaration;
						AsDeclaration.TypeName = Statement.TypeName;
						AsDeclaration.InnerTypeName = Statement.InnerTypeName;
						AsDeclaration.Name = Statement.Name;
						AsDeclaration.Location = Statement.Location;

						bool bIsDataInterface = false;
						if (!FValueLowering::ResolveDeclaredType(AsDeclaration, Diagnostics, TargetType, bIsDataInterface))
						{
							bOk = false;
							continue;
						}
					}
					else if (const FNiagaraTypeDefinition* Existing = Context.DeclaredAttributes
						? Context.DeclaredAttributes->Find(TargetName) : nullptr)
					{
						TargetType = *Existing;
					}
					else if (!ResolveAssignmentType(*Statement.Value, Statement.Name, Context, Diagnostics, TargetType))
					{
						bOk = false;
						continue;
					}

					FPlannedSetParameter Parameter;
					Parameter.Name = TargetName;
					Parameter.Type = TargetType;
					Parameter.Location = Statement.Location;

					// Planned as writes addressed from the Set Parameters module: the entry itself at
					// [Name], and anything a dynamic input chain hangs below it at deeper paths.
					TArray<FPlannedInput> Writes;
					if (!PlanInputValue(*Statement.Value, TargetType, { TargetName }, Statement.Name,
						Context, Diagnostics, Writes, OutDependencies))
					{
						bOk = false;
						continue;
					}

					// The first write is the entry's own value; it may be able to ride along on the
					// module create call. Everything deeper always has to be written afterwards.
					if (Writes.Num() > 0)
					{
						Parameter.Value = Writes[0].Value;
						Parameter.DynamicInputVersion = Writes[0].DynamicInputVersion;
						for (int32 Index = 1; Index < Writes.Num(); ++Index)
						{
							Parameter.NestedInputs.Add(Writes[Index]);
						}
					}

					if (Context.DeclaredAttributes != nullptr)
					{
						// First write declares. A later write with a different inferred type is caught
						// because the declared type wins and the value is checked against it.
						Context.DeclaredAttributes->FindOrAdd(TargetName) = TargetType;
					}

					// Folding stops at a read-after-write. Every entry of a Set Parameters module takes
					// its value from the parameter map as it was on entry, so two assignments merged
					// into one module cannot see each other:
					//
					//     Particles.PPP        = Add_Vector(A = Particles.MyMeshPos, ...);
					//     Particles.MyMeshPos  = Particles.PPP;
					//
					// Folded, the second reads a PPP the first has not published yet, and Niagara
					// refuses it -- "变量 Particles.PPP 在设置之前被读取", on four of the content-pack
					// assets. The original assets have two modules here, because the editor makes a new
					// one each time; only DreamFX merges them, so only DreamFX has to know when not to.
					auto ReadsAlreadyWritten = [](const FPlannedSetParameter& Candidate, const TSet<FName>& Written)
					{
						auto LinksIntoWritten = [&Written](const FInputValue& Value)
						{
							return Value.Mode == EInputValueMode::Linked
								&& Written.Contains(Value.LinkedVariable.GetName());
						};

						if (LinksIntoWritten(Candidate.Value))
						{
							return true;
						}
						// A dynamic input's arguments are where most of these hide: the read is an
						// argument of the expression, not the assignment's own value.
						for (const FPlannedInput& Nested : Candidate.NestedInputs)
						{
							if (LinksIntoWritten(Nested.Value))
							{
								return true;
							}
						}
						return false;
					};

					bool bCanFold = OutStack.Modules.Num() > 0 && OutStack.Modules.Last().bIsSetParameters
						&& OutStack.Modules.Last().bDisabled == Statement.bDisabled;
					if (bCanFold)
					{
						TSet<FName> WrittenSoFar;
						for (const FPlannedSetParameter& Existing : OutStack.Modules.Last().Parameters)
						{
							WrittenSoFar.Add(Existing.Name);
						}
						bCanFold = !ReadsAlreadyWritten(Parameter, WrittenSoFar);
					}

					if (bCanFold)
					{
						OutStack.Modules.Last().Parameters.Add(MoveTemp(Parameter));
					}
					else
					{
						FPlannedModule SetParameters;
						SetParameters.bIsSetParameters = true;
						SetParameters.bDisabled = Statement.bDisabled;
						SetParameters.SourceName = TEXT("Set Parameters");
						SetParameters.Location = Statement.Location;
						SetParameters.Parameters.Add(MoveTemp(Parameter));
						OutStack.Modules.Add(MoveTemp(SetParameters));
					}
					continue;
				}

				FString Error;
				UNiagaraScript* ModuleAsset = Modules.FindModule(Statement.Name, Error);
				if (ModuleAsset == nullptr)
				{
					Diagnostics.Error(TEXT("DFX3001"), Statement.Location, Error);
					bOk = false;
					continue;
				}

				// R7's `@version` pin, which as of R1b selects rather than merely checks. Resolved
				// before anything is read, because the version decides what the module's inputs even
				// are -- see the long note at the FPlannedModule assignment below.
				FGuid PinnedVersion;
				if (!Statement.VersionPin.IsEmpty())
				{
					const TArray<FScriptVersion> Available = FNiagaraAdapter::GetAvailableScriptVersions(ModuleAsset);

					const FScriptVersion* Match = Available.FindByPredicate(
						[&Statement](const FScriptVersion& Candidate) { return Candidate.ToLabel() == Statement.VersionPin; });

					if (Match == nullptr)
					{
						TArray<FString> Labels;
						for (const FScriptVersion& Candidate : Available)
						{
							Labels.AddUnique(Candidate.ToLabel());
						}
						Diagnostics.Error(TEXT("DFX3009"), Statement.Location,
							FString::Printf(TEXT("'%s' is pinned to version %s, which its module asset does not offer. Available version(s): %s. Drop the '@%s' to build against the exposed version."),
								*Statement.Name, *Statement.VersionPin,
								Labels.Num() > 0 ? *FString::Join(Labels, TEXT(", ")) : TEXT("(this asset does not use versioning)"),
								*Statement.VersionPin));
						bOk = false;
						continue;
					}

					PinnedVersion = Match->Guid;
				}

				// Stack-aware, not asset-level: inline edit conditions and static switches only exist on
				// a live module, and both are things authors write every day.
				const FModuleSchema* Schema = Modules.GetStackSchema(ModuleAsset, Stack.Kind,
					TArrayView<const TPair<FName, FInputValue>>(), PinnedVersion, Error);
				if (Schema == nullptr)
				{
					Diagnostics.Error(TEXT("DFX3002"), Statement.Location,
						FString::Printf(TEXT("Could not read the input schema of module '%s': %s"), *Statement.Name, *Error));
					bOk = false;
					continue;
				}

				// plan-v5 R1. A module's input list is a function of its static switches, so the schema
				// above -- read from a module whose switches sit at their defaults -- is only the
				// signature of the *unconfigured* module. `SpriteSizeMode = Uniform` is what makes
				// `UniformSpriteSize` exist at all, and checking that argument against the default
				// configuration rejected it as a typo.
				//
				// So the switches this call sets are collected first and the schema re-read with them
				// applied. A fixed point rather than one pass, because a switch can be revealed by
				// another switch: each round can only see the switches the previous round's
				// configuration exposed. Four rounds is far past anything in the engine's own modules,
				// where the deepest nesting is two.
				TArray<TPair<FName, FInputValue>> SwitchValues;
				bool bSchemaFailed = false;
				for (int32 Round = 0; Round < 4; ++Round)
				{
					TArray<TPair<FName, FInputValue>> Found;
					for (const FNamedArgument& Argument : Statement.Arguments)
					{
						const FInputSchema* InputSchema = ResolveInput(*Schema, Argument);
						if (InputSchema == nullptr || !InputSchema->bIsStaticSwitch || !Argument.Value.IsValid())
						{
							continue;
						}

						// Lowered into a scratch sink: a switch whose value does not type-check is not
						// reported here but by the real pass below, which knows the display name and
						// would otherwise say it twice.
						FDiagnosticSink Scratch;
						FInputValue Lowered;
						if (FValueLowering::Lower(*Argument.Value, InputSchema->Type,
							DescribeInput(Statement.Name, Argument.Name), Scratch, Lowered))
						{
							Found.Emplace(InputSchema->Name, MoveTemp(Lowered));
						}
					}

					if (Found.Num() == SwitchValues.Num())
					{
						break; // nothing new became visible; this is the configuration the source describes
					}

					SwitchValues = MoveTemp(Found);

					const FModuleSchema* Configured = Modules.GetStackSchema(ModuleAsset, Stack.Kind,
						SwitchValues, PinnedVersion, Error);
					if (Configured == nullptr)
					{
						Diagnostics.Error(TEXT("DFX3002"), Statement.Location,
							FString::Printf(TEXT("Could not read the input schema of module '%s' with its static switches applied: %s"),
								*Statement.Name, *Error));
						bSchemaFailed = true;
						break;
					}
					Schema = Configured;
				}

				// Checking the rest of the arguments against a schema that is known to describe the
				// wrong configuration would bury the real failure under a list of invented typos.
				if (bSchemaFailed)
				{
					bOk = false;
					continue;
				}

				// plan-v2 W3 concluded a `@version` pin could never do more than record, because the
				// external edit API has no version surface: AddModule takes a bare asset pointer and
				// hardcodes the newest version. That is still true of the external API -- what changed
				// is that the node it creates does have one, and rebinding it afterwards is a
				// supported, exported operation (see the R1b block in the adapter header). A pinned
				// module is added, moved to the pinned version, and only then written.
				//
				// Without this, a rebuild of any real content is a rebuild against different modules:
				// the four content packs sit on module versions two and three revisions behind the
				// engine's current assets, whose inputs have since been renamed and retyped.
				FPlannedModule Planned;
				Planned.SourceName = Statement.Name;
				Planned.Asset = ModuleAsset;
				Planned.Location = Statement.Location;
				Planned.bDisabled = Statement.bDisabled;
				Planned.InstanceName = Statement.InstanceName;
				Planned.VersionGuid = PinnedVersion;
				OutDependencies.Add(ModuleAsset, PinnedVersion);

				TSet<FName> Seen;

				// Static switches first, source order preserved within each group -- the same rule the
				// dynamic input chains above already follow, and for the same reason: a switch decides
				// which of its siblings are part of the graph at all, and SetStackInputData refuses a
				// write to an input the current switch state hides. Before R1 the module path wrote in
				// source order, so an export whose switch happened to come after the input it reveals
				// failed at write time even once the type check passed.
				auto PlanArguments = [&](bool bStaticSwitchPass)
				{
					for (const FNamedArgument& Argument : Statement.Arguments)
					{
						const FInputSchema* InputSchema = ResolveInput(*Schema, Argument);
						if (InputSchema == nullptr)
						{
							if (bStaticSwitchPass)
							{
								continue; // reported once, on the second pass
							}

							// This is the Phase 1 acceptance case: a mistyped input name must point at
							// the exact line and column of the argument, not at the module or the file.
							const FString Suggestion = SuggestInputName(*Schema, Argument.Name);
							TArray<FString> Available;
							for (const FInputSchema& Candidate : Schema->Inputs)
							{
								Available.Add(ToInputIdentifier(Candidate.Name));
							}
							Diagnostics.Error(TEXT("DFX3003"), Argument.Location,
								FString::Printf(TEXT("Module '%s' has no input named '%s'.%s Available inputs: %s"),
									*Statement.Name, *Argument.Name,
									Suggestion.IsEmpty() ? TEXT("") : *FString::Printf(TEXT(" Did you mean '%s'?"), *Suggestion),
									Available.Num() > 0 ? *FString::Join(Available, TEXT(", ")) : TEXT("(none)")));
							bOk = false;
							continue;
						}

						if (InputSchema->bIsStaticSwitch != bStaticSwitchPass)
						{
							continue;
						}

						// Keyed on the resolved Niagara name, not the written identifier, so that
						// `LoopDuration` and `Loop Duration` are recognised as the same input.
						if (Seen.Contains(InputSchema->Name))
						{
							Diagnostics.Error(TEXT("DFX4010"), Argument.Location,
								FString::Printf(TEXT("Input '%s' is set more than once on module '%s'."),
									*Argument.Name, *Statement.Name));
							bOk = false;
							continue;
						}
						Seen.Add(InputSchema->Name);

						if (!Argument.Value.IsValid())
						{
							Diagnostics.Error(TEXT("DFX4005"), Argument.Location,
								FString::Printf(TEXT("Input '%s' has no value."), *Argument.Name));
							bOk = false;
							continue;
						}

						const int32 FirstPlanned = Planned.Inputs.Num();

						if (!PlanInputValue(*Argument.Value, InputSchema->Type, { InputSchema->Name },
							DescribeInput(Statement.Name, Argument.Name), Context, Diagnostics,
							Planned.Inputs, OutDependencies))
						{
							bOk = false;
						}

						MarkStaticSwitch(Planned.Inputs, FirstPlanned, InputSchema->bIsStaticSwitch, InputSchema->Name, InputSchema->Type);
					}
				};

				PlanArguments(/*bStaticSwitchPass=*/true);
				PlanArguments(/*bStaticSwitchPass=*/false);

				OutStack.Modules.Add(MoveTemp(Planned));
			}

			return bOk;
		}

		bool PlanRenderer(const FRenderer& Renderer, const FString& DefaultRoot,
			FDiagnosticSink& Diagnostics, FPlannedRenderer& OutRenderer)
		{
			OutRenderer.Location = Renderer.Location;
			OutRenderer.Class = FNiagaraAdapter::FindRendererClass(Renderer.TypeName);
			if (OutRenderer.Class == nullptr)
			{
				Diagnostics.Error(TEXT("DFX3004"), Renderer.Location,
					FString::Printf(TEXT("Unknown renderer type '%s'. Expected one of SpriteRenderer, MeshRenderer, RibbonRenderer, LightRenderer, DecalRenderer, ComponentRenderer, VolumeRenderer, or any UNiagaraRendererProperties subclass."),
						*Renderer.TypeName));
				return false;
			}

			bool bOk = true;

			const bool bMeshRenderer = OutRenderer.Class->IsChildOf(UNiagaraMeshRendererProperties::StaticClass());

			for (const FRendererBinding& Binding : Renderer.Bindings)
			{
				// A dot, not a namespace from the known set. Niagara aliases an emitter's own
				// parameters under the emitter's name -- `Grid3D_Gas_CONTROLS_Emitter001.Velocity` is
				// how a renderer on that emitter names its Velocity -- and an emitter name is content,
				// so no fixed list can ever contain it. Demanding a known namespace rejected 44
				// bindings Niagara had written itself. What the check is for is the unqualified
				// `Bind SpriteSize -> SpriteSize`, and requiring a dot still catches that.
				int32 DotIndex = INDEX_NONE;
				if (!Binding.Target.FindChar(TEXT('.'), DotIndex) || DotIndex == 0)
				{
					Diagnostics.Error(TEXT("DFX4026"), Binding.Location,
						FString::Printf(TEXT("'Bind %s -> %s': the target must be a qualified parameter -- either a namespace such as Particles.SpriteSize, or an emitter's own alias such as MyEmitter.Velocity."),
							*Binding.PropertyName, *Binding.Target));
					bOk = false;
					continue;
				}

				FPlannedBinding Planned;
				Planned.PropertyName = Binding.PropertyName;
				Planned.Target = FName(*Binding.Target);
				Planned.Location = Binding.Location;
				OutRenderer.Bindings.Add(MoveTemp(Planned));
			}

			if (Renderer.MaterialParameters.Num() > 0)
			{
				Diagnostics.Error(TEXT("DFX5093"), Renderer.MaterialParameters[0].Location,
					TEXT("'MaterialParam' is reserved syntax and is not implemented in v1 (plan section 7)."));
				bOk = false;
			}

			TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
			for (const FPropertyEntry& Property : Renderer.Properties)
			{
				if (!Property.Value.IsValid())
				{
					continue;
				}
				if (bMeshRenderer && Property.Name.Equals(TEXT("Material"), ESearchCase::IgnoreCase))
				{
					Diagnostics.Error(TEXT("DFX3049"), Property.Location,
						TEXT("MeshRenderer has no Material property. Set OverrideMaterials = [\"/path/to/material\"]; and bOverrideMaterials = true; to override its mesh materials."));
					bOk = false;
					continue;
				}
				TSharedPtr<FJsonValue> Json;
				if (!ValueToJson(*Property.Value, DefaultRoot, Property.Name, Diagnostics, Json))
				{
					bOk = false;
					continue;
				}

				// plan-v3 E4-3. `Meshes = ["/Engine/BasicShapes/Cube"]` is an array of paths in source
				// and an array of element structs in the asset. Which field inside the element takes
				// the reference is read off the class, so this stays right for renderers that do not
				// exist yet.
				if (Json.IsValid() && Json->Type == EJson::Array)
				{
					FString ReferenceField;
					FString ElementDefaultsJson;
					TArray<FString> ReferenceErrors;
					if (FNiagaraAdapter::GetArrayElementReferenceField(
						OutRenderer.Class, Property.Name, ReferenceField, ElementDefaultsJson, ReferenceErrors))
					{
						TArray<TSharedPtr<FJsonValue>> Wrapped;
						bool bAllStrings = true;
						for (const TSharedPtr<FJsonValue>& Element : Json->AsArray())
						{
							if (!Element.IsValid() || Element->Type != EJson::String)
							{
								bAllStrings = false;
								break;
							}
							const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
							Object->SetField(ReferenceField, Element);
							Wrapped.Add(MakeShared<FJsonValueObject>(Object));
						}
						if (bAllStrings && Wrapped.Num() > 0)
						{
							Json = MakeShared<FJsonValueArray>(Wrapped);
						}
					}
				}

				// An asset path that names no package converts to a null reference without complaint: a mesh
				// renderer whose `Meshes` entry was not generated yet builds "successfully" and renders nothing,
				// and once the asset appears an incremental build sees an unchanged source and does nothing.
				// Every asset path a renderer property carries has to name a package that exists now.
				if (Json.IsValid())
				{
					TArray<FString> Missing;
					TFunction<void(const TSharedPtr<FJsonValue>&)> Visit = [&Missing, &Visit](const TSharedPtr<FJsonValue>& Value)
					{
						if (!Value.IsValid())
						{
							return;
						}
						if (Value->Type == EJson::String)
						{
							const FString Path = Value->AsString();
							if (!Path.StartsWith(TEXT("/")) || Path.StartsWith(TEXT("/Script/")))
							{
								return;
							}
							FString PackageName = Path;
							int32 Dot = INDEX_NONE;
							if (PackageName.FindChar(TEXT('.'), Dot))
							{
								PackageName.LeftInline(Dot);
							}
							if (FPackageName::IsValidLongPackageName(PackageName)
								&& FindPackage(nullptr, *PackageName) == nullptr
								&& !FPackageName::DoesPackageExist(PackageName))
							{
								Missing.AddUnique(Path);
							}
						}
						else if (Value->Type == EJson::Array)
						{
							for (const TSharedPtr<FJsonValue>& Element : Value->AsArray())
							{
								Visit(Element);
							}
						}
						else if (Value->Type == EJson::Object)
						{
							for (const TPair<FString, TSharedPtr<FJsonValue>>& Field : Value->AsObject()->Values)
							{
								Visit(Field.Value);
							}
						}
					};
					Visit(Json);
					for (const FString& Path : Missing)
					{
						Diagnostics.Error(TEXT("DFX5109"), Property.Location, FString::Printf(
							TEXT("'%s' references '%s', which does not exist. Create the asset before building (a renderer built against a missing asset renders nothing), or fix the path."),
							*Property.Name, *Path));
						bOk = false;
					}
				}

				// These controls refer to reflected FNames, so alternate casing must share the
				// same final value when diagnosing the material override switch below.
				const FString JsonName = bMeshRenderer && Property.Name.Equals(TEXT("bOverrideMaterials"), ESearchCase::IgnoreCase)
					? TEXT("bOverrideMaterials")
					: bMeshRenderer && Property.Name.Equals(TEXT("OverrideMaterials"), ESearchCase::IgnoreCase)
						? TEXT("OverrideMaterials") : Property.Name;
				Properties->SetField(JsonName, Json);
			}

			if (bMeshRenderer)
			{
				const TArray<TSharedPtr<FJsonValue>>* Overrides = nullptr;
				bool bOverridesEnabled = CastChecked<UNiagaraMeshRendererProperties>(OutRenderer.Class->GetDefaultObject())->bOverrideMaterials != 0;
				Properties->TryGetBoolField(TEXT("bOverrideMaterials"), bOverridesEnabled);
				if (Properties->TryGetArrayField(TEXT("OverrideMaterials"), Overrides)
					&& Overrides != nullptr && !Overrides->IsEmpty() && !bOverridesEnabled)
				{
					Diagnostics.Warning(TEXT("DFX7105"), Renderer.Location,
						TEXT("MeshRenderer OverrideMaterials is nonempty but material overrides are disabled. Set bOverrideMaterials = true; or remove OverrideMaterials to use the mesh's own materials."));
				}
			}

			OutRenderer.PropertiesJson = Properties->Values.Num() > 0 ? SerializeJsonObject(Properties) : FString();
			return bOk;
		}

		/** 3.4: every User.* a referenced emitter reads must be declared by the host system. */
		bool CheckReferencedUserParameters(const FEmitter& Referenced,
			const TMap<FName, FNiagaraTypeDefinition>& UserVariableTypes,
			const FSourceLocation& FromLocation, const FString& ReferencedFile, FDiagnosticSink& Diagnostics)
		{
			TSet<FName> Missing;

			TFunction<void(const FValue&)> Visit = [&Visit, &UserVariableTypes, &Missing](const FValue& Value)
			{
				if (Value.Kind == EValueKind::Name && Value.Text.StartsWith(TEXT("User."), ESearchCase::CaseSensitive))
				{
					const FName Name(*Value.Text);
					if (!UserVariableTypes.Contains(Name))
					{
						Missing.Add(Name);
					}
				}
				for (const FValuePtr& Element : Value.Elements)
				{
					if (Element.IsValid()) { Visit(*Element); }
				}
				for (const FNamedArgument& Argument : Value.Arguments)
				{
					if (Argument.Value.IsValid()) { Visit(*Argument.Value); }
				}
				if (Value.Left.IsValid())  { Visit(*Value.Left); }
				if (Value.Right.IsValid()) { Visit(*Value.Right); }
			};

			for (const FStack& Stack : Referenced.Stacks)
			{
				for (const FStatement& Statement : Stack.Statements)
				{
					for (const FNamedArgument& Argument : Statement.Arguments)
					{
						if (Argument.Value.IsValid()) { Visit(*Argument.Value); }
					}
					if (Statement.Value.IsValid()) { Visit(*Statement.Value); }
				}
			}

			if (Missing.Num() == 0)
			{
				return true;
			}

			TArray<FString> Names;
			for (FName Name : Missing)
			{
				FString Bare = Name.ToString();
				Bare.RemoveFromStart(TEXT("User."), ESearchCase::CaseSensitive);
				Names.Add(Bare);
			}
			Names.Sort();

			Diagnostics.Error(TEXT("DFX3043"), FromLocation,
				FString::Printf(TEXT("'%s' reads user parameters this system does not declare: %s. Add them to the Properties block."),
					*FPaths::GetCleanFilename(ReferencedFile), *FString::Join(Names, TEXT(", "))));
			return false;
		}

		bool BuildPlan(const FDocument& Document, FModuleLibrary& Modules,
			FDiagnosticSink& Diagnostics, FPlan& OutPlan)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(DFX_BuildPlan);
			FString MountPoint;
			FString Error;
			if (!FDreamFXPaths::ResolveRootMountPoint(Document.Root, MountPoint, Error))
			{
				Diagnostics.Error(TEXT("DFX3000"), Document.HeaderLocation, Error);
				return false;
			}

			FString RelativeName = Document.Name;
			RelativeName.RemoveFromStart(TEXT("/"));
			OutPlan.FullAssetPath = MountPoint / RelativeName;
			FDreamFXPaths::SplitPackagePath(OutPlan.FullAssetPath, OutPlan.PackagePath, OutPlan.AssetName);

			if (OutPlan.AssetName.IsEmpty())
			{
				Diagnostics.Error(TEXT("DFX3000"), Document.HeaderLocation,
					FString::Printf(TEXT("Name=\"%s\" does not end in an asset name."), *Document.Name));
				return false;
			}

			bool bOk = true;

			TSharedRef<FJsonObject> SystemDefaults = MakeShared<FJsonObject>();
			const UNiagaraSystem* DefaultSystem = GetDefault<UNiagaraSystem>();
			for (const FSettingMapping& Mapping : GetSettingMappings(true))
			{
				FProperty* Property = UNiagaraSystem::StaticClass()->FindPropertyByName(Mapping.PropertyName);
				if (Property != nullptr)
				{
					SystemDefaults->SetField(Mapping.PropertyName, FJsonObjectConverter::UPropertyToJsonValue(
						Property, Property->ContainerPtrToValuePtr<void>(DefaultSystem)));
				}
			}
			TSharedPtr<FJsonObject> EmitterDefaults;
			if (!Document.Emitters.IsEmpty())
			{
				const FString* DefaultsJson = Modules.GetEmitterDefaults(Error);
				if (DefaultsJson == nullptr || !FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(*DefaultsJson), EmitterDefaults))
				{
					Diagnostics.Error(TEXT("DFX3020"), Document.HeaderLocation,
						TEXT("Could not read fresh emitter settings: ") + Error);
					return false;
				}
			}

			if (!PlanSettings(Document.Settings, GetSettingMappings(true), Document.Root, TEXT("system"),
				Diagnostics, OutPlan.SystemPropertiesJson, SystemDefaults, OutPlan.ImplicitSettingResets))
			{
				bOk = false;
			}

			// User parameters are planned before any stack, because a stack assignment reading
			// `User.Foo` needs its declared type to be resolvable.
			TMap<FName, FNiagaraTypeDefinition> UserVariableTypes;
			TSet<FName> DeclaredUserNames;

			for (const FParameterDecl& Declaration : Document.Parameters)
			{
				const FString PreviousFile = Diagnostics.GetFile();
				if (!Declaration.SourceFile.IsEmpty()) { Diagnostics.SetFile(Declaration.SourceFile); }
				ON_SCOPE_EXIT { Diagnostics.SetFile(PreviousFile); };
				FNiagaraTypeDefinition Type;
				bool bIsDataInterface = false;
				if (!FValueLowering::ResolveDeclaredType(Declaration, Diagnostics, Type, bIsDataInterface))
				{
					bOk = false;
					continue;
				}

				const FName QualifiedName(*FString::Printf(TEXT("User.%s"), *Declaration.Name));
				if (DeclaredUserNames.Contains(QualifiedName))
				{
					Diagnostics.Error(TEXT("DFX3021"), Declaration.Location,
						FString::Printf(TEXT("User parameter '%s' is declared more than once."), *Declaration.Name));
					bOk = false;
					continue;
				}
				DeclaredUserNames.Add(QualifiedName);

				FPlannedUserVariable Planned;
				// AddUserVariable takes the bare name and stores it qualified; the qualified form is
				// what a stack assignment writes and what a read-back reports, so both are kept.
				Planned.Name = FName(*Declaration.Name);
				Planned.Type = Type;
				Planned.Location = Declaration.Location;

				if (const FAttribute* Description = Declaration.FindAttribute(TEXT("Description")))
				{
					if (Description->Value.IsValid())
					{
						Planned.Description = Description->Value->Text;
					}
				}

				if (Declaration.DefaultValue.IsValid())
				{
					if (bIsDataInterface)
					{
						// The declared configuration, carried as the JSON blob the decompiler wrote
						// and the module-input data interface track already understands. It is
						// applied after the parameter exists, because what it configures is the
						// instance the parameter's creation allocates -- see the write below.
						//
						// Until 2026-08-12 this was DFX5098, "declared only, feed it at runtime".
						// That was a design decision (plan 3.5) and it aged badly: Ninja's collision
						// sources and directional-light readers are all user data interfaces, so
						// every mirror of it default-constructed the things the effect queries the
						// world through. The smoke came out; what it collided with did not.
						const FValue& Default = *Declaration.DefaultValue;
						if (Default.Kind != EValueKind::String || !Default.Text.StartsWith(TEXT("{")))
						{
							Diagnostics.Error(TEXT("DFX5098"), Declaration.Location,
								FString::Printf(TEXT("Data interface parameter '%s' takes its configuration as a quoted JSON object, the form the decompiler writes."),
									*Declaration.Name));
							bOk = false;
							continue;
						}

						// The same acceptance guard the module-input track carries, in the one other
						// channel that can hold such a reference: a refPath naming another asset's
						// private subobject aborts SavePackage rather than failing it.
						FString Offender;
						if (FindForeignSubobjectReference(Default.Text,
							OutPlan.PackagePath / OutPlan.AssetName, Offender))
						{
							Diagnostics.Error(TEXT("DFX3010"), Default.Location,
								FString::Printf(TEXT("User parameter '%s' configures a data interface with a reference to '%s', which is a private subobject of another asset. Saving a system that holds one aborts the editor rather than failing, so DreamFX refuses it here."),
									*Declaration.Name, *Offender));
							bOk = false;
							continue;
						}

						Planned.DataInterfaceJson = Default.Text;
					}
					else if (!FValueLowering::Lower(*Declaration.DefaultValue, Type,
						FString::Printf(TEXT("User.%s"), *Declaration.Name), Diagnostics, Planned.DefaultValue))
					{
						bOk = false;
						continue;
					}
				}

				// Group / SortPriority reach the asset as organization: the adapter rebuilds the
				// system's user parameter hierarchy from the plan, so the details panel groups and
				// orders parameters the way the source lays them out. The per-variable metadata
				// fields (CategoryName / EditorSortPriority) are deprecated engine-side in 5.8;
				// the hierarchy is what the parameters panel actually reads.
				if (const FAttribute* GroupAttribute = Declaration.FindAttribute(TEXT("Group")))
				{
					if (GroupAttribute->Value.IsValid())
					{
						Planned.GroupPath = GroupAttribute->Value->Text;
					}
				}
				if (const FAttribute* SortAttribute = Declaration.FindAttribute(TEXT("SortPriority")))
				{
					if (SortAttribute->Value.IsValid() && SortAttribute->Value->Kind == EValueKind::Number)
					{
						Planned.SortPriority = static_cast<int32>(SortAttribute->Value->Number);
					}
				}

				UserVariableTypes.Add(QualifiedName, Type);
				OutPlan.UserVariables.Add(MoveTemp(Planned));
			}

			TMap<FName, FNiagaraTypeDefinition> DeclaredAttributes;
			FStackContext StackContext;
			StackContext.Modules = &Modules;
			StackContext.DefaultRoot = Document.Root;
			StackContext.UserVariableTypes = &UserVariableTypes;
			StackContext.DeclaredAttributes = &DeclaredAttributes;
			StackContext.SystemPackageName = OutPlan.PackagePath / OutPlan.AssetName;

			for (const FStack& Stack : Document.Stacks)
			{
				FPlannedStack Planned;
				if (!PlanStack(Stack, StackContext, Diagnostics, Planned, OutPlan.Dependencies))
				{
					bOk = false;
				}
				OutPlan.SystemStacks.Add(MoveTemp(Planned));
			}

			TMap<FString, FString> SourceDependencies;
			TSet<FName> EmitterNames;
			for (const FEmitter& Emitter : Document.Emitters)
			{
				const FName EmitterName(*Emitter.Name);
				if (EmitterNames.Contains(EmitterName))
				{
					Diagnostics.Error(TEXT("DFX3005"), Emitter.Location,
						FString::Printf(TEXT("Emitter '%s' is declared more than once. Emitter names are stable keys and must be unique."),
							*Emitter.Name));
					bOk = false;
					continue;
				}
				EmitterNames.Add(EmitterName);

				// `from` merges source declarations; `inherits` keeps a native Niagara parent link.
				FEmitter Merged;
				const FEmitter* Source = &Emitter;
				if (!Emitter.FromPath.IsEmpty())
				{
					FString ReferencedFile;
					FString ReferenceError;
					const FString& FromSource = Emitter.FromSourceFile.IsEmpty() ? Document.SourceFilePath : Emitter.FromSourceFile;
					if (!FDreamFXPaths::ResolveSourceReference(Emitter.FromPath, FromSource,
						TEXT(".dfe"), ReferencedFile, ReferenceError))
					{
						Diagnostics.Error(TEXT("DFX3040"), Emitter.FromLocation, ReferenceError);
						bOk = false;
						continue;
					}

					FDocument Referenced;
					FDiagnosticSink ReferencedDiagnostics;
					if (!FParser::ParseFile(ReferencedFile, Referenced, ReferencedDiagnostics))
					{
						// The referenced file's own diagnostics keep their own file attribution, so the
						// author is pointed at the line in the .dfe rather than at the `from`.
						Diagnostics.Append(ReferencedDiagnostics);
						Diagnostics.SetFile(Document.SourceFilePath);
						Diagnostics.Error(TEXT("DFX3041"), Emitter.FromLocation,
							FString::Printf(TEXT("'%s' could not be parsed; see the errors above."), *ReferencedFile));
						bOk = false;
						continue;
					}
					Diagnostics.Append(ReferencedDiagnostics);
					Diagnostics.SetFile(Document.SourceFilePath);

					if (Referenced.Kind != EDocumentKind::Emitter)
					{
						Diagnostics.Error(TEXT("DFX3042"), Emitter.FromLocation,
							FString::Printf(TEXT("'%s' declares a %s, but 'from' needs an Emitter document."),
								*ReferencedFile, LexDocumentKind(Referenced.Kind)));
						bOk = false;
						continue;
					}

					if (!MergeEmitterDefinitions(Referenced.EmitterDefinition, Emitter, Merged, Diagnostics))
					{
						bOk = false;
						continue;
					}
					Source = &Merged;
					// Include the defining directory: two inherited emitters can spell the same relative
					// reference but resolve to different files. Keep the key relative for portable sources.
					FString DependencyPath = ReferencedFile;
					FPaths::MakePathRelativeTo(DependencyPath, *FPaths::ConvertRelativePathToFull(Document.SourceFilePath));
					FPaths::NormalizeFilename(DependencyPath);
					SourceDependencies.Add(DependencyPath, Referenced.SourceHash);

					// 3.4: a .dfe may read User.*, and only the host declares those. Checking here means
					// the error points at the `from` line, which is where the fix belongs.
					if (!CheckReferencedUserParameters(Merged, UserVariableTypes,
						Emitter.FromLocation, ReferencedFile, Diagnostics))
					{
						bOk = false;
						continue;
					}
				}

				FPlannedEmitter Planned;
				Planned.Name = EmitterName;
				Planned.Location = Emitter.Location;
				if (!Source->NativeParentPath.IsEmpty())
				{
					FString ParentPath;
					if (!FDreamFXPaths::ResolveAssetPath(Source->NativeParentPath, Document.Root, ParentPath, Error))
					{
						Diagnostics.Error(TEXT("DFX3055"), Source->NativeParentLocation, Error);
						bOk = false; continue;
					}
					Planned.Parent = LoadObject<UNiagaraEmitter>(nullptr, *ParentPath);
					if (!Planned.Parent || !Planned.Parent->IsAsset() || !Planned.Parent->bIsInheritable)
					{
						Diagnostics.Error(TEXT("DFX3055"), Source->NativeParentLocation,
							TEXT("'inherits' requires a Niagara emitter asset with inheritance enabled: ") + ParentPath);
						bOk = false; continue;
					}
					Planned.ParentVersion = Planned.Parent->GetExposedVersion().VersionGuid;
					if (!Source->NativeParentVersion.IsEmpty()) { FGuid::Parse(Source->NativeParentVersion, Planned.ParentVersion); }
					FVersionedNiagaraEmitter Current(Planned.Parent, Planned.ParentVersion);
					TSet<UNiagaraEmitter*> Visited;
					while (Current.Emitter)
					{
						const FVersionedNiagaraEmitterData* Data = Current.GetEmitterData();
						if (!Data || !Current.Emitter->FindVersionData(Current.Version) || Visited.Contains(Current.Emitter))
						{
							Diagnostics.Error(TEXT("DFX3056"), Source->NativeParentLocation,
								FString::Printf(TEXT("Native parent has an unavailable version or a cyclic parent chain: %s."), *ParentPath));
							bOk = false; break;
						}
						Visited.Add(Current.Emitter);
						FString EventError;
						if (!FNiagaraAdapter::ValidateEventScripts(*Data, EventError))
						{
							Diagnostics.Error(TEXT("DFX5204"), Source->NativeParentLocation, FString::Printf(
								TEXT("Cannot use the event group of parent '%s'. %s"), *ParentPath, *EventError));
							bOk = false;
							break;
						}
						if (!Data->IsSynchronizedWithParent())
						{
							Diagnostics.Error(TEXT("DFX3056"), Source->NativeParentLocation,
								TEXT("Native parent has unmerged ancestor changes. Merge and save the parent in Niagara before rebuilding this system: ")
								+ Current.Emitter->GetPathName());
							bOk = false; break;
						}
						SourceDependencies.Add(Current.Emitter->GetPathName() + TEXT("@") + Current.Version.ToString(),
							Current.Emitter->GetChangeId().ToString());
						// A module referenced inside the parent's stacks can change independently of
						// the parent emitter asset. Include those transitive compile inputs as well.
						TArray<UNiagaraScript*> ParentScripts;
						Data->GetScripts(ParentScripts);
						for (const UNiagaraScript* Script : ParentScripts)
						{
							if (!Script) { continue; }
							FNiagaraVMExecutableDataId CompileId;
#if UE_VERSION_OLDER_THAN(5, 9, 0)
							Script->ComputeVMCompilationId(CompileId, Current.Version);
#else
							Script->ComputeVMCompilationId(CompileId, Current.Version, /*TargetPlatform=*/nullptr);
#endif
							FString CompileKey;
							CompileId.AppendKeyString(CompileKey);
							SourceDependencies.Add(TEXT("parent-script:") + Script->GetPathName() + TEXT("@")
								+ Current.Version.ToString(), HashSourceText(CompileKey));
						}
						Current = Data->GetParent();
					}
					// Native duplication/renaming can discard graph metadata that is not referenced
					// by the parent's stacks yet. Capture the selected asset version before that step:
					// a child can introduce the first read of one of these inherited defaults.
					if (Planned.Parent->FindVersionData(Planned.ParentVersion))
					{
						TArray<FString> DefaultErrors;
						if (!FNiagaraAdapter::GetParameterDefaults(Planned.Parent, Planned.ParentVersion,
							Planned.InheritedParameterDefaults, DefaultErrors, /*bIncludeFail=*/true))
						{
							Diagnostics.Error(TEXT("DFX5027"), Emitter.Location,
								FString::Printf(TEXT("Could not read native parent defaults: %s."), *FString::Join(DefaultErrors, TEXT(" | "))));
							bOk = false;
						}
						// Match the alias change performed when the native instance takes its child name.
						// Generic Emitter/Particles names remain generic; unique parent names and
						// Engine.<parent> bindings must follow the renamed instance.
						const FNiagaraAliasContext AliasContext = FNiagaraAliasContext(ENiagaraScriptUsage::EmitterUpdateScript)
							.ChangeEmitterName(Planned.Parent->GetUniqueEmitterName(), Planned.Name.ToString());
						for (FParameterDefault& Default : Planned.InheritedParameterDefaults)
						{
							Default.Variable = FNiagaraUtilities::ResolveAliases(Default.Variable, AliasContext);
							if (!Default.Binding.IsNone())
							{
								Default.Binding = FNiagaraUtilities::ResolveAliases(
									FNiagaraVariable(Default.Variable.GetType(), Default.Binding), AliasContext).GetName();
							}
						}
					}
				}

				if (!PlanSettings(Source->Settings, GetSettingMappings(false), Document.Root, TEXT("emitter"),
					Diagnostics, Planned.PropertiesJson, Planned.Parent ? TSharedPtr<FJsonObject>() : EmitterDefaults,
					Planned.ImplicitSettingResets))
				{
					bOk = false;
				}

				// Attribute declarations are per emitter: Particles.* on one emitter is a different
				// parameter from the same spelling on another.
				TMap<FName, FNiagaraTypeDefinition> EmitterAttributes;
				FStackContext EmitterContext = StackContext;
				EmitterContext.DeclaredAttributes = &EmitterAttributes;

				// `Defaults = { … }`. Deliberately not routed through PlanInputValue: a default is a
				// value on a graph parameter, not an input on a module, so a dynamic input chain has
				// nowhere to hang. A literal, an enum or a link to another parameter is all it can be.
				for (const FStatement& Statement : Source->Defaults)
				{
					const FString PreviousFile = Diagnostics.GetFile();
					if (!Statement.SourceFile.IsEmpty()) { Diagnostics.SetFile(Statement.SourceFile); }
					ON_SCOPE_EXIT { Diagnostics.SetFile(PreviousFile); };
					if (!FValueLowering::IsNamespacedName(Statement.Name))
					{
						Diagnostics.Error(TEXT("DFX4025"), Statement.Location,
							FString::Printf(TEXT("'%s' is not a valid default target. Parameter names are namespace-qualified, e.g. Particles.MyValue."),
								*Statement.Name));
						bOk = false;
						continue;
					}
					if (Statement.TypeName.IsEmpty())
					{
						Diagnostics.Error(TEXT("DFX4028"), Statement.Location,
							FString::Printf(TEXT("Default for '%s' needs a declared type. A default has no module signature to infer one from, so write it: `float %s = …`."),
								*Statement.Name, *Statement.Name));
						bOk = false;
						continue;
					}

					FParameterDecl AsDeclaration;
					AsDeclaration.TypeName = Statement.TypeName;
					AsDeclaration.InnerTypeName = Statement.InnerTypeName;
					AsDeclaration.Name = Statement.Name;
					AsDeclaration.Location = Statement.Location;

					FNiagaraTypeDefinition TargetType;
					bool bIsDataInterface = false;
					if (!FValueLowering::ResolveDeclaredType(AsDeclaration, Diagnostics, TargetType, bIsDataInterface))
					{
						bOk = false;
						continue;
					}

					FPlannedParameterDefault Default;
					Default.Variable = FNiagaraVariableBase(TargetType, FName(*Statement.Name));
					Default.Location = Statement.Location;
					const FParameterDefault* InheritedDefault = Planned.InheritedParameterDefaults.FindByPredicate(
						[&Default](const FParameterDefault& Candidate) { return Candidate.Variable.GetName() == Default.Variable.GetName(); });
					if (InheritedDefault != nullptr && InheritedDefault->Variable.GetType() != TargetType)
					{
						Diagnostics.Error(TEXT("DFX5027"), Statement.Location, FString::Printf(
							TEXT("An explicit default must preserve the native parent's parameter type: %s"), *Statement.Name));
						bOk = false;
						continue;
					}

					TArray<FPlannedInput> Writes;
					if (!Statement.Value.IsValid()
						|| !PlanInputValue(*Statement.Value, TargetType, { FName(*Statement.Name) },
							Statement.Name, EmitterContext, Diagnostics, Writes, OutPlan.Dependencies)
						|| Writes.Num() == 0)
					{
						bOk = false;
						continue;
					}

					if (Writes.Num() > 1 || Writes[0].Value.Mode == EInputValueMode::DynamicInput)
					{
						Diagnostics.Error(TEXT("DFX4029"), Statement.Location,
							FString::Printf(TEXT("Default for '%s' must be a literal, an enum or another parameter. A dynamic input computes a value per particle, which a default cannot do."),
								*Statement.Name));
						bOk = false;
						continue;
					}

					if (Writes[0].Value.Mode == EInputValueMode::Linked)
					{
						Default.Mode = FParameterDefault::EMode::Binding;
						Default.Binding = Writes[0].Value.LinkedVariable.GetName();
					}
					else
					{
						Default.Mode = FParameterDefault::EMode::Value;
						Default.Value = Writes[0].Value;
					}
					Planned.ParameterDefaults.Add(MoveTemp(Default));
				}

				for (const FStack& Stack : Source->Stacks)
				{
					if (Stack.Kind == EStackKind::SimulationStage)
					{
						// The write side creates-or-reuses a stage by its name, so two blocks with one
						// name would silently become one stage holding whichever stack ran last.
						if (Planned.SimulationStages.ContainsByPredicate(
							[&Stack](const FPlannedSimulationStage& Existing)
							{ return FName(*Existing.Spec.Name) == FName(*Stack.Stage.Name); }))
						{
							Diagnostics.Error(TEXT("DFX5032"), Stack.Location,
								FString::Printf(TEXT("Emitter '%s' declares two Stage blocks named '%s'. Stages are identified by name; rename one."),
									*Emitter.Name, *Stack.Stage.Name));
							bOk = false;
							continue;
						}
						FPlannedSimulationStage PlannedStage;
						PlannedStage.Spec = Stack.Stage;
						PlannedStage.Location = Stack.Location;
						if (!PlanStack(Stack, EmitterContext, Diagnostics, PlannedStage.Stack, OutPlan.Dependencies))
						{
							bOk = false;
						}
						Planned.SimulationStages.Add(MoveTemp(PlannedStage));
						continue;
					}
					if (Stack.Kind == EStackKind::EventHandler)
					{
						// Composition and programmatic ASTs must obey the parser's group invariant too.
						if (Planned.EventHandlers.ContainsByPredicate([&](const FPlannedEventHandler& Other)
							{
								return !Stack.Handler.UsageId.IsValid() || !Other.Spec.UsageId.IsValid()
									|| Other.Spec.UsageId == Stack.Handler.UsageId;
							}))
						{
							Diagnostics.Error(TEXT("DFX5200"), Stack.Location, FString::Printf(
								TEXT("Emitter '%s' needs distinct nonzero Id values on all OnEvent blocks."), *Emitter.Name));
							bOk = false;
							continue;
						}
						FPlannedEventHandler Handler;
						Handler.Spec = Stack.Handler;
						Handler.Location = Stack.Location;
						if (!PlanStack(Stack, EmitterContext, Diagnostics, Handler.Stack, OutPlan.Dependencies))
						{
							bOk = false;
						}
						Planned.EventHandlers.Add(MoveTemp(Handler));
						continue;
					}
					FPlannedStack PlannedStack;
					if (!PlanStack(Stack, EmitterContext, Diagnostics, PlannedStack, OutPlan.Dependencies))
					{
						bOk = false;
					}
					Planned.Stacks.Add(MoveTemp(PlannedStack));
				}

				for (const FRenderer& Renderer : Source->Renderers)
				{
					const FString PreviousFile = Diagnostics.GetFile();
					if (!Renderer.SourceFile.IsEmpty()) { Diagnostics.SetFile(Renderer.SourceFile); }
					ON_SCOPE_EXIT { Diagnostics.SetFile(PreviousFile); };
					FPlannedRenderer PlannedRenderer;
					if (!PlanRenderer(Renderer, Document.Root, Diagnostics, PlannedRenderer))
					{
						bOk = false;
						continue;
					}
					Planned.Renderers.Add(MoveTemp(PlannedRenderer));
				}

				// Node names are unique per emitter graph, and `as` names become node names. Two
				// statements claiming one name would rename two nodes onto it, and every
				// Output.<name> link would then resolve to whichever the traversal met first.
				{
					TSet<FString> InstanceNames;
					auto CheckStack = [&](const FPlannedStack& Stack)
					{
						for (const FPlannedModule& Module : Stack.Modules)
						{
							if (Module.InstanceName.IsEmpty())
							{
								continue;
							}
							bool bAlready = false;
							InstanceNames.Add(Module.InstanceName, &bAlready);
							if (bAlready)
							{
								Diagnostics.Error(TEXT("DFX5034"), Module.Location,
									FString::Printf(TEXT("Emitter '%s' uses 'as %s' on two module calls. Node names are unique per emitter; rename one."),
										*Emitter.Name, *Module.InstanceName));
								bOk = false;
							}
						}
					};
					for (const FPlannedStack& Stack : Planned.Stacks) { CheckStack(Stack); }
					for (const FPlannedEventHandler& Handler : Planned.EventHandlers) { CheckStack(Handler.Stack); }
					for (const FPlannedSimulationStage& Stage : Planned.SimulationStages) { CheckStack(Stage.Stack); }
				}

				OutPlan.Emitters.Add(MoveTemp(Planned));
			}

			// A receiver may precede the source. Check the final document before mutating
			// any assets, then resolve handle ids only after all emitters have been created.
			for (const FPlannedEmitter& Receiver : OutPlan.Emitters)
			{
				for (const FPlannedEventHandler& Handler : Receiver.EventHandlers)
				{
					const FString& Source = Handler.Spec.Source;
					FGuid Unresolved;
					const bool bStale = Source.StartsWith(TEXT("<unresolved ")) && Source.EndsWith(TEXT(">"))
						&& FGuid::Parse(Source.Mid(12, Source.Len() - 13), Unresolved) && Unresolved.IsValid();
					if (Source != TEXT("<none>") && !bStale && !EmitterNames.Contains(FName(*Source)))
					{
						Diagnostics.Error(TEXT("DFX5201"), Handler.Location, FString::Printf(
							TEXT("Emitter '%s' cannot receive event '%s' from undeclared emitter '%s'."),
							*Receiver.Name.ToString(), *Handler.Spec.Event, *Source));
						bOk = false;
					}
				}
			}

			SourceDependencies.Append(OutPlan.Dependencies.CompileInputs);
			OutPlan.EffectiveSourceHash = FProvenance::HashWithSourceDependencies(Document.SourceHash, SourceDependencies);

			if (OutPlan.Emitters.Num() == 0 && bOk)
			{
				Diagnostics.Warning(TEXT("DFX5002"), Document.HeaderLocation,
					TEXT("This system declares no emitters, so it will produce nothing."));
			}

			return bOk;
		}

		void ReportAdapterErrors(const TArray<FString>& Errors, const FString& Code,
			const FSourceLocation& Location, FDiagnosticSink& Diagnostics)
		{
			for (const FString& Error : Errors)
			{
				Diagnostics.Error(Code, Location, Error);
			}
		}

		/** Removes every module from one script stack, so it can be rebuilt from the source order. */
		bool ClearStack(const FStackAddress& OwnerAddress, FName ScriptName, FDiagnosticSink& Diagnostics,
			const FSourceLocation& Location)
		{
			// One call, not one per module. RemoveModule refreshes the whole group after each
			// removal, so clearing n modules that way rebuilt the group n times to reach a state
			// that is empty either way -- and this runs on four stacks of every emitter of every
			// asset built from a template.
			TArray<FString> Errors;
			if (!FNiagaraAdapter::ClearScriptStack(OwnerAddress.WithScript(ScriptName), Errors))
			{
				ReportAdapterErrors(Errors, TEXT("DFX5011"), Location, Diagnostics);
				return false;
			}
			return true;
		}

		/** Empties an existing emitter so it can be rebuilt in place, keeping its handle GUID. */
		bool ClearEmitter(const FStackAddress& EmitterAddress, FDiagnosticSink& Diagnostics,
			const FSourceLocation& Location)
		{
			TArray<FString> Errors;
			FEmitterInfo Info;
			if (!FNiagaraAdapter::GetEmitterInfo(EmitterAddress, Info, Errors))
			{
				ReportAdapterErrors(Errors, TEXT("DFX5010"), Location, Diagnostics);
				return false;
			}

			bool bOk = true;

			for (const FScriptStackInfo& Stack : Info.Stacks)
			{
				bOk &= ClearStack(EmitterAddress, Stack.ScriptName, Diagnostics, Location);
			}

			for (int32 Index = Info.Renderers.Num() - 1; Index >= 0; --Index)
			{
				Errors.Reset();
				if (!FNiagaraAdapter::RemoveRenderer(EmitterAddress.WithRenderer(Info.Renderers[Index].Index), Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5012"), Location, Diagnostics);
					bOk = false;
				}
			}

			return bOk;
		}

		/**
		 * One planned write, taking the dynamic-input version route when the plan asked for one.
		 *
		 * A dynamic input is written by handing the adapter the script; the node the engine creates
		 * for it lands on the newest version, so a pinned chain has to be rebound immediately after
		 * (R1b). Every other value mode is an ordinary write.
		 */
		/**
		 * A data-interface write whose JSON carries `dfxself://` tokens, parked until every emitter
		 * and renderer exists. The tokens name renderers by (emitter handle, index), and at stack
		 * time the renderers have not been added yet -- resolving inline would fail on exactly the
		 * references this mechanism exists to carry.
		 */
		struct FDeferredSelfReference
		{
			FStackAddress Address;
			FInputValue Value;
			FSourceLocation Location;
		};

		bool ApplyPlannedInput(const FStackAddress& InputAddress, const FPlannedInput& Input, TArray<FString>& OutErrors,
			TArray<FDeferredSelfReference>* OutDeferredSelfRefs = nullptr)
		{
			if (OutDeferredSelfRefs != nullptr && Input.Value.Mode == EInputValueMode::DataInterface
				&& FNiagaraAdapter::ContainsSelfReferenceToken(Input.Value.DataInterfaceJson))
			{
				OutDeferredSelfRefs->Add({InputAddress, Input.Value, Input.Location});
				return true;
			}

			// Writing a static switch changes which other inputs are visible, and a pin write tells the
			// live edit context nothing, so the epoch has to end. Keyed on what actually happened
			// rather than on the plan's flag: the flag is false for a module whose topology could not
			// be probed, and one of those writes still lands on a switch pin.
			bool bWroteSwitch = false;
			ON_SCOPE_EXIT
			{
				if (bWroteSwitch || Input.bIsStaticSwitch)
				{
					FNiagaraAdapter::OnStaticSwitchWritten(InputAddress);
				}
			};

			// A switch declared by the module itself is a pin on the module's own node, and writing that
			// pin is what the stack UI does -- the external edit API cannot carry a static switch at
			// all, because the static flag is part of type equality and cannot survive the payload.
			//
			// The module node is asked, not the schema flag. `bIsStaticSwitch` comes back false for
			// modules whose topology could not be probed -- `/NiagaraFluids/*` did exactly that -- and
			// those writes then went down the path that refuses switches.
			//
			// Depth one only. A switch can also belong to a *dynamic input* nested in an argument
			// (`SpriteSize = RandomRangeVector2D(RandomnessMode = ...)`); that node is reached through
			// the override pin chain, which needs GetStackFunctionInputOverridePin -- public but
			// unexported. Not-a-switch falls through rather than failing, so an ordinary input asking
			// the same question costs one name lookup and nothing else.
			//
			// Literals, enums AND links. The earlier revision sent linked statics down the ordinary
			// rail on the theory that the engine's KnownParameters pass handles them -- and the fluid
			// templates seemed to prove it. They proved something narrower: the ordinary rail only
			// survives when the engine's value-unchanged early-out fires first. For any genuinely new
			// link, SetLinkedParameterValue calls RemoveOverridePin unconditionally, the override-pin
			// finder returns the module node's own switch pin before it looks at the map set
			// (NiagaraStackGraphUtilities.cpp:1964), and the CastChecked on its owner is an appError
			// -- the editor dies on a legal source line. So every value
			// form a DECLARED switch goes through the pin route; a linked value resolves there
			// against the module's own default binding -- equal is a no-op, different is a worded
			// refusal (a map-get wire into the pin was tried and the digest rejects it).
			const bool bStaticPinEncodable = Input.Value.Mode == EInputValueMode::Literal
				|| Input.Value.Mode == EInputValueMode::Enum
				|| Input.Value.Mode == EInputValueMode::Linked;
			if (Input.Path.Num() == 1 && !Input.NiagaraName.IsNone() && bStaticPinEncodable)
			{
				bool bNotASwitch = false;
				if (FNiagaraAdapter::SetStaticSwitchByPin(
					InputAddress, Input.NiagaraName, Input.Value, bNotASwitch, OutErrors))
				{
					// A linked switch that succeeded wrote nothing -- it named the module's own
					// default binding -- so nothing was revealed or hidden and the epoch survives.
					bWroteSwitch = Input.Value.Mode != EInputValueMode::Linked;
					return true;
				}
				if (!bNotASwitch)
				{
					// A real switch that would not take the value -- report it, do not quietly fall
					// through to a path that will reject it for an unrelated-sounding reason.
					bWroteSwitch = true;
					return false;
				}
				OutErrors.Reset();

				// Not one of the module's switches, but still static-typed: an ordinary `Module.X`
				// parameter that drives a switch inside the module. Its override pin is on the map set
				// node, and the API would refuse it for the same reason it refuses a switch.
				//
				// Routed on the type rather than on bIsStaticSwitch: the flag is false whenever the
				// topology could not be probed, and `/NiagaraFluids/*` is exactly that case.
				//
				// Literals and enums only. A LINKED value here rides the ordinary rail below: the pin
				// encoder has no linked form, while the API is safe for exactly this home -- with no
				// switch pin on the node, the override-pin finder resolves to the map set and the
				// CastChecked that kills the declared-switch case holds. The fluids' linked
				// `Use Seed Turbulence` / `Calculate Turbulence` built green this way all along.
				if (Input.InputType.IsStatic() && Input.Value.Mode != EInputValueMode::Linked)
				{
					bWroteSwitch = true;
					return FNiagaraAdapter::SetStaticInputByOverridePin(
						InputAddress, Input.NiagaraName, Input.InputType, Input.Value, OutErrors);
				}
			}

			if (Input.Value.Mode == EInputValueMode::DynamicInput && Input.DynamicInputVersion.IsValid())
			{
				return FNiagaraAdapter::SetDynamicInputAtVersion(
					InputAddress, Input.Value.DynamicInputAsset, Input.DynamicInputVersion, OutErrors);
			}
			return FNiagaraAdapter::SetInput(InputAddress, Input.Value, OutErrors);
		}

		/**
		 * The node names each built stack ended up with, keyed the way the plan digest keys stacks.
		 *
		 * A node name exists only once its module has been added -- the engine picks it, `as <name>`
		 * may replace it -- so a build records them as it goes, and the next incremental build addresses
		 * the modules it does not rebuild through this table.
		 */
		using FNodeNameTable = TMap<FString, TArray<FName>>;

		FString SystemStackKey(FName ScriptName)
		{
			return TEXT("system|") + ScriptName.ToString();
		}

		FString EmitterStackKey(FName EmitterName, const FString& StackKey)
		{
			return EmitterName.ToString() + TEXT("|") + StackKey;
		}

		/** Which write path built the asset. The fast-edit and stock paths do not produce the same graphs. */
		FString GetWriteBackendName()
		{
			return FString::Printf(TEXT("external-edit:%d fast-edit:%d custom-hlsl:%d"),
				DREAMFX_HAS_NIAGARA_EXTERNAL_EDIT, DREAMFX_HAS_NIAGARA_FAST_EDIT, DREAMFX_HAS_CUSTOMHLSL_WRITE);
		}

		/**
		 * The build-safety gate's declaration index for one module: what this source names, addressed
		 * the way the facts are. Recorded per node, because the engine assigns the node name when the
		 * module is added and `as <name>` may rename it afterwards, so nothing downstream can recover
		 * it, and guessing it (module asset name plus a count) is exactly the heuristic the gate must
		 * not run on.
		 *
		 * The scope is the constant-name prefix the rapid-iteration facts carry:
		 * `Constants.<emitter>.<node>` for an emitter stack, `Constants.<node>` for a system-scope one
		 * (SystemState's own facts are named that way, measured).
		 */
		void RecordModuleDeclarations(const FStackAddress& StackAddress, FName NodeName, const FPlannedModule& Module,
			FDeclaredFacts& OutDeclared)
		{
			const FString Constants = StackAddress.EmitterName.IsNone()
				? FString::Printf(TEXT("Constants.%s"), *NodeName.ToString())
				: FString::Printf(TEXT("Constants.%s.%s"),
					*StackAddress.EmitterName.ToString(), *NodeName.ToString());
			const FString Scope = TEXT("ri ") + Constants;

			for (const FPlannedInput& Input : Module.Inputs)
			{
				// Two spellings of one declaration, both straight out of the parse: the argument as the
				// author wrote it, and the input's Niagara variable name -- which is the name the
				// rapid-iteration facts are addressed by, and not always the same string
				// (`Life Cycle Mode` vs `LifeCycleMode`).
				if (Input.Path.Num() > 0)
				{
					OutDeclared.Add(Scope, Input.Path[0].ToString());
					if (!Module.bDisabled && Input.Path.Num() == 1 && Input.Value.Mode == EInputValueMode::DynamicInput)
					{
						OutDeclared.DynamicInputs.FindOrAdd(StackAddress.EmitterName).Add(
							FName(*(NodeName.ToString() + TEXT(".") + Input.Path[0].ToString())));
					}
				}
				if (!Input.NiagaraName.IsNone())
				{
					OutDeclared.Add(Scope, Input.NiagaraName.ToString());
				}
			}

			// A folded `Set Parameters` entry is a declaration too, and its name is the parameter it writes.
			for (const FPlannedSetParameter& Parameter : Module.Parameters)
			{
				OutDeclared.Add(Scope, Parameter.Name.ToString());
			}
		}

		/** Static switches -- and the static-typed parameters that drive one -- decide which inputs exist. */
		bool IsStructuralInput(const FPlannedInput& Input)
		{
			return Input.bIsStaticSwitch || Input.InputType.IsStatic();
		}

		FString InputPathString(const TArray<FName>& Path)
		{
			TArray<FString> Parts;
			Parts.Reserve(Path.Num());
			for (const FName& Part : Path)
			{
				Parts.Add(Part.ToString());
			}
			return FString::Join(Parts, TEXT("/"));
		}

		FString InputDigestKey(int32 ModuleIndex, const TArray<FName>& Path)
		{
			return FString::Printf(TEXT("%d|%s"), ModuleIndex, *InputPathString(Path));
		}

		/**
		 * The writes and resets one stack needs when only argument values changed.
		 *
		 * An argument and everything hanging under it -- a dynamic input and its own arguments -- form a
		 * group, and a group is replaced as a whole whenever anything about its shape moved: the
		 * argument was or becomes a dynamic input, it has nested arguments, or one of them went away.
		 * Replacing means resetting the top argument to its default first, which takes the old chain
		 * down with it, and then writing the group exactly as a full rebuild would onto a fresh module.
		 * A plain value that simply changed is written on its own.
		 */
		struct FValueWork
		{
			struct FModuleWrites
			{
				int32 ModuleIndex = INDEX_NONE;
				TArray<const FPlannedInput*> Inputs;
			};
			TArray<FModuleWrites> Modules;
			TArray<FStackAddress> Resets;
		};

		bool ParseInputDigestKey(const FString& Key, int32& OutModule, FString& OutTop, bool& bOutNested)
		{
			FString Index;
			FString Path;
			if (!Key.Split(TEXT("|"), &Index, &Path))
			{
				return false;
			}
			OutModule = FCString::Atoi(*Index);
			FString Rest;
			bOutNested = Path.Split(TEXT("/"), &OutTop, &Rest);
			if (!bOutNested)
			{
				OutTop = Path;
			}
			return true;
		}

		void PlanStackValueWork(const FStackAddress& StackAddress, const FPlannedStack& Stack, const FStackChange& Change,
			const FStackDigest& OldStack, FValueWork& OutWork)
		{
			TMap<int32, TSet<FString>> Affected;
			TSet<FString> Removed;
			auto Note = [&Affected](const FString& Key)
			{
				int32 Module = INDEX_NONE;
				FString Top;
				bool bNested = false;
				if (ParseInputDigestKey(Key, Module, Top, bNested))
				{
					Affected.FindOrAdd(Module).Add(Top);
				}
			};
			for (const FString& Key : Change.Changed) { Note(Key); }
			for (const FString& Key : Change.Added) { Note(Key); }
			for (const FString& Key : Change.Removed) { Note(Key); Removed.Add(Key); }

			TArray<int32> ModuleIndices;
			Affected.GetKeys(ModuleIndices);
			ModuleIndices.Sort();

			for (const int32 ModuleIndex : ModuleIndices)
			{
				if (!Stack.Modules.IsValidIndex(ModuleIndex) || !OldStack.NodeNames.IsValidIndex(ModuleIndex))
				{
					continue;
				}
				const FPlannedModule& Module = Stack.Modules[ModuleIndex];
				const FStackAddress ModuleAddress = StackAddress.WithModule(FName(*OldStack.NodeNames[ModuleIndex]));
				const TSet<FString>& Tops = Affected.FindChecked(ModuleIndex);

				TSet<FString> ReplacedGroups;
				for (const FString& Top : Tops)
				{
					const FString GroupKey = FString::Printf(TEXT("%d|%s"), ModuleIndex, *Top);
					const FString NestedPrefix = GroupKey + TEXT("/");

					bool bOldHad = false;
					bool bOldNested = false;
					bool bOldDynamic = false;
					bool bRemovedAny = false;
					for (const TPair<FString, FString>& Old : OldStack.Inputs)
					{
						if (Old.Key == GroupKey)
						{
							bOldHad = true;
							bOldDynamic = Old.Value.StartsWith(TEXT("D:"));
						}
						else if (Old.Key.StartsWith(NestedPrefix))
						{
							bOldHad = true;
							bOldNested = true;
						}
						if ((Old.Key == GroupKey || Old.Key.StartsWith(NestedPrefix)) && Removed.Contains(Old.Key))
						{
							bRemovedAny = true;
						}
					}

					int32 NewCount = 0;
					bool bNewNested = false;
					bool bNewDynamic = false;
					for (const FPlannedInput& Input : Module.Inputs)
					{
						if (IsStructuralInput(Input) || Input.Path.Num() == 0 || Input.Path[0].ToString() != Top)
						{
							continue;
						}
						++NewCount;
						bNewNested |= Input.Path.Num() > 1;
						bNewDynamic |= Input.Path.Num() == 1 && Input.Value.Mode == EInputValueMode::DynamicInput;
					}

					const bool bReplace = bOldNested || bNewNested || bOldDynamic || bNewDynamic || bRemovedAny || NewCount != 1;
					if (bReplace)
					{
						ReplacedGroups.Add(Top);
						if (bOldHad)
						{
							OutWork.Resets.Add(ModuleAddress.WithInput(FName(*Top)));
						}
					}
				}

				FValueWork::FModuleWrites Writes;
				Writes.ModuleIndex = ModuleIndex;
				for (const FPlannedInput& Input : Module.Inputs)
				{
					if (IsStructuralInput(Input) || Input.Path.Num() == 0)
					{
						continue;
					}
					const FString Top = Input.Path[0].ToString();
					if (ReplacedGroups.Contains(Top))
					{
						Writes.Inputs.Add(&Input);
					}
					else if (Tops.Contains(Top) && Input.Path.Num() == 1)
					{
						Writes.Inputs.Add(&Input);
					}
				}
				if (Writes.Inputs.Num() > 0)
				{
					OutWork.Modules.Add(MoveTemp(Writes));
				}
			}
		}

		/**
		 * A stack the incremental build does not rebuild: its modules keep the nodes the last build
		 * made, so everything that the build records per node -- module locations, the gate's
		 * declarations, the node-name table -- comes from the last build's names. When only values
		 * changed, those are written here, in plan order, with the same refuse-then-retry handling a
		 * full rebuild gives them.
		 */
		bool ApplyKeptStack(const FStackAddress& OwnerAddress, const FPlannedStack& Stack, const FStackDigest& OldStack,
			const FValueWork* Work, FDiagnosticSink& Diagnostics, TMap<FName, FSourceLocation>& OutModuleLocations,
			TArray<FDeferredSelfReference>* OutDeferredSelfRefs, FDeclaredFacts& OutDeclared, TArray<FName>& OutNodeNames,
			FIncrementalReport* Report)
		{
			const FStackAddress StackAddress = OwnerAddress.WithScript(Stack.ScriptName);
			if (OldStack.NodeNames.Num() != Stack.Modules.Num())
			{
				Diagnostics.Error(TEXT("DFX5020"), Stack.Location, FString::Printf(
					TEXT("The last build of this stack recorded %d module node(s) for %d module(s), so its nodes cannot be addressed."),
					OldStack.NodeNames.Num(), Stack.Modules.Num()));
				return false;
			}

			for (int32 Index = 0; Index < Stack.Modules.Num(); ++Index)
			{
				const FName NodeName(*OldStack.NodeNames[Index]);
				OutNodeNames.Add(NodeName);
				OutModuleLocations.Add(NodeName, Stack.Modules[Index].Location);
				RecordModuleDeclarations(StackAddress, NodeName, Stack.Modules[Index], OutDeclared);
			}

			if (Work == nullptr)
			{
				return true;
			}

			bool bOk = true;
			for (const FValueWork::FModuleWrites& Writes : Work->Modules)
			{
				FNiagaraAdapter::CollectIfHeavy();

				const FPlannedModule& Module = Stack.Modules[Writes.ModuleIndex];
				const FStackAddress ModuleAddress = StackAddress.WithModule(FName(*OldStack.NodeNames[Writes.ModuleIndex]));
				TArray<FString> Errors;

				// The full rebuild writes a disabled module's inputs while it is still enabled and
				// switches it off afterwards; Niagara may refuse writes to a module that is already off.
				if (Module.bDisabled && !FNiagaraAdapter::SetModuleEnabled(ModuleAddress, /*bEnabled=*/true, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5029"), Module.Location, Diagnostics);
					bOk = false;
					continue;
				}

				TArray<const FPlannedInput*> Refused;
				for (const FPlannedInput* Input : Writes.Inputs)
				{
					Errors.Reset();
					if (!ApplyPlannedInput(ModuleAddress.WithInputPath(Input->Path), *Input, Errors, OutDeferredSelfRefs))
					{
						Refused.Add(Input);
					}
					else if (Report != nullptr)
					{
						++Report->InputsWritten;
					}
				}

				if (Refused.Num() > 0)
				{
					// The same second chance ApplyStack gives a refused write: whatever gated it -- an
					// inline edit condition no schema flags -- has been written by now.
					FNiagaraAdapter::EndStructuralEpoch(OwnerAddress.System);
					for (const FPlannedInput* Input : Refused)
					{
						Errors.Reset();
						if (!ApplyPlannedInput(ModuleAddress.WithInputPath(Input->Path), *Input, Errors, OutDeferredSelfRefs))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5021"), Input->Location, Diagnostics);
							bOk = false;
						}
						else if (Report != nullptr)
						{
							++Report->InputsWritten;
						}
					}
				}

				if (Module.bDisabled)
				{
					Errors.Reset();
					if (!FNiagaraAdapter::SetModuleEnabled(ModuleAddress, /*bEnabled=*/false, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5029"), Module.Location, Diagnostics);
						bOk = false;
					}
				}
			}
			return bOk;
		}

		/** Records a whole stack as kept: the event-handler and simulation-stage stacks the build leaves alone. */
		void RecordKeptAuxStack(const FStackAddress& OwnerAddress, const FPlannedStack& Stack, const TArray<FString>* OldNames,
			TMap<FName, FSourceLocation>& OutModuleLocations, FDeclaredFacts& OutDeclared, TArray<FName>& OutNodeNames)
		{
			if (OldNames == nullptr)
			{
				return;
			}
			const FStackAddress StackAddress = OwnerAddress.WithScript(Stack.ScriptName);
			for (int32 Index = 0; Index < Stack.Modules.Num() && Index < OldNames->Num(); ++Index)
			{
				const FName NodeName(*(*OldNames)[Index]);
				OutNodeNames.Add(NodeName);
				OutModuleLocations.Add(NodeName, Stack.Modules[Index].Location);
				RecordModuleDeclarations(StackAddress, NodeName, Stack.Modules[Index], OutDeclared);
			}
		}

		// --- plan digest ----------------------------------------------------------------------------

		/** Every compile input recorded for one script asset, whatever version it was selected at. */
		FString DependencyFingerprint(const FDependencySet& Dependencies, const UObject* Asset)
		{
			if (Asset == nullptr)
			{
				return FString();
			}
			const FString Path = Asset->GetPathName();
			const FString Prefix = TEXT("module:") + Path + TEXT("@");
			TArray<FString> Entries;
			for (const TPair<FString, FString>& Entry : Dependencies.CompileInputs)
			{
				if (Entry.Key.StartsWith(Prefix))
				{
					Entries.Add(Entry.Key + TEXT("=") + Entry.Value);
				}
			}
			Entries.Sort();
			return Path + TEXT("[") + Dependencies.Versions.FindRef(Path) + TEXT("]") + FString::Join(Entries, TEXT(","));
		}

		/** `<kind>:<hash>` of one value, covering every field the write carries -- FInputValue::Equals' fields. */
		FString DigestValue(const FInputValue& Value, const FGuid& DynamicInputVersion, const FDependencySet& Dependencies)
		{
			const TCHAR* Kind = TEXT("U");
			FString Body;
			switch (Value.Mode)
			{
			case EInputValueMode::Literal:
				Kind = TEXT("L");
				Body = (Value.LiteralStruct != nullptr ? Value.LiteralStruct->GetPathName() : FString())
					+ TEXT(":") + BytesToHex(Value.LiteralBytes.GetData(), Value.LiteralBytes.Num());
				break;
			case EInputValueMode::Enum:
				Kind = TEXT("E");
				Body = (Value.EnumType != nullptr ? Value.EnumType->GetPathName() : FString())
					+ TEXT(":") + Value.EnumEntryName.ToString();
				break;
			case EInputValueMode::Linked:
				Kind = TEXT("K");
				Body = Value.LinkedVariable.GetName().ToString() + TEXT(":") + Value.LinkedVariable.GetType().GetName();
				break;
			case EInputValueMode::Hlsl:
				Kind = TEXT("H");
				Body = Value.HlslExpression;
				break;
			case EInputValueMode::DynamicInput:
				Kind = TEXT("D");
				Body = DependencyFingerprint(Dependencies, Value.DynamicInputAsset)
					+ TEXT("@") + DynamicInputVersion.ToString();
				break;
			case EInputValueMode::DataInterface:
				Kind = TEXT("I");
				Body = (Value.DataInterfaceClass != nullptr ? Value.DataInterfaceClass->GetPathName() : FString())
					+ TEXT(":") + Value.DataInterfaceJson;
				break;
			case EInputValueMode::ObjectAsset:
				Kind = TEXT("O");
				Body = Value.ObjectAsset != nullptr ? Value.ObjectAsset->GetPathName() : FString();
				break;
			default:
				break;
			}
			return FString(Kind) + TEXT(":") + HashSourceText(Body);
		}

		template <typename T>
		FString OptionalToString(const TOptional<T>& Value)
		{
			return Value.IsSet() ? LexToString(Value.GetValue()) : FString(TEXT("-"));
		}

		FString DescribeIntBinding(const FStageIntegerBinding& Binding)
		{
			return OptionalToString(Binding.Value) + TEXT("/") + Binding.Binding;
		}

		FString DescribeEventSpec(const FEventHandlerSpec& Spec)
		{
			return FString::Join(TArray<FString>{
				Spec.UsageId.ToString(), Spec.Source, Spec.Event, Spec.Mode, LexToString(Spec.SpawnNumber),
				OptionalToString(Spec.UpdateAttributeInitialValues), OptionalToString(Spec.MaxEventsPerFrame),
				OptionalToString(Spec.RandomSpawnNumber), OptionalToString(Spec.MinSpawnNumber) }, TEXT(";"));
		}

		FString DescribeStageSpec(const FSimulationStageSpec& Spec)
		{
			const FSimulationStageExecutionSettings& Execution = Spec.Execution;
			const FString Range = Execution.ParticleIterationStateRange.IsSet()
				? Execution.ParticleIterationStateRange.GetValue().ToString() : FString(TEXT("-"));
			return FString::Join(TArray<FString>{
				Spec.Name, Spec.Iteration, Spec.ExecuteBehavior, Spec.DataInterface,
				OptionalToString(Spec.NumIterations), OptionalToString(Spec.Enabled), Spec.EnabledBinding,
				Spec.NumIterationsBinding,
				OptionalToString(Execution.DisablePartialParticleUpdate), OptionalToString(Execution.ParticleIterationStateEnabled),
				Execution.ParticleIterationStateBinding, Range, OptionalToString(Execution.GpuDispatchForceLinear),
				OptionalToString(Execution.OverrideGpuDispatchNumThreads), Execution.DirectDispatchType,
				Execution.DirectDispatchElementType, DescribeIntBinding(Execution.ElementCountX),
				DescribeIntBinding(Execution.ElementCountY), DescribeIntBinding(Execution.ElementCountZ),
				DescribeIntBinding(Execution.OverrideGpuDispatchNumThreadsX),
				DescribeIntBinding(Execution.OverrideGpuDispatchNumThreadsY),
				DescribeIntBinding(Execution.OverrideGpuDispatchNumThreadsZ) }, TEXT(";"));
		}

		FStackDigest DigestStack(const FPlannedStack& Stack, const FDependencySet& Dependencies, const TArray<FName>* NodeNames)
		{
			FStackDigest Digest;
			TArray<FString> Structure;
			TArray<FString> Switches;
			for (int32 Index = 0; Index < Stack.Modules.Num(); ++Index)
			{
				const FPlannedModule& Module = Stack.Modules[Index];
				Digest.ModuleBases.Add(Module.Asset != nullptr ? Module.Asset->GetName() : Module.SourceName);

				FString Entry = FString::Printf(TEXT("%s|%s|%s|%d|%d"),
					*DependencyFingerprint(Dependencies, Module.Asset), *Module.VersionGuid.ToString(),
					*Module.InstanceName, Module.bIsSetParameters ? 1 : 0, Module.bDisabled ? 1 : 0);
				// A Set Parameters module carries its entries on the create call, so they are part of
				// what the module *is*: any change to them rebuilds the stack.
				for (const FPlannedSetParameter& Parameter : Module.Parameters)
				{
					Entry += FString::Printf(TEXT("|%s:%s=%s"), *Parameter.Name.ToString(), *Parameter.Type.GetName(),
						*DigestValue(Parameter.Value, Parameter.DynamicInputVersion, Dependencies));
					for (const FPlannedInput& Nested : Parameter.NestedInputs)
					{
						Entry += FString::Printf(TEXT("/%s=%s"), *InputPathString(Nested.Path),
							*DigestValue(Nested.Value, Nested.DynamicInputVersion, Dependencies));
					}
				}
				const bool bNamed = !Module.InstanceName.IsEmpty() && Module.Asset && !Module.bIsSetParameters;
				FString Call = bNamed ? Entry : FString();
				Structure.Add(MoveTemp(Entry));

				for (const FPlannedInput& Input : Module.Inputs)
				{
					const FString Key = InputDigestKey(Index, Input.Path);
					const FString Value = DigestValue(Input.Value, Input.DynamicInputVersion, Dependencies);
					if (bNamed)
					{
						Call += TEXT("|") + InputPathString(Input.Path) + TEXT("=") + Value;
					}
					if (IsStructuralInput(Input))
					{
						Switches.Add(Key + TEXT("=") + Value);
					}
					else
					{
						Digest.Inputs.Add(Key, Value);
					}
				}
				if (bNamed) { Digest.AliasedCalls.Add(HashSourceText(Call)); }
			}
			Digest.Structure = HashSourceText(FString::Join(Structure, TEXT("\n")));
			Digest.Switches = HashSourceText(FString::Join(Switches, TEXT("\n")));
			if (NodeNames != nullptr)
			{
				for (const FName& Name : *NodeNames)
				{
					Digest.NodeNames.Add(Name.ToString());
				}
			}
			return Digest;
		}

		/** The whole of a stack in one line, for the parts that are only ever rebuilt whole. */
		FString DescribeStack(const FStackDigest& Digest)
		{
			TArray<FString> Inputs;
			for (const TPair<FString, FString>& Input : Digest.Inputs)
			{
				Inputs.Add(Input.Key + TEXT("=") + Input.Value);
			}
			Inputs.Sort();
			return Digest.Structure + TEXT("|") + Digest.Switches + TEXT("|") + FString::Join(Inputs, TEXT(","));
		}

		bool HasSelfReference(const FPlannedStack& Stack)
		{
			for (const FPlannedModule& Module : Stack.Modules)
			{
				for (const FPlannedInput& Input : Module.Inputs)
				{
					if (Input.Value.Mode == EInputValueMode::DataInterface
						&& FNiagaraAdapter::ContainsSelfReferenceToken(Input.Value.DataInterfaceJson))
					{
						return true;
					}
				}
				for (const FPlannedSetParameter& Parameter : Module.Parameters)
				{
					if (Parameter.Value.Mode == EInputValueMode::DataInterface
						&& FNiagaraAdapter::ContainsSelfReferenceToken(Parameter.Value.DataInterfaceJson))
					{
						return true;
					}
					for (const FPlannedInput& Nested : Parameter.NestedInputs)
					{
						if (Nested.Value.Mode == EInputValueMode::DataInterface
							&& FNiagaraAdapter::ContainsSelfReferenceToken(Nested.Value.DataInterfaceJson))
						{
							return true;
						}
					}
				}
			}
			return false;
		}

		FString ReadSimTarget(const FString& PropertiesJson)
		{
			TSharedPtr<FJsonObject> Object;
			const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(PropertiesJson);
			FString SimTarget;
			if (!PropertiesJson.IsEmpty() && FJsonSerializer::Deserialize(Reader, Object) && Object.IsValid())
			{
				Object->TryGetStringField(TEXT("SimTarget"), SimTarget);
			}
			return SimTarget;
		}

		FString DescribeParameterDefault(const FNiagaraVariableBase& Variable, int32 Mode, FName Binding,
			const FInputValue& Value, const FDependencySet& Dependencies)
		{
			return FString::Printf(TEXT("%s:%s|%d|%s|%s"), *Variable.GetName().ToString(), *Variable.GetType().GetName(),
				Mode, *Binding.ToString(), *DigestValue(Value, FGuid(), Dependencies));
		}

		/** Look at the live parent link, never the baseline the pending write would install.
		 * A local addition is absent from the parent's version or its last merged snapshot.
		 */
		bool IsInheritedEvent(const FVersionedNiagaraEmitterData& Data, const FNiagaraEventScriptProperties& Existing,
			const FPlannedEmitter* Requested, const FEmitterDigest* Previous)
		{
			const FVersionedNiagaraEmitter Parent = Data.GetParent();
			const FVersionedNiagaraEmitter Snapshot = Data.GetParentAtLastMerge();
			if (!Parent.Emitter || !Parent.Version.IsValid() || !Snapshot.Emitter || Snapshot.Version != Parent.Version)
			{
				return false;
			}
			const bool bStillInherits = Requested && Requested->Parent == Parent.Emitter
				&& Requested->ParentVersion == Parent.Version;
			const bool bWasInherited = Previous && Previous->Parent.StartsWith(
				Parent.Emitter->GetPathName() + TEXT("@") + Parent.Version.ToString() + TEXT("#"));
			if (!bStillInherits && !bWasInherited) { return false; }
			auto Matches = [&](const FVersionedNiagaraEmitterData* Base)
			{
				if (!Base) { return false; }
				const FNiagaraEventScriptProperties* Match = nullptr;
				for (const auto& Event : Base->EventHandlerScriptProps)
				{
					if (!Event.Script || Event.Script->GetUsageId() != Existing.Script->GetUsageId()) { continue; }
					if (Match) { return false; }
					Match = &Event;
				}
				return Match && Match->Script->GetUsage() == ENiagaraScriptUsage::ParticleEventScript
					&& Match->SourceEmitterID == Existing.SourceEmitterID && Match->SourceEventName == Existing.SourceEventName
					&& Match->ExecutionMode == Existing.ExecutionMode && Match->SpawnNumber == Existing.SpawnNumber
					&& Match->MaxEventsPerFrame == Existing.MaxEventsPerFrame && Match->MinSpawnNumber == Existing.MinSpawnNumber
					&& Match->bRandomSpawnNumber == Existing.bRandomSpawnNumber
					&& Match->UpdateAttributeInitialValues == Existing.UpdateAttributeInitialValues;
			};
			// DisableVersioning assigns the duplicate a new internal version guid.
			// The snapshot link above, not the clone's own version, identifies its source.
			const auto* ParentData = Parent.GetEmitterData();
			return ParentData && ParentData->Version.VersionGuid == Parent.Version
				&& Matches(ParentData) && Matches(Snapshot.GetEmitterData());
		}

		bool DigestOwnsEvent(const FEmitterDigest& Previous, int32 Version, const FGuid& Id)
		{
			const FName Usage = FNiagaraAdapter::ScriptNameForStack(EStackKind::EventHandler);
			if (Version == 1)
			{
				// Version 1 had exactly one generated zero-id slot. A stamp alone
				// never implies that the source declared an event in that slot.
				return !Id.IsValid() && Previous.AuxNodeNames.Contains(TEXT("event0|") + Usage.ToString());
			}
			const FString Prefix = MakeEventStackKey(Id, Usage) + TEXT("|");
			for (const auto& Pair : Previous.AuxNodeNames)
			{
				if (Pair.Key.StartsWith(Prefix)) { return true; }
			}
			return false;
		}

		bool CheckEventOwnership(UNiagaraSystem* System, const FPlan& Plan, const FString& SourcePath,
			FDiagnosticSink& Diagnostics)
		{
			FProvenanceStamp Stamp;
			FPlanDigest Previous;
			bool bCheckedStamp = false;
			bool bSameSource = false;
			bool bHasDigest = false;
			for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
			{
				const auto* Data = Handle.GetEmitterData();
				if (!Data || Data->EventHandlerScriptProps.IsEmpty()) { continue; }
				FString Reason;
				if (!FNiagaraAdapter::ValidateEventScripts(*Data, Reason))
				{
					Diagnostics.Error(TEXT("DFX5204"), FSourceLocation(), FString::Printf(
						TEXT("Cannot open the event group of '%s'. %s"), *Handle.GetName().ToString(), *Reason));
					return false;
				}
				if (!bCheckedStamp)
				{
					bCheckedStamp = true;
					const bool bStamped = FProvenance::Read(System, Stamp);
					// A rootless stamp stores only a leaf name. It cannot establish
					// ownership of an arbitrary external file in another directory.
					bSameSource = !bStamped || (FProvenance::IsSourceLocationCurrent(System, SourcePath)
						&& (!Stamp.SourceRoot.IsEmpty() || FPaths::GetCleanFilename(SourcePath) == SourcePath))
						|| (!Stamp.LegacySourceFullPath.IsEmpty() && !SourcePath.IsEmpty()
							&& FPaths::IsSamePath(Stamp.LegacySourceFullPath, SourcePath));
					bHasDigest = bStamped && bSameSource && !Stamp.PlanDigest.IsEmpty()
						&& FPlanDigest::FromJson(Stamp.PlanDigest, Previous, Reason)
						&& (Previous.Version == 1 || Previous.Version == FPlanDigest::CurrentVersion);
				}
				const FPlannedEmitter* Receiver = Plan.Emitters.FindByPredicate(
					[&](const FPlannedEmitter& Candidate) { return Candidate.Name == Handle.GetName(); });
				const FEmitterDigest* Old = bHasDigest ? Previous.Emitters.Find(Handle.GetName().ToString()) : nullptr;
				TSet<FGuid> Used;
				for (const auto& Event : Data->EventHandlerScriptProps) { Used.Add(Event.Script->GetUsageId()); }

				for (const auto& Existing : Data->EventHandlerScriptProps)
				{
					const FGuid Id = Existing.Script->GetUsageId();
					if (bSameSource && ((Old && DigestOwnsEvent(*Old, Previous.Version, Id))
						|| IsInheritedEvent(*Data, Existing, Receiver, Old))) { continue; }

					// Zero is not a wildcard. In a mixed native group the export assigns
					// this member a free id. Require its original route as well as its id.
					const FGuid Claimed = !Id.IsValid() && Used.Num() > 1 ? FNiagaraAdapter::MixedEventUsageId(Used) : Id;
					if (bSameSource && Receiver && Receiver->EventHandlers.ContainsByPredicate(
						[&](const FPlannedEventHandler& Handler)
						{
							const FEventHandlerSpec& Spec = Handler.Spec;
							if (Spec.UsageId != Claimed) { return false; }
							if (Id.IsValid()) { return true; }
							if (FName(*Spec.Event) != Existing.SourceEventName) { return false; }
							if (!Existing.SourceEmitterID.IsValid()) { return Spec.Source == TEXT("<none>"); }
							for (const FNiagaraEmitterHandle& Source : System->GetEmitterHandles())
							{
								if (Source.GetId() == Existing.SourceEmitterID) { return Source.GetName() == FName(*Spec.Source); }
							}
							return Spec.Source == FString::Printf(TEXT("<unresolved %s>"), *Existing.SourceEmitterID.ToString());
						})) { continue; }

					Diagnostics.Error(TEXT("DFX5203"), Receiver ? Receiver->Location : FSourceLocation(), FString::Printf(
						TEXT("Emitter '%s' contains event '%s' with id %s not owned by this source. Review the original source and export the owning system before replacing its event group."),
						*Handle.GetName().ToString(), *Existing.SourceEventName.ToString(), *Id.ToString()));
					return false;
				}
			}
			return true;
		}

		/** The digest of a plan, with the node names a build recorded for it (none, for a comparison). */
		FPlanDigest ComputePlanDigest(const FPlan& Plan, const FNodeNameTable& NodeNames)
		{
			const FDependencySet& Dependencies = Plan.Dependencies;
			FPlanDigest Digest;
			Digest.GeneratorVersion = FProvenance::GetGeneratorVersion();
			Digest.Backend = GetWriteBackendName();
			Digest.SystemProperties = HashSourceText(Plan.SystemPropertiesJson);

			TArray<FString> UserVariables;
			for (const FPlannedUserVariable& Variable : Plan.UserVariables)
			{
				UserVariables.Add(FString::Printf(TEXT("%s:%s|%s|%s|%s|%s|%d"), *Variable.Name.ToString(),
					*Variable.Type.GetName(), *Variable.Description,
					*DigestValue(Variable.DefaultValue, FGuid(), Dependencies), *Variable.DataInterfaceJson,
					*Variable.GroupPath, Variable.SortPriority));
			}
			Digest.UserVariables = HashSourceText(FString::Join(UserVariables, TEXT("\n")));

			for (const FPlannedStack& Stack : Plan.SystemStacks)
			{
				Digest.bHasSelfReferences |= HasSelfReference(Stack);
				Digest.SystemStacks.Add(Stack.ScriptName.ToString(),
					DigestStack(Stack, Dependencies, NodeNames.Find(SystemStackKey(Stack.ScriptName))));
			}

			for (const FPlannedEmitter& Emitter : Plan.Emitters)
			{
				const FString Name = Emitter.Name.ToString();
				Digest.EmitterOrder.Add(Name);
				FEmitterDigest& Out = Digest.Emitters.Add(Name);

				if (Emitter.Parent != nullptr)
				{
					// The saved hash catches a parent that was edited and saved without a version bump:
					// its new baseline reaches the asset only through a whole-emitter rebuild.
					const UPackage* ParentPackage = Emitter.Parent->GetPackage();
					Out.Parent = Emitter.Parent->GetPathName() + TEXT("@") + Emitter.ParentVersion.ToString()
						+ TEXT("#") + (ParentPackage != nullptr ? LexToString(ParentPackage->GetSavedHash()) : FString());
				}
				Out.Properties = HashSourceText(Emitter.PropertiesJson);
				Out.SimTarget = ReadSimTarget(Emitter.PropertiesJson);

				TArray<FString> Renderers;
				for (const FPlannedRenderer& Renderer : Emitter.Renderers)
				{
					FString Entry = (Renderer.Class != nullptr ? Renderer.Class->GetPathName() : FString())
						+ TEXT("|") + Renderer.PropertiesJson;
					for (const FPlannedBinding& Binding : Renderer.Bindings)
					{
						Entry += TEXT("|") + Binding.PropertyName + TEXT("->") + Binding.Target.ToString();
					}
					Renderers.Add(MoveTemp(Entry));
				}
				Out.Renderers = HashSourceText(FString::Join(Renderers, TEXT("\n")));
				Out.RendererCount = Emitter.Renderers.Num();

				for (const FPlannedStack& Stack : Emitter.Stacks)
				{
					Digest.bHasSelfReferences |= HasSelfReference(Stack);
					Out.Stacks.Add(Stack.ScriptName.ToString(), DigestStack(Stack, Dependencies,
						NodeNames.Find(EmitterStackKey(Emitter.Name, Stack.ScriptName.ToString()))));
				}

				TArray<FString> Handlers;
				for (int32 Index = 0; Index < Emitter.EventHandlers.Num(); ++Index)
				{
					const FPlannedEventHandler& Handler = Emitter.EventHandlers[Index];
					Digest.bHasSelfReferences |= HasSelfReference(Handler.Stack);
					const FString AuxKey = MakeEventStackKey(Handler.Spec.UsageId, Handler.Stack.ScriptName);
					const FStackDigest StackDigest = DigestStack(Handler.Stack, Dependencies,
						NodeNames.Find(EmitterStackKey(Emitter.Name, AuxKey)));
					const FString BodyHash = HashSourceText(DescribeStack(StackDigest));
					Handlers.Add(DescribeEventSpec(Handler.Spec) + TEXT("|") + BodyHash);
					Out.AuxNodeNames.Add(AuxKey + TEXT("|") + BodyHash, StackDigest.NodeNames);
				}
				Out.EventHandlers = HashSourceText(FString::Join(Handlers, TEXT("\n")));

				TArray<FString> Stages;
				for (int32 Index = 0; Index < Emitter.SimulationStages.Num(); ++Index)
				{
					const FPlannedSimulationStage& Stage = Emitter.SimulationStages[Index];
					Digest.bHasSelfReferences |= HasSelfReference(Stage.Stack);
					const FString AuxKey = MakeStageStackKey(Index, Stage.Stack.ScriptName);
					const FStackDigest StackDigest = DigestStack(Stage.Stack, Dependencies,
						NodeNames.Find(EmitterStackKey(Emitter.Name, AuxKey)));
					const FString BodyHash = HashSourceText(DescribeStageSpec(Stage.Spec) + TEXT("|") + DescribeStack(StackDigest));
					Stages.Add(BodyHash);
					Out.AuxNodeNames.Add(TEXT("stage:") + BodyHash, StackDigest.NodeNames);
				}
				Out.SimulationStages = HashSourceText(FString::Join(Stages, TEXT("\n")));

				TArray<FString> Defaults;
				for (const FPlannedParameterDefault& Default : Emitter.ParameterDefaults)
				{
					Defaults.Add(DescribeParameterDefault(Default.Variable, static_cast<int32>(Default.Mode),
						Default.Binding, Default.Value, Dependencies));
				}
				for (const FParameterDefault& Default : Emitter.InheritedParameterDefaults)
				{
					Defaults.Add(TEXT("inherited ") + DescribeParameterDefault(Default.Variable,
						static_cast<int32>(Default.Mode), Default.Binding, Default.Value, Dependencies));
				}
				Out.ParameterDefaults = HashSourceText(FString::Join(Defaults, TEXT("\n")));
			}
			return Digest;
		}

		bool ApplyStack(const FStackAddress& OwnerAddress, const FPlannedStack& Stack,
			FDiagnosticSink& Diagnostics, TMap<FName, FSourceLocation>& OutModuleLocations,
			TArray<FDeferredSelfReference>* OutDeferredSelfRefs = nullptr,
			FDeclaredFacts* OutDeclared = nullptr, TArray<FName>* OutNodeNames = nullptr)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(DFX_ApplyStack);
			bool bOk = true;

			// Pass 1 -- create. Every module is appended with the engine's stack refresh deferred,
			// versions are rebound (graph-level, so they need no refreshed stack), and the stack
			// refreshes once at the end. The per-add refresh this replaces rebuilt every existing
			// module item again for each add -- O(n^2) in stack depth, and the second-largest line
			// of a tree build. Append order is declaration order: every add targets the stack's
			// output node, and ConnectModuleNode treats the unset target index as "append".
			struct FAddedModule
			{
				const FPlannedModule* Planned = nullptr;
				FName Name;
			};
			TArray<FAddedModule> Added;
			Added.Reserve(Stack.Modules.Num());

			const FStackAddress StackAddress = OwnerAddress.WithScript(Stack.ScriptName);
			const bool bBatchRefresh = FNiagaraAdapter::IsBatchAddRefreshEnabled();

			for (const FPlannedModule& Module : Stack.Modules)
			{
				// Between modules, not inside one: the view-model debris each adapter call leaves
				// behind is what grows the process, and one module is a small enough step to hold a
				// ceiling without collecting while a write is half done.
				FNiagaraAdapter::CollectIfHeavy();

				TArray<FString> Errors;
				FName AddedName;

				if (Module.bIsSetParameters)
				{
					TArray<TTuple<FName, FNiagaraTypeDefinition, FInputValue>> Entries;
					Entries.Reserve(Module.Parameters.Num());
					for (const FPlannedSetParameter& Parameter : Module.Parameters)
					{
						Entries.Emplace(Parameter.Name, Parameter.Type, Parameter.Value);
					}

					if (!FNiagaraAdapter::AddSetParametersModule(StackAddress, Entries, AddedName, Errors,
						/*bDeferStackRefresh=*/bBatchRefresh))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5024"), Module.Location, Diagnostics);
						bOk = false;
						continue;
					}
					OutModuleLocations.Add(AddedName, Module.Location);
					Added.Add({&Module, AddedName});
					continue;
				}

				if (!FNiagaraAdapter::AddModule(StackAddress, Module.Asset, AddedName, Errors,
					/*bDeferStackRefresh=*/bBatchRefresh))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5020"), Module.Location, Diagnostics);
					bOk = false;
					continue;
				}
				OutModuleLocations.Add(AddedName, Module.Location);

				// R1b: before any input is written, because the version decides which inputs exist.
				// AddModule always lands on the asset's newest version, so a module the source pinned
				// to an older one is the wrong module until this runs. Resolved from the graph, not
				// the stack, so the deferred refresh is no obstacle.
				if (Module.VersionGuid.IsValid())
				{
					Errors.Reset();
					if (!FNiagaraAdapter::SetModuleScriptVersion(StackAddress.WithModule(AddedName), Module.VersionGuid, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5022"), Module.Location, Diagnostics);
						bOk = false;
						continue;
					}
				}

				// `as <name>`: land the node on the source's name while nothing references the
				// engine-assigned one -- inside the deferred batch is exactly that moment. Every
				// later address (the write pass, module locations, Output.* links) uses the final
				// name.
				if (!Module.InstanceName.IsEmpty() && Module.InstanceName != AddedName.ToString())
				{
					Errors.Reset();
					if (!FNiagaraAdapter::RenameModule(StackAddress.WithModule(AddedName),
						Module.InstanceName, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5020"), Module.Location, Diagnostics);
						bOk = false;
						continue;
					}
					OutModuleLocations.Remove(AddedName);
					AddedName = FName(*Module.InstanceName);
					OutModuleLocations.Add(AddedName, Module.Location);
				}

				Added.Add({&Module, AddedName});
			}

			// The one refresh the deferred adds owe. Without it nothing below can resolve a module.
			if (bBatchRefresh && Added.Num() > 0)
			{
				TArray<FString> Errors;
				if (!FNiagaraAdapter::RefreshScriptStack(StackAddress, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5020"), Added[0].Planned->Location, Diagnostics);
					return false;
				}
			}

			if (OutNodeNames != nullptr)
			{
				for (const FAddedModule& Entry : Added)
				{
					OutNodeNames->Add(Entry.Name);
				}
			}

			// Pass 2 -- write, against the freshly refreshed stack.
			for (const FAddedModule& Entry : Added)
			{
				FNiagaraAdapter::CollectIfHeavy();

				const FPlannedModule& Module = *Entry.Planned;
				const FStackAddress ModuleAddress = StackAddress.WithModule(Entry.Name);
				TArray<FString> Errors;

				if (OutDeclared != nullptr)
				{
					RecordModuleDeclarations(StackAddress, Entry.Name, Module, *OutDeclared);
				}

				if (Module.bIsSetParameters)
				{
					// Only literals and enums ride along on the create call; every other value mode has
					// to be written afterwards, addressing the entry as an input on the new module.
					for (const FPlannedSetParameter& Parameter : Module.Parameters)
					{
						if (Parameter.Value.Mode != EInputValueMode::Literal && Parameter.Value.Mode != EInputValueMode::Enum)
						{
							FPlannedInput AsInput;
							AsInput.Value = Parameter.Value;
							AsInput.DynamicInputVersion = Parameter.DynamicInputVersion;
							AsInput.Location = Parameter.Location;

							Errors.Reset();
							if (!ApplyPlannedInput(ModuleAddress.WithInput(Parameter.Name), AsInput, Errors, OutDeferredSelfRefs))
							{
								ReportAdapterErrors(Errors, TEXT("DFX5025"), Parameter.Location, Diagnostics);
								bOk = false;
								continue;
							}
						}

						for (const FPlannedInput& Nested : Parameter.NestedInputs)
						{
							Errors.Reset();
							if (!ApplyPlannedInput(ModuleAddress.WithInputPath(Nested.Path), Nested, Errors, OutDeferredSelfRefs))
							{
								ReportAdapterErrors(Errors, TEXT("DFX5025"), Nested.Location, Diagnostics);
								bOk = false;
							}
						}
					}
					if (Module.bDisabled)
					{
						Errors.Reset();
						if (!FNiagaraAdapter::SetModuleEnabled(ModuleAddress, false, Errors))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5029"), Module.Location, Diagnostics);
							bOk = false;
						}
					}
					continue;
				}

				// Inputs are written switches-first, then values (see PlanArguments). That order is
				// right for the common case and wrong for one real one: it assumes a static switch is
				// never itself gated. ShapeLocation disproves that -- `UseEndcapsInSurfaceOnlyMode` is
				// a static switch, and what reveals it is `SurfaceOnly`, a plain bool that therefore
				// lands in the *second* pass. The switch was written while still hidden and Niagara
				// refused it, which is one of the four DFX5021 failures on the content packs.
				//
				// Rather than model the gating graph -- which the schema does not expose and which the
				// author is under no obligation to declare in any particular order -- a refused write
				// is simply retried once, after every other input on this module has landed. Whatever
				// gates it has been set by then, whichever pass it was in. A write that fails again is
				// reported with the error from the *second* attempt, so the message describes the state
				// the author can actually see.
				TArray<const FPlannedInput*> Refused;
				for (const FPlannedInput& Input : Module.Inputs)
				{
					Errors.Reset();
					if (!ApplyPlannedInput(ModuleAddress.WithInputPath(Input.Path), Input, Errors, OutDeferredSelfRefs))
					{
						Refused.Add(&Input);
					}
				}

				if (Refused.Num() > 0)
				{
					// The retry has to see the module as it is now, not as the shared edit context
					// last described it. That matters for the gate that is invisible to everyone:
					// Niagara's inline edit conditions are plain bools with no schema flag, so writing
					// one reveals its dependents without anything being able to predict it. Ending the
					// epoch here buys that for the price of a single rebuild per module that needed a
					// retry, instead of a rebuild after every bool write.
					FNiagaraAdapter::EndStructuralEpoch(OwnerAddress.System);

					for (const FPlannedInput* Input : Refused)
					{
						Errors.Reset();
						if (!ApplyPlannedInput(ModuleAddress.WithInputPath(Input->Path), *Input, Errors, OutDeferredSelfRefs))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5021"), Input->Location, Diagnostics);
							bOk = false;
						}
					}
				}

				// Disabling comes last, after every input is written: the inputs are what makes a parked
				// module worth keeping, and Niagara has no reason to preserve them on a module that was
				// switched off before they arrived.
				if (Module.bDisabled)
				{
					Errors.Reset();
					if (!FNiagaraAdapter::SetModuleEnabled(ModuleAddress, /*bEnabled=*/false, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5029"), Module.Location, Diagnostics);
						bOk = false;
					}
				}
			}

			return bOk;
		}

		/**
		 * Every parameter this emitter's stacks read through a link, whatever depth it was written at.
		 *
		 * Set Parameters entries carry their own value and can hang a dynamic input chain below it, so
		 * both lists are walked; NestedInputs is already flattened by the planner, which is why one
		 * level of iteration reaches all of them.
		 */
		void CollectLinkedParameters(const FPlannedEmitter& Emitter, TSet<FNiagaraVariableBase>& OutLinked)
		{
			auto Note = [&OutLinked](const FInputValue& Value)
			{
				if (Value.Mode == EInputValueMode::Linked && Value.LinkedVariable.GetName() != NAME_None)
				{
					OutLinked.Add(Value.LinkedVariable);
				}
			};

			auto NoteStack = [&Note](const FPlannedStack& Stack)
			{
				for (const FPlannedModule& Module : Stack.Modules)
				{
					for (const FPlannedInput& Input : Module.Inputs)
					{
						Note(Input.Value);
					}
					for (const FPlannedSetParameter& Parameter : Module.Parameters)
					{
						Note(Parameter.Value);
						for (const FPlannedInput& Nested : Parameter.NestedInputs)
						{
							Note(Nested.Value);
						}
					}
				}
			};
			for (const FPlannedStack& Stack : Emitter.Stacks) { NoteStack(Stack); }
			for (const FPlannedEventHandler& Handler : Emitter.EventHandlers) { NoteStack(Handler.Stack); }
			for (const FPlannedSimulationStage& Stage : Emitter.SimulationStages) { NoteStack(Stage.Stack); }
		}

		/**
		 * True for the namespaces where a link is a read of a simulation attribute.
		 *
		 * Module. is excluded because UNiagaraGraph::CreateScriptVariableInternal already gives it
		 * Value ("inputs in graphs are intrinsically written to"). User. and Engine. are excluded
		 * because their defaults are not the graph's to decide -- a user parameter is set from outside
		 * the system, and SynchronizeDefaultInputPin marks engine parameters' defaults ignored outright.
		 */
		bool IsAttributeNamespace(const FNiagaraVariableBase& Variable)
		{
			const FString Name = Variable.GetName().ToString();
			return !Name.StartsWith(TEXT("Module."), ESearchCase::CaseSensitive)
				&& !Name.StartsWith(TEXT("User."), ESearchCase::CaseSensitive)
				&& !Name.StartsWith(TEXT("Engine."), ESearchCase::CaseSensitive)
				&& Name.Contains(TEXT("."));
		}

		/**
		 * The emitter's declared `Defaults = { … }`, plus the ones its links imply.
		 *
		 * The implied pass exists because linking a parameter *creates* a graph entry for it, and
		 * CreateScriptVariableInternal gives anything outside the Module namespace
		 * FailIfPreviouslyNotSet. The systems being mirrored have no entry at all for these parameters
		 * -- reading one compiles because an absent mode means the translator falls back to the map-get
		 * node's own default pin -- so a rebuild that adds a Fail entry turns an asset that compiled
		 * into "Variable Particles.MySize was read before being set".
		 *
		 * Value with no value attached is the faithful reproduction of that absence: the same default
		 * pin is read, and the fail check does not run. Where the source did declare a default, that
		 * declaration wins and no implied entry is written for it.
		 */
		bool ApplyParameterDefaults(const FStackAddress& EmitterAddress, const FPlannedEmitter& Emitter,
			const TArray<FParameterDefault>* InheritedDefaults, FDiagnosticSink& Diagnostics)
		{
			// Declared and implied go in separate batches because they fail differently: a `Defaults`
			// entry the source wrote is an instruction, and an entry inferred from a link is a fallback
			// nobody asked for. One batch would have to pick one of those two failure modes for both.
			TArray<FParameterDefault> Declared;
			TSet<FNiagaraVariableBase> DeclaredNames;
			if (InheritedDefaults != nullptr) { Declared = *InheritedDefaults; }

			for (const FPlannedParameterDefault& Default : Emitter.ParameterDefaults)
			{
				FParameterDefault* Existing = Declared.FindByPredicate([&Default](const FParameterDefault& Candidate)
					{ return Candidate.Variable.GetName() == Default.Variable.GetName(); });
				FParameterDefault& Applied = Existing != nullptr ? *Existing : Declared.AddDefaulted_GetRef();
				Applied.Variable = Default.Variable;
				Applied.Mode = Default.Mode;
				Applied.Binding = Default.Binding;
				Applied.Value = Default.Value;
			}
			for (const FParameterDefault& Default : Declared) { DeclaredNames.Add(Default.Variable); }

			TArray<FString> Errors;
			if (!Declared.IsEmpty()
				&& !FNiagaraAdapter::SetParameterDefaults(EmitterAddress, Declared, Errors))
			{
				ReportAdapterErrors(Errors, TEXT("DFX5027"), Emitter.ParameterDefaults.IsEmpty()
					? Emitter.Location : Emitter.ParameterDefaults[0].Location, Diagnostics);
				return false;
			}

			TSet<FNiagaraVariableBase> Linked;
			CollectLinkedParameters(Emitter, Linked);

			TArray<FParameterDefault> Implied;
			for (const FNiagaraVariableBase& Variable : Linked)
			{
				if (DeclaredNames.Contains(Variable) || !IsAttributeNamespace(Variable))
				{
					continue;
				}

				FParameterDefault& Applied = Implied.AddDefaulted_GetRef();
				Applied.Variable = Variable;
				Applied.Mode = FParameterDefault::EMode::Value;
			}

			Errors.Reset();
			if (!Implied.IsEmpty()
				&& !FNiagaraAdapter::SetParameterDefaults(EmitterAddress, Implied, Errors))
			{
				// Not a build error: the links themselves already landed, and all that is lost is the
				// fallback for a read nothing set. Failing here would stop a compile that may well
				// succeed, over a parameter the source never mentioned.
				UE_LOG(LogDreamFX, Verbose, TEXT("emitter '%s': could not relax %d implied parameter default(s): %s"),
					*Emitter.Name.ToString(), Implied.Num(), Errors.Num() > 0 ? *Errors[0] : TEXT("unknown"));
			}

			return true;
		}

		/**
		 * Drops every exposed user parameter the source does not declare.
		 *
		 * Run twice, before the stacks and again after, because the two runs catch different things
		 * and neither catches the other's:
		 *
		 *   * before -- what the *previous* build left behind. A build reuses the asset rather than
		 *     recreating it, so a renamed or retyped parameter would otherwise accumulate: `_ArrowTex`
		 *     ended up present as a `Texture` and a `DI<Texture>` at once.
		 *   * after -- what *this* build created as a side effect. Writing `Bool = User.ShowCaseMode`
		 *     goes through SetLinkedParameterValueForFunctionInput, which calls Graph->AddParameter,
		 *     and that exposes a user parameter the source never declared. Nine of the ten remaining
		 *     L1 mismatches were this, and the pre-stack run could not see any of them -- it had
		 *     already finished by the time the link that creates them was written.
		 *
		 * Matched on name *and* type: that is what RemoveUserVariable is keyed on, and it is what makes
		 * a retype removable at all. Matching on name alone would delete the entry the add loop is
		 * about to write.
		 */
		void PruneUndeclaredUserVariables(UNiagaraSystem* System, const FPlan& Plan)
		{
			TArray<FString> Errors;
			TArray<FUserVariableInfo> Existing;
			if (!FNiagaraAdapter::GetUserVariables(System, Existing, Errors))
			{
				return;
			}

			TSet<TPair<FName, FNiagaraTypeDefinition>> Planned;
			for (const FPlannedUserVariable& Variable : Plan.UserVariables)
			{
				Planned.Add(TPair<FName, FNiagaraTypeDefinition>(Variable.Name, Variable.Type));
			}

			for (const FUserVariableInfo& Stale : Existing)
			{
				// GetUserVariables reports the qualified name (`User.X`) and the plan holds the bare
				// one, which is the same split AddUserVariable already documents.
				FString BareName = Stale.Name.ToString();
				BareName.RemoveFromStart(TEXT("User."), ESearchCase::CaseSensitive);

				if (Planned.Contains(TPair<FName, FNiagaraTypeDefinition>(FName(*BareName), Stale.Type)))
				{
					continue;
				}

				Errors.Reset();
				if (!FNiagaraAdapter::RemoveUserVariable(System, Stale.Name, Stale.Type, Errors))
				{
					// Not fatal. A parameter that will not come off leaves the asset carrying something
					// the source does not describe, which is the state this whole pass is narrowing --
					// failing the build over it would be worse.
					UE_LOG(LogDreamFX, Warning,
						TEXT("Could not remove user parameter '%s' that the source no longer declares: %s"),
						*Stale.Name.ToString(), *FString::Join(Errors, TEXT(" | ")));
				}
			}
		}

		/**
		 * Writes the plan into the system.
		 *
		 * With no scope this is the full rebuild: every declared stack is cleared and built again. With
		 * one, it is the incremental build -- the same code, skipping everything the scope does not
		 * name, so the parts it does touch go through exactly the steps the full rebuild would run.
		 * Either way OutNodeNames ends up holding every stack's node names, which is what the next
		 * build's digest needs.
		 */
		bool ApplyPlan(UNiagaraSystem* System, const FPlan& Plan, FDiagnosticSink& Diagnostics,
			TMap<FName, FSourceLocation>& OutModuleLocations, FDeclaredFacts& OutDeclared, FNodeNameTable& OutNodeNames,
			const FIncrementalScope* Scope = nullptr, FIncrementalReport* Report = nullptr)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(DFX_ApplyPlan);
			// plan-v6 P1. Every write below shares one edit context until something changes the shape
			// of the stack, at which point the next call builds a fresh one. Without this each write
			// built an entire system view model of its own, which made the cost of applying a plan
			// quadratic in its size -- the largest system in this project spent minutes on it.
			FNiagaraAdapter::FWriteScope WriteScope(System);

			// Only source-owned keys may suppress a changed fact. Exclude the defaults seeded for
			// unmentioned extension fields. Module declarations are recorded later inside ApplyStack.
			CollectDeclaredProperties(Plan.SystemPropertiesJson, TEXT("system"), OutDeclared, &Plan.ImplicitSettingResets);

			const FStackAddress SystemAddress(System);
			TArray<FString> Errors;

			TArray<FName> ExistingEmitters;
			if (!FNiagaraAdapter::GetEmitterNames(System, ExistingEmitters, Errors))
			{
				ReportAdapterErrors(Errors, TEXT("DFX5013"), FSourceLocation(), Diagnostics);
				return false;
			}

			TSet<FName> DeclaredEmitters;
			for (const FPlannedEmitter& Emitter : Plan.Emitters)
			{
				DeclaredEmitters.Add(Emitter.Name);
			}

			const bool bFull = Scope == nullptr || Scope->Old == nullptr;
			const FPlanDigest* Old = bFull ? nullptr : Scope->Old;
			auto ChangeOf = [Scope, bFull](FName EmitterName) -> const FEmitterChange*
			{
				return bFull ? nullptr : Scope->FindEmitter(EmitterName);
			};
			// The whole-emitter path: always for the full rebuild, and for an emitter the incremental
			// build adds or rebuilds.
			auto IsWhole = [&ChangeOf, bFull](FName EmitterName)
			{
				if (bFull)
				{
					return true;
				}
				const FEmitterChange* Change = ChangeOf(EmitterName);
				return Change != nullptr && Change->IsWholeEmitter();
			};
			auto StackActionOf = [](const TMap<FString, FStackChange>* Changes, FName ScriptName)
			{
				const FStackChange* Change = Changes != nullptr ? Changes->Find(ScriptName.ToString()) : nullptr;
				return Change != nullptr ? Change->Action : EStackAction::Keep;
			};

			// Resets go first, in one batch, before anything else moves: they address modules by the
			// names the last build gave them, and every one of them is on a stack this build keeps.
			TMap<FString, FValueWork> ValueWork;
			if (!bFull)
			{
				TArray<FStackAddress> Resets;
				for (const FPlannedStack& Stack : Plan.SystemStacks)
				{
					const FStackChange* Change = Scope->FindSystemStack(Stack.ScriptName);
					const FStackDigest* OldStack = Old->SystemStacks.Find(Stack.ScriptName.ToString());
					if (Change != nullptr && Change->Action == EStackAction::Values && OldStack != nullptr)
					{
						FValueWork& Work = ValueWork.Add(SystemStackKey(Stack.ScriptName));
						PlanStackValueWork(SystemAddress.WithScript(Stack.ScriptName), Stack, *Change, *OldStack, Work);
						Resets.Append(Work.Resets);
					}
				}
				for (const FPlannedEmitter& Emitter : Plan.Emitters)
				{
					const FEmitterChange* Change = ChangeOf(Emitter.Name);
					const FEmitterDigest* OldEmitter = Old->Emitters.Find(Emitter.Name.ToString());
					if (Change == nullptr || Change->IsWholeEmitter() || OldEmitter == nullptr)
					{
						continue;
					}
					for (const FPlannedStack& Stack : Emitter.Stacks)
					{
						const FStackChange* StackChange = Change->Stacks.Find(Stack.ScriptName.ToString());
						const FStackDigest* OldStack = OldEmitter->Stacks.Find(Stack.ScriptName.ToString());
						if (StackChange != nullptr && StackChange->Action == EStackAction::Values && OldStack != nullptr)
						{
							FValueWork& Work = ValueWork.Add(EmitterStackKey(Emitter.Name, Stack.ScriptName.ToString()));
							PlanStackValueWork(SystemAddress.WithEmitter(Emitter.Name).WithScript(Stack.ScriptName), Stack,
								*StackChange, *OldStack, Work);
							Resets.Append(Work.Resets);
						}
					}
				}
				if (Resets.Num() > 0)
				{
					Errors.Reset();
					if (!FNiagaraAdapter::ResetInputs(System, Resets, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5021"), FSourceLocation(), Diagnostics);
						return false;
					}
					if (Report != nullptr)
					{
						Report->InputsReset += Resets.Num();
					}
				}
			}

			// --- user parameters -------------------------------------------------------------
			// 4.5's identity contract: user variables are keyed by name so blueprint
			// SetNiagaraVariable* calls survive a rebuild. Existing ones are therefore only removed
			// when the source stopped declaring them; the rest are re-added, which updates in place.
			if (bFull || Scope->bUserVariables)
			{
			TArray<FUserVariableInfo> ExistingUserVariables;
			Errors.Reset();
			if (!FNiagaraAdapter::GetUserVariables(System, ExistingUserVariables, Errors))
			{
				ReportAdapterErrors(Errors, TEXT("DFX5016"), FSourceLocation(), Diagnostics);
				return false;
			}

			TSet<FName> DeclaredUserNames;
			for (const FPlannedUserVariable& Variable : Plan.UserVariables)
			{
				// Read-back reports the qualified form even though the write takes the bare name.
				DeclaredUserNames.Add(FName(*FString::Printf(TEXT("User.%s"), *Variable.Name.ToString())));
			}

			for (const FUserVariableInfo& Existing : ExistingUserVariables)
			{
				if (DeclaredUserNames.Contains(Existing.Name))
				{
					continue;
				}
				Errors.Reset();
				if (!FNiagaraAdapter::RemoveUserVariable(System, Existing.Name, Existing.Type, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5017"), FSourceLocation(), Diagnostics);
					return false;
				}
			}

			// Remove the user parameters the source no longer declares, before adding the ones it does.
			//
			// A build reuses the asset rather than recreating it, so without this the exposed
			// parameters only ever grow: rename one and the old name stays, retype one and both types
			// sit there under the same name. Seen with `_ArrowTex`, which ended up as a `Texture` and a
			// `DI<Texture>` at once. The source is meant to be the whole truth about the asset, and a
			// parameter nobody declares any more is not part of it.
			//
			// Name *and* type, because that is what RemoveUserVariable is keyed on and what makes a
			// retype removable at all -- matching on name alone would delete the entry the loop below
			// is about to add.
			PruneUndeclaredUserVariables(System, Plan);

			for (const FPlannedUserVariable& Variable : Plan.UserVariables)
			{
				Errors.Reset();
				if (!FNiagaraAdapter::AddUserVariable(System, Variable.Name, Variable.Type,
					Variable.Description, Variable.DefaultValue, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5018"), Variable.Location, Diagnostics);
					return false;
				}

				// Second, and only for a data interface: the add above is what allocates the
				// instance, so its configuration cannot travel with the add.
				if (!Variable.DataInterfaceJson.IsEmpty())
				{
					Errors.Reset();
					if (!FNiagaraAdapter::SetUserDataInterfaceProperties(System, Variable.Name,
						Variable.Type, Variable.DataInterfaceJson, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5098"), Variable.Location, Diagnostics);
						return false;
					}
				}
			}

			}

			// Group / SortPriority are applied in FinalizeBuild, after the compile and every
			// parameter sync have settled: the hierarchy rebuild is the last word on organization,
			// and anything the compile's user-parameter sync does to it cannot outlive the build.

			if (!Plan.SystemPropertiesJson.IsEmpty() && (bFull || Scope->bSystemProperties))
			{
				Errors.Reset();
				if (!SettingsRecords::Apply(SystemAddress, /*bSystemScope=*/true, Plan.SystemPropertiesJson, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5019"), FSourceLocation(), Diagnostics);
					return false;
				}
			}

			// Emitters that survive are cleared, not removed and re-added: reusing the handle preserves
			// its GUID, which is what keeps cook diffs and external references stable (plan 4.5).
			for (FName Existing : ExistingEmitters)
			{
				if (DeclaredEmitters.Contains(Existing))
				{
					if (!IsWhole(Existing))
					{
						continue; // The incremental build keeps this emitter's contents.
					}
					const FPlannedEmitter* Planned = Plan.Emitters.FindByPredicate(
						[Existing](const FPlannedEmitter& Candidate) { return Candidate.Name == Existing; });
					if (Planned->Parent) { continue; } // Restored from the parent baseline below.
					FString OldParent;
					FGuid OldVersion;
					Errors.Reset();
					if (!FNiagaraAdapter::GetEmitterParent(SystemAddress.WithEmitter(Existing), OldParent, OldVersion, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5010"), Planned->Location, Diagnostics); return false;
					}
					if (!OldParent.IsEmpty() && !FNiagaraAdapter::ResetEmitterFromParent(System, Existing, nullptr, FGuid(), Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5015"), Planned->Location, Diagnostics); return false;
					}
					if (!ClearEmitter(SystemAddress.WithEmitter(Existing), Diagnostics, FSourceLocation()))
					{
						return false;
					}
				}
				else
				{
					Errors.Reset();
					if (!FNiagaraAdapter::RemoveEmitter(SystemAddress.WithEmitter(Existing), Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5014"), FSourceLocation(), Diagnostics);
						return false;
					}
				}
			}

			// System-scope stacks live on the system itself, addressed with no emitter name. Unlike
			// emitters they always exist and are never added or removed -- only their contents change.
			//
			// Only *declared* stacks are cleared. A brand-new system arrives from CreateNiagaraSystem
			// with SystemState already in SystemUpdate; blanket-clearing would strip it and leave a
			// system that never runs, for every .dfs that does not spell the module out. Declaring a
			// stack is therefore the act of taking ownership of it. An undeclared stack that still holds
			// modules is reported, so the divergence is visible rather than silent.
			for (EStackKind Kind : { EStackKind::SystemSpawn, EStackKind::SystemUpdate })
			{
				const FName ScriptName = FNiagaraAdapter::ScriptNameForStack(Kind);
				const bool bDeclared = Plan.SystemStacks.ContainsByPredicate(
					[ScriptName](const FPlannedStack& Stack) { return Stack.ScriptName == ScriptName; });

				if (bDeclared)
				{
					const EStackAction Action = bFull ? EStackAction::Rebuild
						: StackActionOf(&Scope->SystemStacks, ScriptName);
					if (Action == EStackAction::Rebuild
						&& !ClearStack(SystemAddress, ScriptName, Diagnostics, FSourceLocation()))
					{
						return false;
					}
					continue;
				}

				FScriptStackInfo Existing;
				Errors.Reset();
				if (FNiagaraAdapter::GetScriptStackInfo(SystemAddress.WithScript(ScriptName), Existing, Errors)
					&& Existing.Modules.Num() > 0)
				{
					TArray<FString> ModuleNames;
					for (const FModuleInfo& Module : Existing.Modules)
					{
						ModuleNames.Add(Module.ModuleName.ToString());
					}
					Diagnostics.Info(TEXT("DFX5003"), FSourceLocation(),
						FString::Printf(TEXT("'%s' is not declared in this source, so its existing modules are left as-is: %s"),
							LexStackKind(Kind), *FString::Join(ModuleNames, TEXT(", "))));
				}
			}

			TArray<FDeferredSelfReference> DeferredSelfRefs;

			for (const FPlannedStack& Stack : Plan.SystemStacks)
			{
				const FString Key = SystemStackKey(Stack.ScriptName);
				const EStackAction Action = bFull ? EStackAction::Rebuild
					: StackActionOf(&Scope->SystemStacks, Stack.ScriptName);
				if (Action == EStackAction::Rebuild)
				{
					if (!ApplyStack(SystemAddress, Stack, Diagnostics, OutModuleLocations, &DeferredSelfRefs,
						&OutDeclared, &OutNodeNames.Add(Key)))
					{
						return false;
					}
					if (!bFull && Report != nullptr)
					{
						++Report->StacksRebuilt;
					}
					continue;
				}

				const FStackDigest* OldStack = Old->SystemStacks.Find(Stack.ScriptName.ToString());
				if (OldStack == nullptr || !ApplyKeptStack(SystemAddress, Stack, *OldStack, ValueWork.Find(Key), Diagnostics,
					OutModuleLocations, &DeferredSelfRefs, OutDeclared, OutNodeNames.Add(Key), Report))
				{
					return false;
				}
			}

			for (const FPlannedEmitter& Emitter : Plan.Emitters)
			{
				const bool bWhole = IsWhole(Emitter.Name);
				const FEmitterChange* Change = ChangeOf(Emitter.Name);
				const FEmitterDigest* OldEmitter = bWhole ? nullptr : Old->Emitters.Find(Emitter.Name.ToString());
				if (!bWhole && OldEmitter == nullptr)
				{
					Diagnostics.Error(TEXT("DFX5015"), Emitter.Location, FString::Printf(
						TEXT("Emitter '%s' has no record in the last build's plan."), *Emitter.Name.ToString()));
					return false;
				}
				if (!bFull && bWhole && Report != nullptr)
				{
					++Report->EmittersRebuilt;
				}

				if (!bWhole)
				{
					// Nothing to create or reset: the emitter keeps the handle and contents it has.
				}
				else if (Emitter.Parent)
				{
					Errors.Reset();
					if (!FNiagaraAdapter::ResetEmitterFromParent(System, Emitter.Name, Emitter.Parent, Emitter.ParentVersion, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5015"), Emitter.Location, Diagnostics); return false;
					}
				}
				else if (!ExistingEmitters.Contains(Emitter.Name))
				{
					Errors.Reset();
					if (!FNiagaraAdapter::AddEmitter(System, Emitter.Name, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5015"), Emitter.Location, Diagnostics);
						return false;
					}
				}

				const FStackAddress EmitterAddress = SystemAddress.WithEmitter(Emitter.Name);

				// The emitter half of the declaration index: the settings this source writes, and the
				// renderer properties and `Bind`s it writes. The renderer index is the plan's position
				// because a rebuild clears an emitter's renderers before adding these back, so the
				// order the source declares IS the index the facts report.
				{
					const FString EmitterName = Emitter.Name.ToString();
					const FString EmitterScope = FString::Printf(TEXT("emitter %s"), *EmitterName);
					CollectDeclaredProperties(Emitter.PropertiesJson, EmitterScope, OutDeclared, &Emitter.ImplicitSettingResets);

					// The adapter reports the handle's enabled flag as the fact `enabled`, while the
					// source declares it as the setting that writes `bIsEnabled`.
					if (OutDeclared.Names(EmitterScope, TEXT("bIsEnabled")))
					{
						OutDeclared.Add(EmitterScope, TEXT("enabled"));
					}

					int32 RendererIndex = 0;
					for (const FPlannedRenderer& Renderer : Emitter.Renderers)
					{
						const FString RendererScope = FString::Printf(TEXT("emitter %s renderer %d:%s"),
							*EmitterName, RendererIndex,
							Renderer.Class != nullptr ? *Renderer.Class->GetName() : TEXT("?"));

						CollectDeclaredProperties(Renderer.PropertiesJson, RendererScope, OutDeclared);

						for (const FPlannedBinding& Binding : Renderer.Bindings)
						{
							// `Bind X -> Y` writes the renderer's `<X>Binding` property -- the adapter
							// appends the suffix unless the name already carries it -- and the fact is
							// named for the property, so the declaration has to be spelled that way.
							const FString Property = Binding.PropertyName.EndsWith(TEXT("Binding"), ESearchCase::IgnoreCase)
								? Binding.PropertyName
								: Binding.PropertyName + TEXT("Binding");
							OutDeclared.Add(RendererScope, Property);
						}

						++RendererIndex;
					}
				}

				// Emitter settings go on before the stacks: SimTarget in particular changes which
				// modules and data interfaces are legal, so a GPU emitter must know it is one first.
				if (!Emitter.PropertiesJson.IsEmpty() && (bWhole || (Change != nullptr && Change->bProperties)))
				{
					Errors.Reset();
					if (!SettingsRecords::Apply(EmitterAddress, /*bSystemScope=*/false, Emitter.PropertiesJson, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5026"), Emitter.Location, Diagnostics);
						return false;
					}
				}

				// Before the stacks, because the stacks are what put the parameters back. Clearing a
				// stack does not touch the rapid-iteration constants of the modules it removed, nor
				// of inputs that are simply no longer written, so they accumulate over rebuilds --
				// and an emitter carrying enough of them stops behaving like the same emitter built
				// fresh. Emptying here and letting the rebuild repopulate is what makes an in-place
				// build produce the same asset as a build to a new path. Not fatal: an emitter with
				// residue is the state every build before this one produced.
				if (!Emitter.Parent && bWhole)
				{
					Errors.Reset();
					if (!FNiagaraAdapter::CleanUpStaleParameters(EmitterAddress, Errors))
					{
						UE_LOG(LogDreamFX, Warning, TEXT("emitter '%s': could not clear stale parameters: %s"),
							*Emitter.Name.ToString(), *FString::Join(Errors, TEXT(" | ")));
					}
				}

				// A partial emitter goes through the full rebuild's order for the stacks it rebuilds: clear
				// them all, drop the constants of the modules that just left, then add stack by stack. Adding
				// first would let a re-added module pick up the constant its previous node left behind --
				// a value the full rebuild does not keep.
				if (!bWhole && Change != nullptr && Change->HasStructuralStackChange())
				{
					for (const TPair<FString, FStackChange>& StackChange : Change->Stacks)
					{
						if (StackChange.Value.Action != EStackAction::Rebuild && StackChange.Value.Action != EStackAction::Clear)
						{
							continue;
						}
						if (!ClearStack(EmitterAddress, FName(*StackChange.Key), Diagnostics, Emitter.Location)) { return false; }
						if (Report != nullptr)
						{
							++Report->StacksRebuilt;
						}
					}
					if (!Emitter.Parent)
					{
						Errors.Reset();
						if (!FNiagaraAdapter::CleanUpStaleParameters(EmitterAddress, Errors))
						{
							UE_LOG(LogDreamFX, Warning, TEXT("emitter '%s': could not clear stale parameters: %s"),
								*Emitter.Name.ToString(), *FString::Join(Errors, TEXT(" | ")));
						}
					}
				}

				for (const FPlannedStack& Stack : Emitter.Stacks)
				{
					const FString Key = EmitterStackKey(Emitter.Name, Stack.ScriptName.ToString());
					const EStackAction Action = bWhole ? EStackAction::Rebuild
						: StackActionOf(Change != nullptr ? &Change->Stacks : nullptr, Stack.ScriptName);
					if (Action == EStackAction::Rebuild)
					{
						// The whole-emitter path cleared a parentless emitter in one go above, and a partial
						// one cleared its rebuilt stacks just before; a parented emitter clears each here.
						if (Emitter.Parent && bWhole && !ClearStack(EmitterAddress, Stack.ScriptName, Diagnostics, Stack.Location)) { return false; }
						if (!ApplyStack(EmitterAddress, Stack, Diagnostics, OutModuleLocations, &DeferredSelfRefs,
							&OutDeclared, &OutNodeNames.Add(Key)))
						{
							return false;
						}
						continue;
					}

					const FStackDigest* OldStack = OldEmitter->Stacks.Find(Stack.ScriptName.ToString());
					FStackDigest Reordered;
					if (Action == EStackAction::Reorder && OldStack)
					{
						TArray<FNiagaraAdapter::FModuleMove> Moves;
						for (const FPlannedModule& Module : Stack.Modules)
						{
							Moves.Add(FNiagaraAdapter::FModuleMove{ FName(*Module.InstanceName), Module.Asset,
								Module.VersionGuid, !Module.bDisabled });
							Reordered.NodeNames.Add(Module.InstanceName);
						}
						Errors.Reset();
						if (!FNiagaraAdapter::ReorderModules(EmitterAddress.WithScript(Stack.ScriptName),
							OldStack->NodeNames, Moves, Errors))
						{
							Diagnostics.Error(TEXT("DFX5202"), Stack.Location, FString::Printf(
								TEXT("Cannot reuse the module order in '%s'. %s"), *Stack.ScriptName.ToString(),
								*FString::Join(Errors, TEXT(" | "))));
							return false;
						}
						OldStack = &Reordered;
					}
					if (OldStack == nullptr || !ApplyKeptStack(EmitterAddress, Stack, *OldStack, ValueWork.Find(Key), Diagnostics,
						OutModuleLocations, &DeferredSelfRefs, OutDeclared, OutNodeNames.Add(Key), Report))
					{
						return false;
					}
				}

				const bool bRenderers = bWhole || (Change != nullptr && Change->bRenderers);
				if (!bRenderers)
				{
					continue;
				}

				// Clearing a parentless emitter already took its renderers; a parented one keeps the
				// parent's unless the source declares its own, and an incremental build that rebuilds
				// renderers has cleared nothing yet.
				if ((Emitter.Parent && !Emitter.Renderers.IsEmpty()) || !bWhole)
				{
					FEmitterInfo Info;
					Errors.Reset();
					if (!FNiagaraAdapter::GetEmitterInfo(EmitterAddress, Info, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5010"), Emitter.Location, Diagnostics); return false;
					}
					for (int32 Index = Info.Renderers.Num() - 1; Index >= 0; --Index)
					{
						if (!FNiagaraAdapter::RemoveRenderer(EmitterAddress.WithRenderer(Info.Renderers[Index].Index), Errors))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5012"), Emitter.Location, Diagnostics); return false;
						}
					}
				}
				for (const FPlannedRenderer& Renderer : Emitter.Renderers)
				{
					Errors.Reset();
					int32 RendererIndex = INDEX_NONE;
					if (!FNiagaraAdapter::AddRenderer(EmitterAddress, Renderer.Class, RendererIndex, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5022"), Renderer.Location, Diagnostics);
						return false;
					}

					const FStackAddress RendererAddress = EmitterAddress.WithRenderer(RendererIndex);

					if (!Renderer.PropertiesJson.IsEmpty())
					{
						Errors.Reset();
						if (!FNiagaraAdapter::SetRendererProperties(RendererAddress, Renderer.PropertiesJson, Errors))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5023"), Renderer.Location, Diagnostics);
							return false;
						}
					}

					// A renderer with no material draws nothing and reports nothing, so this cannot be
					// left to chance -- see EnsureRendererMaterial.
					{
						Errors.Reset();
						FString AppliedMaterial;
						bool bStillMissing = false;
						if (!FNiagaraAdapter::EnsureRendererMaterial(RendererAddress, AppliedMaterial, bStillMissing, Errors))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5028"), Renderer.Location, Diagnostics);
							return false;
						}
						if (!AppliedMaterial.IsEmpty())
						{
							Diagnostics.Info(TEXT("DFX5004"), Renderer.Location,
								FString::Printf(TEXT("No Material was set, so the engine default was applied: %s. Write 'Material = \"...\";' to choose your own."),
									*AppliedMaterial));
						}
						else if (bStillMissing)
						{
							Diagnostics.Warning(TEXT("DFX7104"), Renderer.Location,
								TEXT("This renderer has no Material and DreamFX knows no default for its type, so it will not draw. Set 'Material = \"...\";'."));
						}
					}

					// Bindings come after the property blob: SourceMode is a plain property, and it
					// decides how a binding resolves.
					for (const FPlannedBinding& Binding : Renderer.Bindings)
					{
						Errors.Reset();
						if (!FNiagaraAdapter::SetRendererBinding(RendererAddress, Binding.PropertyName,
							Binding.Target, Errors))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5027"), Binding.Location, Diagnostics);
							return false;
						}
					}
				}
			}

			// Emitter order follows the source. Surviving emitters keep their handle (and so their slot) and new
			// ones are appended, which left the system's order drifting away from the text after any edit that
			// inserted an emitter in the middle -- and the handle order is what Niagara falls back on to sort
			// translucent renderers that share a SortOrderHint, so a layer declared "behind" could end up drawn in
			// front. The adapter moves handles rather than recreating them, so their ids survive, and the compile
			// that follows rebuilds the per-index runtime data.
			{
				TArray<FName> Order;
				Order.Reserve(Plan.Emitters.Num());
				for (const FPlannedEmitter& Emitter : Plan.Emitters)
				{
					Order.Add(Emitter.Name);
				}
				Errors.Reset();
				FNiagaraAdapter::ReorderEmitters(System, Order, Errors);
				if (Errors.Num() > 0)
				{
					ReportAdapterErrors(Errors, TEXT("DFX5014"), FSourceLocation(), Diagnostics);
					return false;
				}
			}

			// Deferred self-references land through here once every emitter and renderer they can
			// name exists. The write is the ordinary SetInput with the tokens swapped for the
			// mirror's own subobject paths -- which is the entire trick: emitter handles and renderer
			// positions are the two names that survive the original/mirror boundary, and everything
			// else about the reference is recovered from them on this side.
			auto ResolveSelfReferences = [&System, &Diagnostics](
				const TArray<FDeferredSelfReference>& References) -> bool
			{
				TArray<FString> ResolveErrors;
				for (const FDeferredSelfReference& Deferred : References)
				{
					ResolveErrors.Reset();
					FString ResolvedJson;
					FInputValue Resolved = Deferred.Value;
					if (!FNiagaraAdapter::ResolveSelfReferenceTokens(System, Resolved.DataInterfaceJson,
							ResolvedJson, ResolveErrors))
					{
						ReportAdapterErrors(ResolveErrors, TEXT("DFX5025"), Deferred.Location, Diagnostics);
						return false;
					}
					Resolved.DataInterfaceJson = MoveTemp(ResolvedJson);
					if (!FNiagaraAdapter::SetInput(Deferred.Address, Resolved, ResolveErrors))
					{
						ReportAdapterErrors(ResolveErrors, TEXT("DFX5025"), Deferred.Location, Diagnostics);
						return false;
					}
				}
				return true;
			};

			// One event pass after all handles and renderers exist. Handler ids, not list
			// positions or event names, own each script and its module-name history.
			for (const FPlannedEmitter& Emitter : Plan.Emitters)
			{
				if (Emitter.Parent && Emitter.EventHandlers.IsEmpty()) { continue; }
				const FStackAddress EmitterAddress = SystemAddress.WithEmitter(Emitter.Name);
				const FEmitterDigest* Previous = IsWhole(Emitter.Name) ? nullptr : Old->Emitters.Find(Emitter.Name.ToString());
				const FEmitterChange* Change = ChangeOf(Emitter.Name);
				const bool bWrite = !Previous || (Change && Change->bEventHandlers);
				bool bKeepStacks = Previous != nullptr;
				TArray<FEventHandlerSpec> Specs;
				TArray<const TArray<FString>*> SavedNames;
				for (const FPlannedEventHandler& Handler : Emitter.EventHandlers)
				{
					Specs.Add(Handler.Spec);
					if (Previous)
					{
						const FString Key = MakeEventStackKey(Handler.Spec.UsageId, Handler.Stack.ScriptName)
							+ TEXT("|") + HashSourceText(DescribeStack(DigestStack(Handler.Stack, Plan.Dependencies, nullptr)));
						const TArray<FString>* Names = Previous->AuxNodeNames.Find(Key);
						SavedNames.Add(Names);
						bKeepStacks &= Names && Names->Num() == Handler.Stack.Modules.Num();
					}
				}
				if (!bWrite && !bKeepStacks)
				{
					Diagnostics.Error(TEXT("DFX5031"), Emitter.Location, TEXT("Missing previous event stack identity or module names."));
					return false;
				}
				Errors.Reset();
				if (bWrite && !FNiagaraAdapter::ReconcileEventHandlers(EmitterAddress, Specs, bKeepStacks, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5031"), Emitter.Location, Diagnostics);
					return false;
				}

				for (int32 Index = 0; Index < Emitter.EventHandlers.Num(); ++Index)
				{
					const FPlannedEventHandler& Handler = Emitter.EventHandlers[Index];
					const FGuid Id = Handler.Spec.UsageId;
					const FString Key = MakeEventStackKey(Id, Handler.Stack.ScriptName);
					TArray<FName>& Names = OutNodeNames.Add(EmitterStackKey(Emitter.Name, Key));
					if (Handler.Spec.Source.StartsWith(TEXT("<unresolved ")))
					{
						Diagnostics.Warning(TEXT("DFX5036"), Handler.Location, FString::Printf(
							TEXT("OnEvent source '%s' is an id no emitter in this system answers to, so this handler never fires. Point it at the emitter that raises the event, or delete the handler."),
							*Handler.Spec.Source));
					}
					if (bKeepStacks)
					{
						RecordKeptAuxStack(EmitterAddress, Handler.Stack, SavedNames[Index], OutModuleLocations, OutDeclared, Names);
						continue;
					}
					Errors.Reset();
					if (!FNiagaraAdapter::RekeyEventHandler(EmitterAddress, Id, FGuid(), Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5031"), Handler.Location, Diagnostics);
						return false;
					}
					// Resolve deferred inputs before the zero slot can name another handler.
					// Restore the durable id even on a failed write so a retry is addressable.
					TArray<FDeferredSelfReference> References;
					const bool bWritten = ApplyStack(EmitterAddress, Handler.Stack, Diagnostics, OutModuleLocations,
						&References, &OutDeclared, &Names) && ResolveSelfReferences(References);
					if (!FNiagaraAdapter::RekeyEventHandler(EmitterAddress, FGuid(), Id, Errors))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5031"), Handler.Location, Diagnostics);
						return false;
					}
					if (!bWritten) { return false; }
				}
			}

			// Stages use their own zero slot, with the same scoped self-reference rule.
			for (const FPlannedEmitter& Emitter : Plan.Emitters)
			{
				const FStackAddress EmitterAddress = SystemAddress.WithEmitter(Emitter.Name);

				if (!IsWhole(Emitter.Name))
				{
					const FEmitterDigest* Previous = Old->Emitters.Find(Emitter.Name.ToString());
					const FEmitterChange* Change = ChangeOf(Emitter.Name);
					const bool bChanged = Change && Change->bSimulationStages;
					int32 OldCount = 0;
					if (Previous)
					{
						for (const auto& Pair : Previous->AuxNodeNames)
						{
							if (Pair.Key.StartsWith(TEXT("stage:"))) { ++OldCount; }
						}
					}
					bool bReuse = Previous && OldCount == Emitter.SimulationStages.Num();
					TArray<FName> Order;
					TArray<const TArray<FString>*> SavedNames;
					for (const FPlannedSimulationStage& Stage : Emitter.SimulationStages)
					{
						if (!bReuse) { break; }
						const FString Key = TEXT("stage:") + HashSourceText(DescribeStageSpec(Stage.Spec) + TEXT("|")
							+ DescribeStack(DigestStack(Stage.Stack, Plan.Dependencies, nullptr)));
						const TArray<FString>* Names = Previous->AuxNodeNames.Find(Key);
						bReuse = Names && Names->Num() == Stage.Stack.Modules.Num();
						Order.Add(FName(*Stage.Spec.Name));
						SavedNames.Add(Names);
					}
					if (!bChanged && !bReuse)
					{
						Diagnostics.Error(TEXT("DFX5032"), Emitter.Location, TEXT("Missing previous stage identity or module names."));
						return false;
					}
					if (bReuse)
					{
						Errors.Reset();
						if (bChanged && !FNiagaraAdapter::ReorderSimulationStages(EmitterAddress, Order, Errors))
						{
							ReportAdapterErrors(Errors, TEXT("DFX5032"), Emitter.Location, Diagnostics);
							return false;
						}
						for (int32 Index = 0; Index < Emitter.SimulationStages.Num(); ++Index)
						{
							const FPlannedStack& Stack = Emitter.SimulationStages[Index].Stack;
							const FString Key = MakeStageStackKey(Index, Stack.ScriptName);
							RecordKeptAuxStack(EmitterAddress, Stack, SavedNames[Index], OutModuleLocations, OutDeclared,
								OutNodeNames.Add(EmitterStackKey(Emitter.Name, Key)));
						}
						continue;
					}
				}

				// Read off the live emitter rather than the source Settings: a `from` emitter can be
				// GPU without this .dfs ever saying so. Niagara's own complaint for a CPU stage is a
				// compile error naming no source line; this one names the emitter and the fix.
				if (Emitter.SimulationStages.Num() > 0)
				{
					FString PropertiesJson;
					Errors.Reset();
					if (FNiagaraAdapter::GetEmitterProperties(EmitterAddress, PropertiesJson, Errors)
						&& !PropertiesJson.Contains(TEXT("GPUComputeSim")))
					{
						Diagnostics.Error(TEXT("DFX5033"), Emitter.SimulationStages[0].Location,
							FString::Printf(TEXT("Emitter '%s' declares Stage blocks but simulates on the CPU. Simulation stages are a GPU feature: set `SimTarget = GPU` in the emitter's Settings."),
								*Emitter.Name.ToString()));
						return false;
					}
				}

				for (int32 StageIndex = 0; StageIndex < Emitter.SimulationStages.Num(); ++StageIndex)
				{
					const FPlannedSimulationStage& Stage = Emitter.SimulationStages[StageIndex];
					Errors.Reset();
					FGuid RestoreId;
					if (!FNiagaraAdapter::BeginSimulationStageEdit(EmitterAddress, Stage.Spec,
						StageIndex, Errors, &RestoreId))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5032"), Stage.Location, Diagnostics);
						return false;
					}

					// Always close the edit, including failed clears, module writes
					// and deferred bindings. Only a complete stack may apply settings.
					Errors.Reset();
					bool bWritten = FNiagaraAdapter::ClearScriptStack(
						EmitterAddress.WithScript(Stage.Stack.ScriptName), Errors);
					if (!bWritten) { ReportAdapterErrors(Errors, TEXT("DFX5032"), Stage.Location, Diagnostics); }
					TArray<FDeferredSelfReference> StageSelfRefs;
					bWritten = bWritten && ApplyStack(EmitterAddress, Stage.Stack, Diagnostics, OutModuleLocations,
						&StageSelfRefs, &OutDeclared,
						&OutNodeNames.Add(EmitterStackKey(Emitter.Name, MakeStageStackKey(StageIndex, Stage.Stack.ScriptName))))
						&& ResolveSelfReferences(StageSelfRefs);

					Errors.Reset();
					if (!FNiagaraAdapter::EndSimulationStageEdit(EmitterAddress, Stage.Spec, Errors, RestoreId, bWritten))
					{
						ReportAdapterErrors(Errors, TEXT("DFX5032"), Stage.Location, Diagnostics);
						return false;
					}
					if (!bWritten) { return false; }
				}

				TArray<FName> DeclaredNames;
				if (Emitter.Parent && Emitter.SimulationStages.IsEmpty()) { continue; }
				for (const FPlannedSimulationStage& Stage : Emitter.SimulationStages)
				{
					DeclaredNames.Add(FName(*Stage.Spec.Name));
				}
				int32 RemovedCount = 0;
				Errors.Reset();
				if (!FNiagaraAdapter::RemoveUndeclaredSimulationStages(EmitterAddress, DeclaredNames,
					RemovedCount, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5032"), Emitter.Location, Diagnostics);
					return false;
				}
			}

			if (!ResolveSelfReferences(DeferredSelfRefs))
			{
				return false;
			}

			// Every link write sets its graph parameter's default mode, including writes in event
			// handlers and simulation stages. Restore native defaults and apply explicit overrides
			// only after ALL stacks have finished; an inferred fallback must not replace a binding
			// inherited from the parent.
			for (const FPlannedEmitter& Emitter : Plan.Emitters)
			{
				// Every write into an emitter can move a parameter's default mode, so any emitter the
				// incremental build touched gets the pass; one it left alone still has last build's.
				if (!bFull && ChangeOf(Emitter.Name) == nullptr)
				{
					continue;
				}
				if (!ApplyParameterDefaults(SystemAddress.WithEmitter(Emitter.Name), Emitter,
					&Emitter.InheritedParameterDefaults, Diagnostics))
				{
					return false;
				}
			}

			// Again, now that the stacks and renderers have run: writing a link to `User.X` exposes X
			// whether the source declared it or not, so this is the only point at which those are
			// visible to be dropped.
			PruneUndeclaredUserVariables(System, Plan);

			return true;
		}

		/**
		 * Maps Niagara's own diagnostics back onto source positions.
		 *
		 * Compile events only carry emitter + script, so they land on the stack's opening line. Stack
		 * issues also carry a module name, which resolves to the exact statement.
		 */
		void ReportNiagaraDiagnostics(UNiagaraSystem* System, const FCompileStateInfo& CompileState,
			const FPlan& Plan, const TMap<FName, FSourceLocation>& ModuleLocations, FDiagnosticSink& Diagnostics)
		{
			auto FindStackLocation = [&Plan](FName EmitterName, FName ScriptName) -> FSourceLocation
			{
				const TArray<FPlannedStack>* Stacks = &Plan.SystemStacks;
				if (EmitterName != NAME_None)
				{
					const FPlannedEmitter* Emitter = Plan.Emitters.FindByPredicate(
						[EmitterName](const FPlannedEmitter& Candidate) { return Candidate.Name == EmitterName; });
					if (Emitter == nullptr)
					{
						return FSourceLocation();
					}
					Stacks = &Emitter->Stacks;
				}
				const FPlannedStack* Stack = Stacks->FindByPredicate(
					[ScriptName](const FPlannedStack& Candidate) { return Candidate.ScriptName == ScriptName; });
				return Stack ? Stack->Location : FSourceLocation();
			};

			for (const FCompileEventInfo& Event : CompileState.Events)
			{
				if (Event.Severity < 2)
				{
					continue; // Log / Display are noise in a build report.
				}

				const FSourceLocation Location = FindStackLocation(Event.EmitterName, Event.ScriptName);
				const FString Where = Event.EmitterName != NAME_None
					? FString::Printf(TEXT("%s / %s"), *Event.EmitterName.ToString(), *Event.ScriptName.ToString())
					: Event.ScriptName.ToString();
				const FString Message = FString::Printf(TEXT("Niagara compile (%s): %s%s"),
					*Where, *Event.Message,
					Event.bFromDependency ? TEXT(" [raised by a dependency script]") : TEXT(""));

				if (Event.Severity >= 3)
				{
					Diagnostics.Error(TEXT("DFX6001"), Location, Message);

#if !DREAMFX_HAS_NIAGARA_FAST_EDIT
					// This used to say the stock API had no way to write a default mode. It has: the
					// graph's script variable is reachable and its DefaultMode is public, so defaults
					// land on this engine too. What is left is a parameter that no link write ever
					// created, because nothing in the source writes it.
					//
					// It then said that meant the *asset* did not write it either, and named
					// NS_Spawn_Ground_Root as an effect with a scale of zero drawing nothing. That was
					// wrong twice over, and worth spelling out because the shape recurs: the source is
					// this exporter's output, so reading "the text has no writer" as "the asset has no
					// writer" uses the lossy step as evidence about what went into it. The asset did
					// write it. The export had dropped a static switch several stacks away, and the
					// name in the error had nothing to do with the name of what was lost.
					//
					// Fixed at the source of the loss -- see the note on switches in
					// DreamFXDecompiler.cpp -- so an export produced by this build should not reach
					// here for that reason. If it still does, read the message literally: some read
					// really does precede every write, and the fix is in the source's ordering.
					//
					// Matched on the message text, which is localised -- hence both spellings. Missing
					// the match costs an explanation, never a diagnosis, so a loose match is the right
					// trade here.
					if (Event.Message.Contains(TEXT("read before being set"))
						|| Event.Message.Contains(TEXT("在设置之前被读取")))
					{
						Diagnostics.Info(TEXT("DFX6007"), Location,
							TEXT("Nothing in this source writes that parameter, so there is no graph parameter for a default to sit on and Niagara refuses the read. Check the asset before the effect: the decompiler drops any module input whose value matches a freshly probed module, and a value the author set that happens to equal the default is dropped with them -- NS_Spawn_Ground_Root reads Particles.MySize and builds clean once the suppressed writes are exported, so its text was missing a write its asset had. If the source really is the whole story, write the parameter before whatever reads it -- for an 'Emitter.<Module>.<Output>' name, move the module that produces it ahead of its readers -- or drop the read. Building on an engine with the MoonEngine additions makes the message go away by supplying the type's zero, which is not the same as making the effect work."));
					}
#endif
				}
				else
				{
					Diagnostics.Warning(TEXT("DFX6002"), Location, Message);
				}
			}

			// Stack issues are an editor-only extra: reading them needs a Slate-backed view model, so a
			// headless build reports compile events alone. Those carry the errors that gate CI; stack
			// issues mostly add "this input is unset" style hints.
			if (!FNiagaraAdapter::IsStackIssueReadingAvailable())
			{
				return;
			}

			TArray<FStackIssueInfo> Issues;
			TArray<FString> Errors;
			FNiagaraAdapter::GetStackIssues(System, Issues, Errors);

			for (const FStackIssueInfo& Issue : Issues)
			{
				if (Issue.Severity > 1)
				{
					continue; // Info-level stack notes are not build output.
				}

				FSourceLocation Location;
				if (const FSourceLocation* ModuleLocation = ModuleLocations.Find(Issue.ModuleName))
				{
					Location = *ModuleLocation;
				}
				else
				{
					Location = FindStackLocation(Issue.EmitterName, Issue.ScriptName);
				}

				const FString Message = FString::Printf(TEXT("Niagara stack issue at %s: %s%s%s"),
					Issue.DisplayPath.IsEmpty() ? TEXT("<system>") : *Issue.DisplayPath,
					*Issue.ShortDescription,
					Issue.LongDescription.IsEmpty() ? TEXT("") : TEXT(" -- "),
					*Issue.LongDescription);

				if (Issue.Severity == 0)
				{
					Diagnostics.Error(TEXT("DFX6003"), Location, Message);
				}
				else
				{
					Diagnostics.Warning(TEXT("DFX6004"), Location, Message);
				}
			}
		}
	}

	namespace
	{
		/**
		 * plan-v4 V1-4. A source under the decompiled output directory may only build inside the
		 * `Decompiled/` namespace.
		 *
		 * This is what replaced excluding that whole tree from discovery. The exclusion was safe and
		 * silent in the worst way: editing an export and saving did nothing, reported nothing, and
		 * looked exactly like a broken watcher. Now the tree is ordinary source, and the one thing
		 * that must stay impossible -- an export overwriting the third-party asset it was read from --
		 * is impossible because of where its `Name=` points, checked here.
		 *
		 * It fires on exports written before plan-v4, whose `Name=` still names the original. Refusing
		 * them is the migration: re-export, and the file that replaces it is already correct.
		 */
		bool GuardDecompiledNamespace(const FDocument& Document, FDiagnosticSink& Diagnostics)
		{
			if (Document.SourceFilePath.IsEmpty() || !FDreamFXPaths::IsDecompiledExport(Document.SourceFilePath))
			{
				return true;
			}

			FString MountPoint;
			FString MountError;
			if (!FDreamFXPaths::ResolveRootMountPoint(Document.Root, MountPoint, MountError))
			{
				return true; // BuildPlan reports the unresolvable root itself, with the better message
			}

			FString Relative = Document.Name;
			Relative.RemoveFromStart(TEXT("/"));

			if (FDreamFXPaths::IsDecompiledNamespaceAsset(MountPoint / Relative))
			{
				return true;
			}

			Diagnostics.Error(TEXT("DFX8013"), Document.HeaderLocation, FString::Printf(
				TEXT("This file sits in the decompiled output directory but Name=\"%s\" builds '%s', outside the '%s/' namespace. That would overwrite the asset it was exported from. Re-export it, or move the file out of the decompiled tree to keep this name."),
				*Document.Name, *(MountPoint / Relative), FDreamFXPaths::DecompiledNamespace));
			return false;
		}
	}

	bool RenderSettingSource(const FString& SettingName, bool bSystemScope, const FString& PropertiesJson,
		FString& OutSource, FString& OutWhy)
	{
		OutSource.Reset();
		OutWhy.Reset();

		// The same registry the plan side writes through. A settings key that is not in them is one
		// the build would reject as unknown (DFX3020), so refusing here is not a limitation of the
		// read path -- it is the same contract.
		const FSettingMapping* Mapping = FindSettingMapping(SettingName, bSystemScope);
		if (!Mapping || !Mapping->CanExport() || !Mapping->CanGenerate())
		{
			TArray<FString> Available;
			const TArrayView<const FSettingMapping> Mappings = GetSettingMappings(bSystemScope);
			for (const FSettingMapping& Candidate : Mappings)
			{
				if (Candidate.CanGenerate()) { Available.Add(Candidate.SourceName); }
			}
			OutWhy = FString::Printf(TEXT("'%s' is not a setting the %s block writes (it writes: %s)"),
				*SettingName, bSystemScope ? TEXT("system") : TEXT("emitter"),
				*FString::Join(Available, TEXT(", ")));
			return false;
		}

		TSharedPtr<FJsonObject> Properties;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(PropertiesJson);
		if (!FJsonSerializer::Deserialize(Reader, Properties) || !Properties.IsValid())
		{
			OutWhy = TEXT("the asset's settings could not be read");
			return false;
		}

		const TSharedPtr<FJsonValue> Value = Mapping->Read(Properties);
		if (!Value.IsValid())
		{
			OutWhy = FString::Printf(TEXT("the asset holds no '%s' property"), Mapping->PropertyName);
			return false;
		}

		return Mapping->RenderValue(Value, OutSource, OutWhy);
	}

	TSharedPtr<FJsonValue> FindSettingJson(const FString& SettingName, bool bSystemScope,
		const TSharedPtr<FJsonObject>& PropertiesJson)
	{
		const FSettingMapping* Mapping = FindSettingMapping(SettingName, bSystemScope);
		return Mapping && Mapping->CanExport() && Mapping->CanGenerate() ? Mapping->Read(PropertiesJson) : nullptr;
	}

	bool LowerDeclaredPropertyToJson(const FPropertyEntry& Property, bool bSystemScope,
		const FString& DefaultRoot, const UClass* RendererClass, TSharedPtr<FJsonValue>& OutJson)
	{
		OutJson.Reset();
		if (!Property.Value.IsValid())
		{
			return false;
		}

		// A scratch sink, and deliberately: the caller has already parsed and planned this file, so a
		// failure here is not news -- it is this function saying "not a value I can put in JSON".
		FDiagnosticSink Scratch;

		if (RendererClass != nullptr)
		{
			TSharedPtr<FJsonValue> Json;
			if (!ValueToJson(*Property.Value, DefaultRoot, Property.Name, Scratch, Json) || !Json.IsValid())
			{
				return false;
			}

			// The same wrapping `PlanRenderer` applies: `Meshes = ["/Engine/..."]` is an array of
			// strings in source and an array of element structs in the asset, and the comparison has
			// to happen on the asset's side of that conversion or every mesh renderer reads as
			// changed forever.
			if (Json->Type == EJson::Array)
			{
				FString ReferenceField;
				FString ElementDefaultsJson;
				TArray<FString> ReferenceErrors;
				if (FNiagaraAdapter::GetArrayElementReferenceField(
					RendererClass, Property.Name, ReferenceField, ElementDefaultsJson, ReferenceErrors))
				{
					TArray<TSharedPtr<FJsonValue>> Wrapped;
					bool bAllStrings = true;
					for (const TSharedPtr<FJsonValue>& Element : Json->AsArray())
					{
						if (!Element.IsValid() || Element->Type != EJson::String)
						{
							bAllStrings = false;
							break;
						}
						const TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
						Object->SetField(ReferenceField, Element);
						Wrapped.Add(MakeShared<FJsonValueObject>(Object));
					}
					if (bAllStrings && Wrapped.Num() > 0)
					{
						Json = MakeShared<FJsonValueArray>(Wrapped);
					}
				}
			}

			OutJson = Json;
			return true;
		}

		const FSettingMapping* Mapping = FindSettingMapping(Property.Name, bSystemScope);
		if (!Mapping || !Mapping->CanGenerate())
		{
			return false;
		}

		TSharedPtr<FJsonValue> Json;
		if (Mapping->IsRecord())
		{
			FString RecordError;
			if (!SettingsRecords::Lower(*Mapping, *Property.Value, Json, RecordError)) { return false; }
		}
		else if (Property.Value->Kind == EValueKind::Call && Property.Value->Text.Equals(TEXT("box"), ESearchCase::IgnoreCase))
		{
			if (!BoxCallToJson(*Property.Value, Property.Name, Scratch, Json))
			{
				return false;
			}
		}
		else if (!ValueToJson(*Property.Value, DefaultRoot, Property.Name, Scratch, Json) || !Json.IsValid())
		{
			return false;
		}

		if (Mapping->ValueAliases != nullptr && Json->Type == EJson::String)
		{
			Json = MakeShared<FJsonValueString>(Mapping->ToNativeToken(Json->AsString()));
		}

		FString Reason;
		if (!Mapping->CheckExtensionValue(Json, Reason)) { return false; }
		OutJson = Json;
		return true;
	}

	/**
	 * A deferred build between its compile request and its finalize.
	 *
	 * Everything the post-compile tail reads, detached from Generate's locals so a pipelined caller
	 * can hold several of these while their compiles overlap. The strong pointer is the lifetime
	 * guarantee: a mid-pipeline garbage collection (CollectIfHeavy) must not collect a system whose
	 * compile is still on the task pool.
	 */
	struct FPendingBuild
	{
		TStrongObjectPtr<UNiagaraSystem> System;
		FPlan Plan;
		TMap<FName, FSourceLocation> ModuleLocations;
		FSourceLocation HeaderLocation;
		FString SourceFilePath;
		FString SourceHash;
		bool bHasGpuEmitter = false;
		FGenerateOptions Options;
		FCompileValidationReport BeforeCompile;
		bool bSaved = false;
		bool bNewTarget = false;
		bool bGuardEditorPackage = false;

		/** The asset's facts as they were read, before this build's first write to it. */
		FBuildSafetySnapshot PreBuildFacts;
		/** What the source declared, addressed the way those facts are. */
		FDeclaredFacts Declared;

		/** Every stack's node names as this build left them; the next build's digest is made of them. */
		TMap<FString, TArray<FName>> NodeNames;
	};

	namespace
	{
		/** The post-compile tail shared by the synchronous and pipelined paths: wait, report, stamp, save. */
		/**
		 * Puts a refused rebuild's package back the way the disk has it.
		 *
		 * The gate refuses the SAVE, but by then the system in memory holds the rebuild: every write
		 * applied and its package dirty. On a command line that object dies with the process. In an
		 * editor session it is what Save All, autosave and an open Niagara editor see, so leaving it
		 * would let the next ordinary save write exactly what the gate refused. Reloading from disk is
		 * the editor's own revert. A package that was never saved has no disk state to go back to, and
		 * is left as it is.
		 */
		void DiscardRefusedBuild(FPendingBuild& Pending, FDiagnosticSink& Diagnostics)
		{
			UNiagaraSystem* System = Pending.System.Get();
			if (System == nullptr || !GIsEditor || IsRunningCommandlet())
			{
				return;
			}
			UPackage* Package = System->GetOutermost();
			const FString PackageFile = FPackageName::LongPackageNameToFilename(
				Package->GetName(), FPackageName::GetAssetPackageExtension());
			if (!FPaths::FileExists(PackageFile))
			{
				return;
			}

			FString Reason;
			if (!HasCurrentSavedPackage(Package, Reason))
			{
				FProvenance::InvalidateBuild(System);
				Diagnostics.Error(TEXT("DFX5030"), Pending.HeaderLocation,
					FString::Printf(TEXT("Disk revision changed. Preserve both versions and review before saving. %s"), *Reason));
				return;
			}

			// The build's own reference must not keep the discarded object alive past the reload.
			Pending.System.Reset();
			FText Error;
			if (!UPackageTools::ReloadPackages({ Package }, Error, EReloadPackagesInteractionMode::AssumePositive))
			{
				Diagnostics.Warning(TEXT("DFX8018"), Pending.HeaderLocation, FString::Printf(
					TEXT("'%s' was not saved, but its package could not be reloaded from disk (%s). Revert the asset before saving anything else in this session."),
					*Pending.Plan.FullAssetPath, *Error.ToString()));
			}
		}

		bool FinalizeBuild(FPendingBuild& Pending, FDiagnosticSink& Diagnostics)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(DFX_FinalizeBuild);
			UNiagaraSystem* System = Pending.System.Get();

			FCompileStateInfo CompileState;
			TArray<FString> Errors;
			const bool bCompiled = FNiagaraAdapter::WaitAndCollect(System, Pending.bHasGpuEmitter, CompileState, Errors,
				Pending.Options.bStrictGpu, 120.0, &Pending.BeforeCompile);
			if (Pending.Options.CompileReport) { *Pending.Options.CompileReport = CompileState.Validation; }
			ReportAdapterErrors(Errors, TEXT("DFX6000"), Pending.HeaderLocation, Diagnostics);
			ReportNiagaraDiagnostics(System, CompileState, Pending.Plan, Pending.ModuleLocations, Diagnostics);

			if (!bCompiled)
			{
				Diagnostics.Error(TEXT("DFX6005"), Pending.HeaderLocation,
					FString::Printf(TEXT("Niagara compilation of '%s' did not succeed (status %s)."),
						*Pending.Plan.FullAssetPath, *CompileState.StatusName));

				// A failed compile cannot establish what would be lost. Never replace an original,
				// even for a diagnostic dump or a previously confirmed build.
				FString FailedPath;
				if (Pending.Options.bSave && !Pending.Options.bStrictGpu && Pending.Options.ConfirmedLossId.IsEmpty()
					&& !Pending.PreBuildFacts.bCaptured && FParse::Param(FCommandLine::Get(), TEXT("DreamFXSaveFailedBuilds"))
					&& FPackageName::TryConvertLongPackageNameToFilename(System->GetOutermost()->GetName(),
						FailedPath, FPackageName::GetAssetPackageExtension()) && !FPaths::FileExists(FailedPath))
				{
					TArray<FString> SaveErrors;
					if (FNiagaraAdapter::SaveSystem(System, SaveErrors))
					{
						UE_LOG(LogDreamFX, Warning,
							TEXT("Saved the FAILED build of '%s' for inspection (-DreamFXSaveFailedBuilds)."),
							*Pending.Plan.FullAssetPath);
					}
				}
				return false;
			}

			// The compile finishing is not the same claim as the compile having seen this build's
			// writes. This asks the engine's own synchronization test, per script, after the fact --
			// so the next write path that fails to dirty what it wrote fails here, loudly, instead of
			// shipping an asset whose pins say one thing and whose simulation runs another. That
			// asset existed: NE_C ran all-Unset switch branches for days under pins every check
			// agreed with.
			//
			// One legitimate way to be stale after a forced compile: the renderer-binding refresh
			// that must run AFTER compilation (it reads the compiled attribute set) can change which
			// attributes a renderer reports as bound, and the system scripts hash exactly that. So a
			// first stale verdict buys one more round -- compile against the resolved bindings,
			// refresh again (a no-op now), re-judge. A system still stale after converging is the
			// real defect this check exists for.
			// Niagara can leave stale rapid-iteration copies after applying async results.
			// Settle the stores before checking the VM, comparing the asset and stamping it.
			FNiagaraAdapter::ReconcileCompiledInputs(*System, Pending.Declared.DynamicInputs);
			TArray<FString> StaleScripts;
			if (!FNiagaraAdapter::VerifyCompiledStateCurrent(System, StaleScripts))
			{
				UE_LOG(LogDreamFX, Verbose,
					TEXT("'%s': %s stale after the first compile (renderer bindings moved the id); compiling once more."),
					*Pending.Plan.FullAssetPath, *FString::Join(StaleScripts, TEXT(", ")));

				FNiagaraAdapter::RequestCompileAsync(System, /*bForce=*/true);
				FCompileStateInfo SecondState;
				Errors.Reset();
				const bool bRecompiled = FNiagaraAdapter::WaitAndCollect(System, Pending.bHasGpuEmitter, SecondState, Errors,
					Pending.Options.bStrictGpu, 120.0, &Pending.BeforeCompile);
				if (Pending.Options.CompileReport) { *Pending.Options.CompileReport = SecondState.Validation; }
				ReportAdapterErrors(Errors, TEXT("DFX6000"), Pending.HeaderLocation, Diagnostics);
				ReportNiagaraDiagnostics(System, SecondState, Pending.Plan, Pending.ModuleLocations, Diagnostics);
				if (!bRecompiled)
				{
					Diagnostics.Error(TEXT("DFX6005"), Pending.HeaderLocation,
						FString::Printf(TEXT("Niagara recompilation of '%s' did not succeed after resolving renderer bindings (status %s)."),
							*Pending.Plan.FullAssetPath, *SecondState.StatusName));
					return false;
				}

				FNiagaraAdapter::ReconcileCompiledInputs(*System, Pending.Declared.DynamicInputs);
				StaleScripts.Reset();
				if (!FNiagaraAdapter::VerifyCompiledStateCurrent(System, StaleScripts))
				{
					Diagnostics.Error(TEXT("DFX6008"), Pending.HeaderLocation,
						FString::Printf(TEXT("'%s' finished its compile with stale scripts: %s. The compiled VM was not rebuilt from the graphs this build wrote, so the asset would simulate something other than what the source says. This is a DreamFX pipeline defect -- report it with this source file."),
							*Pending.Plan.FullAssetPath, *FString::Join(StaleScripts, TEXT(", "))));
					return false;
				}
			}

			// Group / SortPriority land here, after the compile and every user-parameter sync have
			// settled: the hierarchy rebuild is the last word on organization, and nothing further
			// in the build can reshuffle it. (Writing it earlier in ApplyPlan does not survive the
			// compile's own sync, which reorders the user parameter hierarchy.)
			{
				TArray<FNiagaraAdapter::FUserVariablePlacement> Placements;
				Placements.Reserve(Pending.Plan.UserVariables.Num());
				for (const FPlannedUserVariable& Variable : Pending.Plan.UserVariables)
				{
					FNiagaraAdapter::FUserVariablePlacement& Placement = Placements.AddDefaulted_GetRef();
					Placement.Name = Variable.Name;
					Placement.Type = Variable.Type;
					Placement.GroupPath = Variable.GroupPath;
					Placement.SortPriority = Variable.SortPriority;
				}

				Errors.Reset();
				if (!FNiagaraAdapter::SetUserVariableOrganization(System, Placements, Errors))
				{
					ReportAdapterErrors(Errors, TEXT("DFX5108"), Pending.HeaderLocation, Diagnostics);
					return false;
				}
			}

			if (Pending.Options.bTemplatePreview) { return !Diagnostics.HasErrors(); }

			FProvenanceStamp Stamp;
			FProvenance::SetSourceLocation(Stamp, Pending.SourceFilePath);
			Stamp.SourceHash = Pending.SourceHash;
			Stamp.GeneratorVersion = FProvenance::GetGeneratorVersion();
			Stamp.ModuleDependencies = Pending.Plan.Dependencies.Paths;
			Stamp.ModuleVersions = Pending.Plan.Dependencies.Versions;

			// Check before recording the next baseline. Commandlet preflights stop here, including
			// for a hash hit. Internal previews still build their transient provenance as before.
			FLossReview Review;
			if (Pending.Options.bSave || Pending.Options.bSafetyPreflight)
			{
				if (Diagnostics.HasErrors()
					|| !FBuildSafetyGate::CheckBeforeSave(System, Pending.PreBuildFacts, Pending.Declared,
						Pending.Options, Review, System->GetOutermost()->GetName(), Pending.SourceFilePath,
						Pending.SourceHash, Pending.HeaderLocation, Diagnostics))
				{
					return false;
				}
				if (Pending.Options.bSafetyPreflight) { return !Diagnostics.HasErrors(); }
			}

			// The baseline for the next incremental build, taken last: the system in memory is now
			// exactly what is about to be saved, which is what its facts hash has to describe.
			{
				FPlanDigest Digest = ComputePlanDigest(Pending.Plan, Pending.NodeNames);
				TArray<FString> Facts;
				DescribeSystemFacts(System, Facts);
				Digest.FactsHash = FBuildSafetyGate::HashFacts(Facts);
				Stamp.PlanDigest = Digest.ToJson();
			}

			if (!Review.LossId.IsEmpty())
			{
				TArray<FLossReview::FFile> Current;
				if (!FLossReview::ReadPackage(Review.PackageFile, Current) || Current != Review.Files)
				{
					Diagnostics.Error(TEXT("DFX8018"), Pending.HeaderLocation,
						TEXT("The package changed during backup. Nothing saved. Review again."));
					return false;
				}
			}

			if (Diagnostics.HasErrors()) { return false; }
			FString Conflict;
			if (Pending.bGuardEditorPackage && !HasCurrentSavedPackage(System->GetOutermost(), Conflict))
			{
				Diagnostics.Error(TEXT("DFX5030"), Pending.HeaderLocation, Conflict);
				return false;
			}
			if (Pending.bNewTarget && Pending.Options.bSave && FPackageName::DoesPackageExist(System->GetOutermost()->GetName()))
			{
				Diagnostics.Error(TEXT("DFX5030"), Pending.HeaderLocation,
					TEXT("A package appeared at the new target during generation. Nothing was overwritten."));
				return false;
			}
			FProvenanceStamp Previous;
			const bool bPreviouslyManaged = Pending.Options.bSave && FProvenance::Read(System, Previous);
			FProvenance::Write(System, Stamp);
			if (Pending.Options.bSave)
			{
				Errors.Reset();
				if (!FNiagaraAdapter::SaveSystem(System, Errors))
				{
					// SavePackage needs the new stamp inside the package. On failure the
					// unsaved object must not pass a hash hit or acquire a new source owner.
					if (bPreviouslyManaged)
					{
						FProvenance::Write(System, Previous);
						FProvenance::InvalidateBuild(System);
					}
					else { FProvenance::Clear(System); }
					ReportAdapterErrors(Errors, TEXT("DFX5030"), Pending.HeaderLocation, Diagnostics);
					return false;
				}
				Pending.bSaved = true;
				if (!Review.LossId.IsEmpty() && !Review.RecordSave())
				{
					Diagnostics.Error(TEXT("DFX8018"), Pending.HeaderLocation, FString::Printf(
						TEXT("Package saved but post-save verification failed. Preserve backup at %s."), *Review.Directory));
					return false;
				}
			}

			return !Diagnostics.HasErrors();
		}
	}

	FString FIncrementalReport::ToString() const
	{
		if (!bRequested)
		{
			return TEXT("full rebuild");
		}
		if (!bApplied)
		{
			return FString::Printf(TEXT("full rebuild (%s)"), *FallbackReason);
		}
		return FString::Printf(
			TEXT("incremental: %d emitter(s) and %d stack(s) rebuilt, %d input(s) written, %d reset, %s"),
			EmittersRebuilt, StacksRebuilt, InputsWritten, InputsReset,
			bCompileSkipped ? TEXT("nothing to recompile") : TEXT("scripts recompiled"));
	}

	FGenerateResult FGenerator::GenerateFromFile(const FString& FilePath, const FGenerateOptions& Options,
		FDiagnosticSink& Diagnostics)
	{
		FDocument Document;
		if (!FParser::ParseFile(FilePath, Document, Diagnostics))
		{
			if (Options.CompileReport)
			{
				*Options.CompileReport = FCompileValidationReport();
				Options.CompileReport->bStrictGpu = Options.bStrictGpu;
			}
			return FGenerateResult();
		}
		return Generate(Document, Options, Diagnostics);
	}

	FGenerateResult FGenerator::Generate(const FDocument& InputDocument, const FGenerateOptions& Options,
		FDiagnosticSink& Diagnostics)
	{
		FGenerateResult Result;
		if (Options.CompileReport)
		{
			*Options.CompileReport = FCompileValidationReport();
			Options.CompileReport->bStrictGpu = Options.bStrictGpu;
		}
		Result.Incremental.bRequested = Options.bIncremental;
		FDocument Flattened;
		if (!ResolveSystemInheritance(InputDocument, Flattened, Diagnostics)) { return Result; }
		Diagnostics.SetFile(Flattened.SourceFilePath);

		if (!GuardDecompiledNamespace(Flattened, Diagnostics))
		{
			return Result;
		}

		// Generated DynamicMesh dependencies can save before the system compiles. Keep the
		// strict boundary at a single system until those writes can also be staged.
		if (Options.bStrictGpu && (Flattened.Kind != EDocumentKind::System || !Flattened.DynamicMeshes.IsEmpty()
			|| Options.bVerifyOnly || Options.bIncremental || !Options.ConfirmedLossId.IsEmpty()))
		{
			Diagnostics.Error(TEXT("DFX6005"), Flattened.HeaderLocation,
				TEXT("Strict GPU validation needs one .dfs system without DynamicMesh, verify, incremental or loss approval."));
			return Result;
		}

		// Template previews must never take a path that emits dependencies or
		// modifies an existing system, even when their name already exists.
		if (Options.bTemplatePreview && (Options.bSave || Options.bVerifyOnly || Options.bDeferCompile
			|| Options.bIncremental || Options.bSafetyPreflight || !Options.ConfirmedLossId.IsEmpty()
			|| Flattened.Kind != EDocumentKind::System || !Flattened.DynamicMeshes.IsEmpty()))
		{
			Diagnostics.Error(TEXT("DFX5097"), Flattened.HeaderLocation,
				TEXT("A template preview requires a standalone system and a synchronous, unsaved build."));
			return Result;
		}

		if (!Options.ConfirmedLossId.IsEmpty() && (Flattened.Kind != EDocumentKind::System
			|| !Options.bForce || !Options.bSave || Options.bIncremental || Options.bVerifyOnly || Options.bSafetyPreflight
			|| (!IsRunningCommandlet() && !GIsAutomationTesting) || !Flattened.DynamicMeshes.IsEmpty()))
		{
			// DynamicMesh generates separate module packages before the system gate is reached.
			Diagnostics.Error(TEXT("DFX8018"), Flattened.HeaderLocation,
				TEXT("Confirmation requires a single full system build without generated DynamicMesh module packages."));
			return Result;
		}

		// DynamicMesh blocks lower to parameters, emitters and generated modules
		// (Docs/language/dynamic-mesh.md). The modules are built first: the plan below resolves them by
		// path, the same way it resolves any .dfm the source calls.
		if (Flattened.Kind == EDocumentKind::System && !Flattened.DynamicMeshes.IsEmpty())
		{
			FDynamicMeshLowering Lowering;
			if (!LowerDynamicMeshes(Flattened, FDynamicMeshLowerOptions(), Lowering, Diagnostics))
			{
				return Result;
			}
			if (!BuildDynamicMeshModules(Lowering, Options, Diagnostics))
			{
				Result.bDrifted = Options.bVerifyOnly;
				return Result;
			}
			Flattened = MoveTemp(Lowering.System);
			Diagnostics.SetFile(Flattened.SourceFilePath);
		}
		const FDocument& Document = Flattened;

		if (Document.Kind == EDocumentKind::Module || Document.Kind == EDocumentKind::DynamicInput)
		{
			// Lint first: a .dfm that is internally inconsistent should say so whether or not this build
			// can generate one, and the generator below assumes the linter's invariants hold.
			FLint::Run(Document, Diagnostics);
			if (Diagnostics.HasErrors())
			{
				return Result;
			}

			// plan-v2 W1. Generation exists only where the engine exports a way to put HLSL on a custom
			// node -- MoonEngine, detected by the Build.cs probe. Everywhere else the committed asset is
			// still checked against its source; only the remedy differs.
			const FModuleGenerateResult ModuleResult = FModuleGenerator::IsAvailable()
				? FModuleGenerator::Generate(Document, Options, Diagnostics)
				: FModuleGenerator::CheckWithoutGenerating(Document, Diagnostics);
			Result.bSucceeded = ModuleResult.bSucceeded;
			Result.bSkipped = ModuleResult.bSkipped;
			Result.bDrifted = ModuleResult.bDrifted;
			Result.AssetPath = ModuleResult.AssetPath;
			return Result;
		}

		if (Document.Kind != EDocumentKind::System)
		{
			Diagnostics.Error(TEXT("DFX5097"), Document.HeaderLocation,
				FString::Printf(TEXT("Only System documents can be generated right now; this file declares a %s."),
					LexDocumentKind(Document.Kind)));
			return Result;
		}

		FPreviewHistory PreviewHistory;
		if (Options.bTemplatePreview && !PreviewHistory.Begin())
		{
			Diagnostics.Error(TEXT("DFX5097"), Document.HeaderLocation,
				TEXT("Cannot isolate a transient preview during another editor transaction or package load. Finish the edit and retry."));
			return Result;
		}

		// Lint before planning: its findings are about the source, so they are worth having even when
		// the build goes on to fail for an unrelated reason.
		FLint::Run(Document, Diagnostics);

		const double PlanStartSeconds = FPlatformTime::Seconds();
		TArray<FString> ModuleSearchPaths;
		if (const FPropertyEntry* ModulePaths = Document.FindSetting(TEXT("ModulePaths")))
		{
			if (ModulePaths->Value.IsValid() && ModulePaths->Value->Kind == EValueKind::Array)
			{
				for (const FValuePtr& Element : ModulePaths->Value->Elements)
				{
					if (Element.IsValid() && Element->Kind == EValueKind::String)
					{
						ModuleSearchPaths.Add(Element->Text);
					}
				}
			}
		}

		// Shared with the builds before and after this one: the module index and the probes it makes
		// depend on the Niagara scripts and the search paths, not on the source being built. Held by
		// reference so that a script saved halfway through this build, which drops the cached
		// libraries, does not pull this one out from under it.
		const TSharedRef<FModuleLibrary> SharedModules = FModuleLibraryCache::Get(ModuleSearchPaths);
		FModuleLibrary& Modules = *SharedModules;

		// Everything that can fail happens here, before the asset is touched (plan 4.5).
		FPlan Plan;
		if (!BuildPlan(Document, Modules, Diagnostics, Plan))
		{
			return Result;
		}

		// Logged next to ApplyPlan's own markers so a verbose run shows where each build's time went:
		// everything up to here is reading and probing, everything after it is writing.
		UE_LOG(LogDreamFX, Verbose, TEXT("PHASE BuildPlan end '%s' (%.0f ms)"), *Plan.FullAssetPath,
			(FPlatformTime::Seconds() - PlanStartSeconds) * 1000.0);

		Result.AssetPath = Plan.FullAssetPath;
		if (Options.ClaimedPackages)
		{
			bool bAlreadyClaimed = false;
			Options.ClaimedPackages->Add(FName(*Result.AssetPath), &bAlreadyClaimed);
			if (bAlreadyClaimed)
			{
				Diagnostics.Error(TEXT("DFX8018"), Document.HeaderLocation, FString::Printf(
					TEXT("Multiple sources target '%s' in one build. Refusing the second write."), *Result.AssetPath));
				return Result;
			}
		}

		// LoadPackage/FullyLoad can itself complete an in-memory package's load.
		// Protect the artist's object before entering the adapter as well as before writing.
		const bool bEditorWrite = GIsEditor && !IsRunningCommandlet() && !Options.bVerifyOnly
			&& (Options.bSave || Options.bSafetyPreflight);
		if (bEditorWrite)
		{
			const UPackage* Loaded = FindPackage(nullptr, *(Plan.PackagePath / Plan.AssetName));
			if (Loaded && Loaded->IsDirty())
			{
				Diagnostics.Error(TEXT("DFX5030"), Document.HeaderLocation, FString::Printf(
					TEXT("Refusing to load over unsaved edits on '%s'. Preserve the edits and review again."), *Loaded->GetName()));
				return Result;
			}
		}
		bool bCreated = false;
		TArray<FString> Errors;
		TStrongObjectPtr<UNiagaraSystem> Scratch;
		if (Options.bTemplatePreview)
		{
			Scratch.Reset(NewObject<UNiagaraSystem>(GetTransientPackage(), NAME_None, RF_Transient));
			UNiagaraSystemFactoryNew::InitializeSystem(Scratch.Get(), true);
			bCreated = true;
		}
		UNiagaraSystem* System = Scratch ? Scratch.Get() :
			FNiagaraAdapter::AcquireSystem(Plan.PackagePath, Plan.AssetName, bCreated, Errors);
		if (System == nullptr)
		{
			ReportAdapterErrors(Errors, TEXT("DFX5000"), Document.HeaderLocation, Diagnostics);
			return Result;
		}
		// A regular source owns standard stacks only. Reject before any cache hit, handle
		// removal or inherited-emitter reset can claim a mixed asset.
		if (!bCreated && !Options.bVerifyOnly)
		{
			for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
			{
				if (Handle.GetEmitterMode() != ENiagaraEmitterMode::Standard)
				{
					Diagnostics.Error(TEXT("DFX8017"), Document.HeaderLocation, FString::Printf(
						TEXT("Cannot rebuild '%s' from a regular system source. Emitter '%s' is not a standard stack. Use the stateless inspector and a new target."),
						*Result.AssetPath, *Handle.GetName().ToString()));
					return Result;
				}
			}
		}
		Result.System = System;

		const bool bUpToDate = FProvenance::IsUpToDate(System, Plan.EffectiveSourceHash)
			&& FProvenance::IsSourceLocationCurrent(System, Document.SourceFilePath);

		if (Options.bVerifyOnly)
		{
			FProvenanceStamp Stamp;
			const bool bHasStamp = FProvenance::Read(System, Stamp);
			if (!bHasStamp)
			{
				Diagnostics.Error(TEXT("DFX7001"), Document.HeaderLocation,
					FString::Printf(TEXT("Asset '%s' carries no DreamFX provenance stamp: it was never generated from this source, or it was created by hand."),
						*Plan.FullAssetPath));
				Result.bDrifted = true;
			}
			else if (Stamp.SourceHash != Plan.EffectiveSourceHash)
			{
				Diagnostics.Error(TEXT("DFX7002"), Document.HeaderLocation,
					FString::Printf(TEXT("Asset '%s' is stale: it was generated from a different revision of this source. Run the DreamFX build."),
						*Plan.FullAssetPath));
				Result.bDrifted = true;
			}
			else if (Stamp.GeneratorVersion != FProvenance::GetGeneratorVersion())
			{
				Diagnostics.Warning(TEXT("DFX7003"), Document.HeaderLocation,
					FString::Printf(TEXT("Asset '%s' was generated by DreamFX %s; the current generator is %s. A rebuild is recommended."),
						*Plan.FullAssetPath, *Stamp.GeneratorVersion, FProvenance::GetGeneratorVersion()));
			}

			// R7. The stamp says which version of each module the asset was built against; the planner
			// above has just resolved the same modules as they are now. A difference means the text is
			// unchanged, the asset is unchanged, and the thing they both depend on moved -- the exact
			// failure that is otherwise undetectable, because nothing in the source or the asset says
			// anything about it.
			if (bHasStamp)
			{
				for (const TPair<FString, FString>& Current : Plan.Dependencies.Versions)
				{
					const FString* Recorded = Stamp.ModuleVersions.Find(Current.Key);
					if (Recorded == nullptr)
					{
						// A dependency the stamp never mentioned: either a source edit added it (which
						// the hash check above already caught) or the stamp predates version recording.
						continue;
					}
					if (*Recorded == Current.Value)
					{
						continue;
					}

					FScriptVersion Was;
					FScriptVersion Now;
					FScriptVersion::FromStampString(*Recorded, Was);
					FScriptVersion::FromStampString(Current.Value, Now);

					const FString Message = FString::Printf(
						TEXT("Module '%s' was version %s when '%s' was built and is version %s now. The source did not change, so the asset was built against a different module than the one this build would use. Rebuild to adopt it, or pin the module with '@%s' to have the mismatch reported at the call site."),
						*Current.Key, *Was.ToLabel(), *Plan.FullAssetPath, *Now.ToLabel(), *Was.ToLabel());

					if (Options.bStrictVersions)
					{
						Diagnostics.Error(TEXT("DFX7005"), Document.HeaderLocation, Message);
						Result.bDrifted = true;
					}
					else
					{
						Diagnostics.Warning(TEXT("DFX7005"), Document.HeaderLocation, Message);
					}
				}
			}

			Result.bSucceeded = !Result.bDrifted;
			return Result;
		}

		if (bUpToDate && !Options.bForce && !Options.bSafetyPreflight && !Options.bStrictGpu && !Options.CompileReport)
		{
			Result.bSucceeded = true;
			Result.bSkipped = true;
			return Result;
		}

		if (!bCreated && !CheckEventOwnership(System, Plan, Document.SourceFilePath, Diagnostics)) { return Result; }

		UE_LOG(LogDreamFX, Verbose, TEXT("PHASE ApplyPlan begin '%s'"), *Plan.FullAssetPath);

		// The safety gate's before-side, read here because everything below this line is a mutation.
		// Two cases are deliberately not captured: a verify (nothing is written at all) and a first
		// generation -- a package that did not exist has no earlier content for a rebuild to replace,
		// so there is nothing to lose and nothing to compare against.
		FCompileValidationReport BeforeCompile = FCompileValidationReport::CaptureShaderErrors(*System);
		FBuildSafetySnapshot PreBuildFacts;
		if ((Options.bSave || Options.bSafetyPreflight || Options.bIncremental) && !bCreated)
		{
			PreBuildFacts = FBuildSafetyGate::Capture(System);
		}

		// Whether the asset is exactly what its last build left, so that patching only what the
		// source changed lands on the asset a full rebuild would produce. Every "no" is a full rebuild.
		FPlanDigest OldDigest;
		FIncrementalScope IncrementalScope;
		bool bTryIncremental = false;
		bool bBaselineCompiled = true;
		if (Options.bIncremental)
		{
			FString WhyNot;
			FProvenanceStamp OldStamp;
			if (bCreated)
			{
				WhyNot = TEXT("the asset is new");
			}
			else if (!FProvenance::Read(System, OldStamp) || OldStamp.PlanDigest.IsEmpty())
			{
				WhyNot = TEXT("the asset carries no plan from a previous build");
			}
			else if (!FPlanDigest::FromJson(OldStamp.PlanDigest, OldDigest, WhyNot))
			{
				// WhyNot is set by the parse.
			}
			else if (OldDigest.Version != FPlanDigest::CurrentVersion)
			{
				WhyNot = TEXT("the stored plan has an older format");
			}
			else if (OldDigest.GeneratorVersion != FProvenance::GetGeneratorVersion())
			{
				WhyNot = TEXT("the asset was built by another generator version");
			}
			else if (OldDigest.Backend != GetWriteBackendName())
			{
				WhyNot = TEXT("the asset was built through another write path");
			}
			else if (!PreBuildFacts.bCaptured || FBuildSafetyGate::HashFacts(PreBuildFacts.Facts) != OldDigest.FactsHash)
			{
				WhyNot = TEXT("the asset changed since its last build");
			}
			else
			{
				const FPlanDigest NewDigest = ComputePlanDigest(Plan, FNodeNameTable());
				// The stock engine's write path cannot rebuild part of a system the way the full rebuild
				// does (see DecideIncrementalScope), so there a structural change runs the full rebuild.
				bTryIncremental = DecideIncrementalScope(OldDigest, NewDigest, IncrementalScope, WhyNot,
					/*bCanRebuildSingleStacks=*/DREAMFX_HAS_NIAGARA_FAST_EDIT != 0);
			}

			if (!bTryIncremental)
			{
				Result.Incremental.FallbackReason = WhyNot;
			}
			else
			{
				TArray<FString> StaleScripts;
				bBaselineCompiled = FNiagaraAdapter::VerifyCompiledStateCurrent(System, StaleScripts);
			}
		}

		// Filled by ApplyPlan below, one entry per thing the source names. Without it the gate can
		// still tell a structure it must not compare from one it must, but it cannot tell a value the
		// text meant from a value the text never mentioned -- and that difference is the whole reason
		// it does not refuse ordinary authoring.
		FDeclaredFacts Declared;

		FPendingBuild Pending;
		Pending.System = TStrongObjectPtr<UNiagaraSystem>(System);
		Pending.bNewTarget = bCreated;
		Pending.bGuardEditorPackage = !bCreated && bEditorWrite;
		if (Pending.bGuardEditorPackage)
		{
			// Only a clean, known disk revision can be restored after a failed live build.
			// Commandlet pipelines have no interactive edits. Do not transfer a live rollback
			// obligation across a deferred compile.
			Result.System = nullptr;
			UPackage* Existing = System->GetOutermost();
			FString Conflict;
			if (Options.bDeferCompile || Existing->IsDirty() || !HasCurrentSavedPackage(Existing, Conflict))
			{
				Diagnostics.Error(TEXT("DFX5030"), Document.HeaderLocation, FString::Printf(
					TEXT("Refusing to change '%s'. %s"), *Existing->GetName(),
					Options.bDeferCompile ? TEXT("An editor build must finish synchronously.")
					: Existing->IsDirty() ? TEXT("Preserve the unsaved edits and review again.") : *Conflict));
				return Result;
			}
			Pending.HeaderLocation = Document.HeaderLocation;
			Pending.Plan.FullAssetPath = Plan.FullAssetPath;
		}
		ON_SCOPE_EXIT
		{
			// Runs after the compile-suppression scope and any in-progress stack edits have ended.
			if (Pending.bGuardEditorPackage && !Pending.bSaved) { DiscardRefusedBuild(Pending, Diagnostics); }
		};

		TMap<FName, FSourceLocation> ModuleLocations;
		FNodeNameTable NodeNames;
		{
			// The window holds every structural and value write, and nothing in it needs a compiled
			// result -- so no engine path gets to launch one against the half-built system. The debt
			// this records is paid exactly once, by the wait in FinalizeBuild.
			FNiagaraAdapter::FCompileSuppressionScope SuppressCompiles(System);

			if (bTryIncremental)
			{
				UE_LOG(LogDreamFX, Display, TEXT("'%s': incremental build -- %s"),
					*Plan.FullAssetPath, *IncrementalScope.Describe());
				if (UE_LOG_ACTIVE(LogDreamFX, Verbose))
				{
					auto LogKeys = [](const FString& Where, const FStackChange& Change)
					{
						UE_LOG(LogDreamFX, Verbose, TEXT("    %s: changed [%s] added [%s] removed [%s]"), *Where,
							*FString::Join(Change.Changed, TEXT(", ")), *FString::Join(Change.Added, TEXT(", ")),
							*FString::Join(Change.Removed, TEXT(", ")));
					};
					for (const TPair<FString, FStackChange>& Stack : IncrementalScope.SystemStacks)
					{
						LogKeys(TEXT("system ") + Stack.Key, Stack.Value);
					}
					for (const TPair<FString, FEmitterChange>& Emitter : IncrementalScope.Emitters)
					{
						for (const TPair<FString, FStackChange>& Stack : Emitter.Value.Stacks)
						{
							LogKeys(Emitter.Key + TEXT(" ") + Stack.Key, Stack.Value);
						}
					}
				}

				// Its own sink: if the incremental write fails, the full rebuild below runs from the
				// state it left and reports for itself -- a failure the full rebuild does not share is
				// not the source's to answer for.
				FDiagnosticSink IncrementalDiagnostics;
				IncrementalDiagnostics.SetFile(Document.SourceFilePath);

				if (ApplyPlan(System, Plan, IncrementalDiagnostics, ModuleLocations, Declared, NodeNames,
					&IncrementalScope, &Result.Incremental))
				{
					Diagnostics.Append(IncrementalDiagnostics);
					Result.Incremental.bApplied = true;
				}
				else
				{
					const FDiagnostic* FirstError = IncrementalDiagnostics.GetDiagnostics().FindByPredicate(
						[](const FDiagnostic& Candidate) { return Candidate.Severity == EDiagnosticSeverity::Error; });
					Result.Incremental.FallbackReason = FString::Printf(TEXT("the incremental write failed: %s"),
						FirstError != nullptr ? *FirstError->Format() : TEXT("no error was reported"));
					Result.Incremental.EmittersRebuilt = 0;
					Result.Incremental.StacksRebuilt = 0;
					Result.Incremental.InputsWritten = 0;
					Result.Incremental.InputsReset = 0;
					ModuleLocations.Reset();
					Declared = FDeclaredFacts();
					NodeNames.Reset();
					UE_LOG(LogDreamFX, Display, TEXT("'%s': %s; running the full rebuild."),
						*Plan.FullAssetPath, *Result.Incremental.FallbackReason);
				}
			}
			else if (Options.bIncremental)
			{
				UE_LOG(LogDreamFX, Display, TEXT("'%s': full rebuild (%s)."),
					*Plan.FullAssetPath, *Result.Incremental.FallbackReason);
			}

			if (!Result.Incremental.bApplied
				&& !ApplyPlan(System, Plan, Diagnostics, ModuleLocations, Declared, NodeNames))
			{
				return Result;
			}

			UE_LOG(LogDreamFX, Verbose, TEXT("PHASE ApplyPlan end '%s'"), *Plan.FullAssetPath);

			// Before the compile, because the compile is the first thing that reads them. A curve written
			// through the data-interface JSON path has its keys but not the sample table those keys are
			// baked into, and nothing in that path bakes it (see RefreshCurveLookupTables).
			FNiagaraAdapter::RefreshCurveLookupTables(System);

			UE_LOG(LogDreamFX, Verbose, TEXT("PHASE RefreshCurveLookupTables end '%s'"), *Plan.FullAssetPath);
		}

		if (!PreviewHistory.Finish())
		{
			Diagnostics.Error(TEXT("DFX5097"), Document.HeaderLocation,
				TEXT("Preview lost its editor transaction. Discard the preview and review editor history before retrying."));
			return Result;
		}

		// plan-v2 W4. A GPU emitter's real work is the compute shader, and WaitForCompilationComplete
		// does not wait for it unless asked -- so without this a GPU system's build reports the VM
		// scripts' status and finishes while the shader is still compiling. The gate would pass on a
		// system whose shader had not been built, let alone succeeded.
		bool bHasGpuEmitter = false;
		for (const FNiagaraEmitterHandle& Handle : System->GetEmitterHandles())
		{
			const FVersionedNiagaraEmitterData* Data = Handle.GetEmitterData();
			bHasGpuEmitter |= Data && Data->SimTarget == ENiagaraSimTarget::GPUComputeSim;
		}

		Pending.Plan = MoveTemp(Plan);
		Pending.ModuleLocations = MoveTemp(ModuleLocations);
		Pending.HeaderLocation = Document.HeaderLocation;
		Pending.SourceFilePath = Document.SourceFilePath;
		Pending.SourceHash = Pending.Plan.EffectiveSourceHash;
		Pending.bHasGpuEmitter = bHasGpuEmitter;
		Pending.Options = Options;
		Pending.BeforeCompile = MoveTemp(BeforeCompile);
		Pending.Options.ClaimedPackages = nullptr;
		Pending.PreBuildFacts = MoveTemp(PreBuildFacts);
		Pending.Declared = MoveTemp(Declared);
		Pending.NodeNames = MoveTemp(NodeNames);

		if (Result.Incremental.bApplied)
		{
			// The incremental build patches an asset whose last build already went through the forced
			// compile below and its staleness check, and whose facts have not moved since -- so the
			// desynchronized id/VM pair that forcing exists for cannot be in it. The request is an
			// ordinary one, which compiles only the scripts this build's writes actually reached:
			// values that land on rapid-iteration parameters reach none, and then the request costs a
			// compile-id walk and nothing else. It is issued even then, because it is also what pays
			// the compile debt the suppression window recorded. FinalizeBuild still checks the result
			// and forces a recompile if anything is stale.
			//
			// Unless the asset came in with a stale compiled state: a script whose stored id matches its
			// graph but whose VM is missing reads as up to date to an ordinary request and stays without
			// bytecode, which only a forced compile replaces -- the reason the full rebuild forces, seen
			// here after a refused build left the system in memory.
			TArray<FString> StaleScripts;
			Result.Incremental.bCompileSkipped = System->ShouldUseRapidIterationParameters()
				&& FNiagaraAdapter::VerifyCompiledStateCurrent(System, StaleScripts);
			FNiagaraAdapter::RequestCompileAsync(System, /*bForce=*/!bBaselineCompiled);
		}
		else
		{
			// A rebuild whose writes all landed on values the asset already held raises no change id,
			// and the compile request would then bless whatever VM the asset came in with -- including
			// one compiled before some write path existed. Re-deriving the compile ids from the live
			// graphs costs a hash walk and turns "no write changed anything" from an assumption into a
			// check.
			FNiagaraAdapter::InvalidateCachedCompileIds(System);

			// Issued here for both paths: a pipelined caller overlaps the wait with its next source's
			// generation; the synchronous path pays it in FinalizeBuild immediately below.
			//
			// Forced, because the invalidation above is necessary but not sufficient: a stored id/VM
			// pair can itself be desynchronized -- NE_C's asset carried the correct graph's id over
			// bytecode compiled from the all-Unset switch branches, and no id-level comparison can see
			// that. Forcing re-derives the bytecode too, which overwrites such a pair instead of
			// trusting it. Measured on the system that had it: ~0.85 s forced vs ~0.89 s judged-current.
			FNiagaraAdapter::RequestCompileAsync(System, /*bForce=*/true);
		}

		if (Options.bDeferCompile)
		{
			Result.bSucceeded = !Diagnostics.HasErrors();
			Result.Pending = MakeShared<FPendingBuild>(MoveTemp(Pending));
			return Result;
		}

		Result.bSucceeded = FinalizeBuild(Pending, Diagnostics);
		if (Pending.bSaved) { Result.System = System; }
		return Result;
	}

	bool FGenerator::Finalize(const TSharedPtr<FPendingBuild>& Pending, FDiagnosticSink& Diagnostics)
	{
		if (!Pending.IsValid() || !Pending->System.IsValid())
		{
			Diagnostics.Error(TEXT("DFX6005"), FSourceLocation(), TEXT("Finalize called with no pending build."));
			return false;
		}
		return FinalizeBuild(*Pending, Diagnostics);
	}

	bool FGenerator::IsCompileComplete(const TSharedPtr<FPendingBuild>& Pending)
	{
		return !Pending.IsValid() || FNiagaraAdapter::PumpCompile(Pending->System.Get());
	}
}
