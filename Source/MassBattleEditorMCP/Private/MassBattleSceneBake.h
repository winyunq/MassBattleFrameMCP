// Copyright (c) 2025-2026 Winyunq. All rights reserved.
#pragma once

#include "CoreMinimal.h"

class UAnimSequence;
class UMassBattleATTDataAsset;
class UMeshComponent;

struct FMassBattleScenePart
{
	UMeshComponent* Component = nullptr;
	TArray<UAnimSequence*> Clips;
	FTransform Local = FTransform::Identity;
	int32 ParentPart = INDEX_NONE;
	FName ParentBone = NAME_None;
};

namespace MassBattleSceneBake
{
bool BakeSourceScene(UMassBattleATTDataAsset* Data, const TArray<FMassBattleScenePart>& Parts, float Scale, FString& Error);
}
