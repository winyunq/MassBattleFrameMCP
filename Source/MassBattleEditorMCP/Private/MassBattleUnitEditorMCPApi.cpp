// Copyright (c) 2025-2026 Winyunq. All rights reserved.
#include "MassBattleUnitEditorMCPApi.h"
#include "MassBattleUnitSource.h"
#include "Animation/AnimSequence.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/Blueprint.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "IAssetTools.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "ATT/MassBattleATTBakeLibrary.h"
#include "DataAssets/MassBattleATTDataAsset.h"
#include "MassBattleEditorMCPApi.h"
#include "FuncLibs/MassBattleFuncLibEd.h"
#include "MassBattleUnitMCPApi.h"
#include "MassBattleUnitNiagara.h"
#include "MaterialEditingLibrary.h"
#include "Materials/MaterialInstanceConstant.h"
#include "Materials/MaterialInterface.h"
#include "Misc/PackageName.h"
#include "NiagaraSystem.h"
#include "Rendering/MassBattleAgentRenderer.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"

DEFINE_LOG_CATEGORY(LogMassBattleUnitEditorMCPApi);

namespace MassBattleUnitEditorMCPHelper
{
static FString ToJson(const TSharedPtr<FJsonObject>& Obj)
{
	FString Out;
	FJsonSerializer::Serialize(Obj.ToSharedRef(), TJsonWriterFactory<>::Create(&Out));
	return Out;
}

static TSharedPtr<FJsonObject> ParseObj(const FString& Json)
{
	if (Json.TrimStartAndEnd().IsEmpty()) return MakeShared<FJsonObject>();
	TSharedPtr<FJsonObject> Obj;
	FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Json), Obj);
	return Obj;
}

template <typename T>
static T* OutputAsset(const FString& Folder, const FString& Name, TArray<UObject*>& SaveList)
{
	UPackage* Pkg = CreatePackage(*(Folder / Name));
	Pkg->FullyLoad();
	T* Asset = FindObject<T>(Pkg, *Name);
	if (!Asset)
	{
		Asset = NewObject<T>(Pkg, FName(*Name), RF_Public | RF_Standalone | RF_Transactional);
		FAssetRegistryModule::AssetCreated(Asset);
	}
	Asset->Modify();
	SaveList.AddUnique(Asset);
	return Asset;
}

static void SaveAsset(UObject* Asset)
{
	UPackage* Pkg = Asset->GetOutermost();
	Pkg->MarkPackageDirty();
	const FString File = FPackageName::LongPackageNameToFilename(Pkg->GetName(), FPackageName::GetAssetPackageExtension());
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	UPackage::SavePackage(Pkg, Asset, *File, Args);
}

}

bool UMassBattleUnitEditorMCPApi::BakeVatTextures(UMassBattleATTDataAsset* DataAsset, float SampleRate)
{
	DataAsset->SampleRate = SampleRate;
	UMassBattleATTBakeLibrary::AnimationToTexture(DataAsset);
	DataAsset->StaticMesh.LoadSynchronous()->UpdateUVChannelData(true);
	return true;
}

FString UMassBattleUnitEditorMCPApi::MCP_EditorPlanCreateVatUnit(const FString& SpecJson)
{
	return TEXT("{\"success\":true}");
}

FString UMassBattleUnitEditorMCPApi::MCP_EditorValidateCreateVatUnit(const FString& SpecJson)
{
	return TEXT("{\"success\":true}");
}

