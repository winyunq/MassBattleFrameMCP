#include "MassBattleSourceModelImport.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/MeshComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/SCS_Node.h"
#include "Engine/SimpleConstructionScript.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "InterchangeManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "PreviewScene.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

UClass* ImportMassBattleSourceModel(const FString& Filename, const FString& ParentFolder, FString& OutError)
{
	// Scene-model support is optional in the runtime. Never fall back to an
	// ordinary Actor that cannot take part in Mass representation.
	UClass* SceneBase = LoadClass<AActor>(nullptr, TEXT("/Script/MassBattle.MassBattleSceneModel"));
	if (!SceneBase)
	{
		OutError = TEXT("source_glb requires the MassBattle scene model runtime.");
		return nullptr;
	}

	// Isolate imported packages from every previous model, including a GLB with
	// the same filename. Do not scan those packages for compatible animations.
	const FString Folder = ParentFolder / TEXT("Models") / (TEXT("Scene_") + FGuid::NewGuid().ToString(EGuidFormats::Digits));
	FPreviewScene ImportWorld{ FPreviewScene::ConstructionValues() };
	TArray<AActor*> Actors;
	TArray<UObject*> Assets;
	UE::Interchange::FScopedSourceData File(Filename);
	FImportAssetParameters Params;
	Params.bIsAutomated = true;
	Params.ImportLevel = ImportWorld.GetWorld()->PersistentLevel;
	Params.OnSceneObjectDoneNative.BindLambda([&Actors](UObject* Object)
	{
		if (AActor* Actor = Cast<AActor>(Object)) Actors.AddUnique(Actor);
	});
	Params.OnAssetsImportDoneNative.BindLambda([&Assets](const TArray<UObject*>& Imported)
	{
		for (UObject* Asset : Imported) Assets.AddUnique(Asset);
	});
	if (!File.GetSourceData() || !UInterchangeManager::GetInterchangeManager().ImportScene(Folder, File.GetSourceData(), Params))
	{
		OutError = TEXT("Interchange failed to import the GLB scene.");
		return nullptr;
	}

	TArray<UActorComponent*> Geometry;
	for (AActor* Actor : Actors)
	{
		for (UMeshComponent* Part : TInlineComponentArray<UMeshComponent*>(Actor))
		{
			// A model replacement carries geometry only. In particular the
			// imported default clip must not start playing in a cleared slot.
			if (USkeletalMeshComponent* Skinned = Cast<USkeletalMeshComponent>(Part))
			{
				Skinned->AnimationData.AnimToPlay = nullptr;
				Skinned->SetAnimInstanceClass(nullptr);
			}
			Geometry.AddUnique(Part);
		}
	}
	if (Geometry.IsEmpty())
	{
		OutError = TEXT("The GLB contains no usable mesh components.");
		return nullptr;
	}

	const FString Name = TEXT("BP_Scene");
	UBlueprint* Scene = FKismetEditorUtilities::CreateBlueprint(SceneBase, CreatePackage(*(Folder / Name)),
		FName(*Name), BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
	if (!Scene || !Scene->SimpleConstructionScript)
	{
		OutError = TEXT("Could not create a scene Blueprint.");
		return nullptr;
	}
	FAssetRegistryModule::AssetCreated(Scene);
	USCS_Node* Origin = Scene->SimpleConstructionScript->CreateNode(USceneComponent::StaticClass(), TEXT("ModelOrigin"));
	Origin->SetParent(SceneBase->GetDefaultObject<AActor>()->GetRootComponent());
	Scene->SimpleConstructionScript->AddNode(Origin);
	// Keep the asset origin and align glTF forward with the unit's local X axis.
	CastChecked<USceneComponent>(Origin->ComponentTemplate)->SetRelativeRotation(FRotator(0, -90, 0));
	FKismetEditorUtilities::FAddComponentsToBlueprintParams Harvest;
	Harvest.OptionalNewRootNode = Origin;
	Harvest.HarvestMode = FKismetEditorUtilities::EAddComponentToBPHarvestMode::Havest_AppendOwnerName;
	FKismetEditorUtilities::AddComponentsToBlueprint(Scene, Geometry, Harvest);
	FKismetEditorUtilities::CompileBlueprint(Scene);
	if (!Scene->GeneratedClass || Scene->Status == BS_Error)
	{
		OutError = TEXT("The imported scene Blueprint did not compile.");
		return nullptr;
	}
	Assets.Add(Scene);
	for (UObject* Asset : Assets)
	{
		if (!IsValid(Asset) || !Asset->IsAsset()) continue;
		UPackage* Package = Asset->GetOutermost();
		if (!Package->GetName().StartsWith(Folder + TEXT("/"))) continue;
		FSavePackageArgs Args;
		Args.TopLevelFlags = RF_Public | RF_Standalone;
		const FString PackageFile = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		if (!UPackage::SavePackage(Package, Asset, *PackageFile, Args))
		{
			OutError = TEXT("Could not save imported model asset ") + Asset->GetPathName();
			return nullptr;
		}
	}
	return Scene->GeneratedClass.Get();
}
