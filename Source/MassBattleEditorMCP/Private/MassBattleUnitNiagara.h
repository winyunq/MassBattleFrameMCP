#pragma once

#include "CoreMinimal.h"

class UNiagaraSystem;
class UStaticMesh;

namespace MassBattleUnitMCP
{
	// Both VAT authoring routes use the same single-part renderer and shader layout.
	UNiagaraSystem* BuildUnitNiagaraSystem(const FString& Folder, const FString& AssetName, UStaticMesh* Mesh,
		UNiagaraSystem* NSTemplate, TArray<UObject*>& Assets);
}
