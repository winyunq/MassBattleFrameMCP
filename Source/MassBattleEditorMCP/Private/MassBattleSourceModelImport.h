#pragma once

#include "CoreMinimal.h"

/** Import a fresh scene without mutating the existing source or its linked unit. */
UClass* ImportMassBattleSourceModel(const FString& Filename, const FString& ParentFolder, FString& OutError);
