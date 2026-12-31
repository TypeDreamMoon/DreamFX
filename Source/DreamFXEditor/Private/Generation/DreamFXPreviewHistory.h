#pragma once

#include "Editor.h"
#include "Editor/Transactor.h"
#include "Misc/ITransaction.h"

namespace UE::DreamFX::Editor
{
	/**
	 * Niagara stack utilities open transactions even when the system is transient.
	 * Group these records and discard only our top-level operation before waiting
	 * for compilation. Cancel restores the previous undo AND redo queues. Never
	 * cancel a nested scope: Unreal may cancel the entire outer transaction.
	 */
	class FPreviewHistory final
	{
	public:
		FPreviewHistory() = default;
		FPreviewHistory(const FPreviewHistory&) = delete;
		FPreviewHistory& operator=(const FPreviewHistory&) = delete;
		~FPreviewHistory() { Finish(); }

		bool Begin()
		{
			if (!IsInGameThread() || GIsTransacting || GUndo) { return false; }
			if (!GEditor || !GEditor->Trans) { return true; }
			if (!GEditor->CanTransact() || GEditor->IsTransactionActive()) { return false; }
			Buffer = GEditor->Trans;
			const int32 Index = GEditor->BeginTransaction(TEXT("DreamFXTransientPreview"),
				NSLOCTEXT("DreamFX", "TransientPreview", "Assemble Niagara preview"), nullptr);
			if (Index != 0 || !GUndo || !GEditor || GEditor->Trans != Buffer.Get()) { return false; }
			const FTransactionContext Active = GUndo->GetContext();
			if (Active.Context != TEXT("DreamFXTransientPreview") || !Active.IsValid()) { return false; }
			Transaction = Active.TransactionId;
			Operation = Active.OperationId;
			return true;
		}

		bool Finish()
		{
			if (!Transaction.IsValid()) { return true; }
			const FGuid Owned = Transaction;
			Transaction.Invalidate();
			if (!GEditor || !Buffer.IsValid() || GEditor->Trans != Buffer.Get() || !GUndo) { return false; }
			const FTransactionContext Active = GUndo->GetContext();
			if (Active.TransactionId != Owned || Active.OperationId != Operation) { return false; }
			GEditor->CancelTransaction(0);
			return !GUndo && GEditor && GEditor->Trans == Buffer.Get() && !GEditor->IsTransactionActive();
		}

	private:
		TWeakObjectPtr<UTransactor> Buffer;
		FGuid Transaction;
		FGuid Operation;
	};
}