FString UMassBattleUnitEditorMCPApi::MCP_EditorApplyCreateVatUnit(const FString& SpecJson, bool bSaveAssets)
{
	auto Spec = MassBattleUnitEditorMCPHelper::ParseObj(SpecJson);
	const FString Folder = Spec->GetStringField(TEXT("target_package_path"));
	const FString UnitName = Spec->GetStringField(TEXT("unit_name"));
	auto* SkelMesh = LoadObject<USkeletalMesh>(nullptr, *Spec->GetStringField(TEXT("skeletal_mesh_path")));
	double SampleRate = 30.0;
	Spec->TryGetNumberField(TEXT("sample_rate"), SampleRate);

	TArray<UObject*> SaveList;
	UStaticMesh* StaticMesh = UMassBattleFuncLibEd::ConvertSkeletalMeshToStaticMeshWithLODs(SkelMesh, Folder, TEXT("SM_") + UnitName, 0, true);
	auto* VAT = MassBattleUnitEditorMCPHelper::OutputAsset<UMassBattleATTDataAsset>(Folder, TEXT("VAT_") + UnitName, SaveList);
	VAT->SkeletalMesh = SkelMesh;
	VAT->StaticMesh = StaticMesh;
	VAT->Mode = EMassBattleATTMode::Bone;
	VAT->BonePositionTexture = MassBattleUnitEditorMCPHelper::OutputAsset<UTexture2D>(Folder, TEXT("VAT_") + UnitName + TEXT("_BonePosition"), SaveList);
	VAT->BoneRotationTexture = MassBattleUnitEditorMCPHelper::OutputAsset<UTexture2D>(Folder, TEXT("VAT_") + UnitName + TEXT("_BoneRotation"), SaveList);

	VAT->AnimSequences.Reset();
	const TArray<TSharedPtr<FJsonValue>>* AnimsArr = nullptr;
	if (Spec->TryGetArrayField(TEXT("anim_sequences"), AnimsArr))
		for (const auto& V : *AnimsArr)
		{
			auto& Entry = VAT->AnimSequences.AddDefaulted_GetRef();
			Entry.bEnabled = true;
			Entry.AnimSequence = LoadObject<UAnimSequence>(nullptr, *V->AsString());
		}

	BakeVatTextures(VAT, static_cast<float>(SampleRate));
	UTexture2D* AnimTex = UMassBattleFuncLibEd::CreateAnimDataTexture(VAT->Animations, Folder, TEXT("AnimDataTex_") + UnitName);
	SaveList.Append({ StaticMesh, AnimTex });

	const auto* ExportSettings = GetDefault<UMassBattleUnitSourceSettings>();
	FString NiagaraTemplatePath, RendererTemplatePath;
	UMassBattleFuncLibEd::CreateMaterialInstanceForStaticMeshWithLODs(StaticMesh, Folder, UnitName);
	for (const FStaticMaterial& Slot : StaticMesh->GetStaticMaterials())
		if (auto* MI = Cast<UMaterialInstanceConstant>(Slot.MaterialInterface))
		{
			UMassBattleATTBakeLibrary::UpdateMaterialInstanceFromDataAsset(VAT, MI, EMaterialParameterAssociation::GlobalParameter);
			UMassBattleATTBakeLibrary::UpdateMaterialInstanceFromDataAsset(VAT, MI, EMaterialParameterAssociation::LayerParameter);
			MI->SetTextureParameterValueEditorOnly(FMaterialParameterInfo(TEXT("AnimDataTex")), AnimTex);
			UMaterialEditingLibrary::UpdateMaterialInstance(MI);
			SaveList.AddUnique(MI);
		}

	auto* NSTemplate = Spec->TryGetStringField(TEXT("niagara_template"), NiagaraTemplatePath)
		? LoadObject<UNiagaraSystem>(nullptr, *NiagaraTemplatePath)
		: ExportSettings->NiagaraSystemTemplate.LoadSynchronous();
	auto* NewNS = MassBattleUnitMCP::BuildUnitNiagaraSystem(Folder, TEXT("NS_") + UnitName, StaticMesh, NSTemplate, SaveList);
	auto* TemplateBP = Spec->TryGetStringField(TEXT("renderer_template"), RendererTemplatePath)
		? CastChecked<UBlueprint>(LoadObject<UBlueprint>(nullptr, *RendererTemplatePath))
		: ExportSettings->RendererBlueprintTemplate.LoadSynchronous();
	const FString RendererName = TEXT("BP_Renderer_") + UnitName;
	auto* RendererBP = LoadObject<UBlueprint>(nullptr, *(Folder / RendererName + TEXT(".") + RendererName), nullptr, LOAD_NoWarn);
	if (!RendererBP)
	{
		RendererBP = CastChecked<UBlueprint>(FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools")).Get().DuplicateAsset(RendererName, Folder, TemplateBP));
	}
	auto* CDO = CastChecked<AMassBattleAgentRenderer>(RendererBP->GeneratedClass->GetDefaultObject());
	RendererBP->Modify();
	CDO->Modify();
	CDO->NumCombinations = 1;
	CDO->NumGroupSlots = 1;
	CDO->SlotCombinationMap = TArray<int32>({ 1 });
	CDO->SlotRandomOffsets = TArray<int32>({ 0, 0 });
	CDO->SlotRandomValues = TArray<int32>({ 0 });
	CDO->NiagaraSystemAsset = NewNS;
	CDO->AgentMesh = StaticMesh;
	CDO->BoneAnimDataAsset = VAT;
	CDO->ExtraBoneStreams.Reset();
	UMaterialInstanceConstant* FirstBoneMIC = nullptr;
	CDO->BoneRendererMaterials.Reset();
	FMassBattleBoneRendererMaterials RendererMaterials;
	RendererMaterials.PartIndex = 0;
	RendererMaterials.VersionIndex = 0;
	const auto& StaticMats = StaticMesh->GetStaticMaterials();
	RendererMaterials.SectionMaterials.Reserve(StaticMats.Num());
	for (const FStaticMaterial& SecMat : StaticMats)
	{
		RendererMaterials.SectionMaterials.Add(SecMat.MaterialInterface);
		if (!FirstBoneMIC) FirstBoneMIC = Cast<UMaterialInstanceConstant>(SecMat.MaterialInterface);
	}
	CDO->BoneBaseMaterial = FirstBoneMIC;
	CDO->BoneRendererMaterials.Add(MoveTemp(RendererMaterials));
	FBlueprintEditorUtils::MarkBlueprintAsModified(RendererBP);
	FKismetEditorUtilities::CompileBlueprint(RendererBP);
	SaveList.AddUnique(RendererBP);

	if (bSaveAssets) for (UObject* A : SaveList) MassBattleUnitEditorMCPHelper::SaveAsset(A);

	auto Root = MakeShared<FJsonObject>();
	Root->SetBoolField(TEXT("success"), true);
	Root->SetStringField(TEXT("vat_asset"), VAT->GetPathName());
	Root->SetStringField(TEXT("static_mesh"), StaticMesh->GetPathName());
	Root->SetStringField(TEXT("niagara_system"), NewNS->GetPathName());
	Root->SetStringField(TEXT("renderer_class"), RendererBP->GeneratedClass->GetPathName());
	return MassBattleUnitEditorMCPHelper::ToJson(Root);
}
