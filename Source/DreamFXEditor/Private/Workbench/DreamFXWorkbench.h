#pragma once

#include "CoreMinimal.h"

class UNiagaraSystem;
class SWindow;

namespace UE::DreamFX::Editor
{
	class FDreamFXWorkbench
	{
	public:
		static TSharedRef<SWindow> Open(UNiagaraSystem* System = nullptr);
		static void Shutdown();
	};
}
