#pragma once

#include "WriteBack/DreamFXPull.h"
#include "WriteBack/DreamFXReviewedSource.h"

namespace UE::DreamFX::Editor
{
	/** A read-only snapshot of one generated system and its on-disk source. */
	struct FPullSelection
	{
		FReviewedSource Source;
		FPullBaseline Baseline;
		FPullResult Preview;
		FDiagnosticSink Diagnostics;

		/** Leaves source, baseline, reports and asset untouched. Structural changes are report-only. */
		bool Read(UNiagaraSystem* System, FString& Error);

		/** Indices refer to Preview.Changes. A successful save invalidates this snapshot. */
		bool Apply(UNiagaraSystem* System, const TSet<int32>& Selected, FString& Backup, FString& Message) const;
	};
}
