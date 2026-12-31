// Copyright (c) 2025-2026 Winyunq. All rights reserved.
#include "MassBattleSceneBake.h"

#include "Animation/AnimationPoseData.h"
#include "Animation/AnimSequence.h"
#include "Animation/AttributesRuntime.h"
#include "BonePose.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DataAssets/MassBattleATTDataAsset.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/SkeletalMeshSocket.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "SkeletalMeshAttributes.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshOperations.h"

namespace MassBattleSceneBake
{
namespace
{
struct FVertexSkinWeight4
{
	uint16 MeshBoneIndices[4] = { 0, 0, 0, 0 };
	uint8 BoneWeights[4] = { 255, 0, 0, 0 };
};

struct FVector4u16
{
	uint16 X = 0;
	uint16 Y = 0;
	uint16 Z = 0;
	uint16 W = 0;
};

static void DecomposeTransformation(const FTransform& Transform, FVector3f& OutTranslation, FVector4f& OutRotation)
{
	OutTranslation = FVector3f(Transform.GetTranslation());
	FVector Axis;
	double Angle = 0.0;
	Transform.GetRotation().ToAxisAndAngle(Axis, Angle);
	OutRotation = FVector4f(FVector3f(Axis), static_cast<float>(Angle));
}

static bool FindBestResolution(int32 NumFrames, int32 NumElements, int32& OutHeight, int32& OutWidth, int32& OutRowsPerFrame, int32 MaxHeight, int32 MaxWidth, bool bEnforcePowerOfTwo)
{
	if (NumFrames <= 0 || NumElements <= 0) return false;
	if (bEnforcePowerOfTwo)
	{
		OutWidth = FMath::Min(static_cast<int32>(FMath::RoundUpToPowerOfTwo(NumElements)), MaxWidth);
		OutRowsPerFrame = FMath::DivideAndRoundUp(NumElements, OutWidth);
		OutHeight = static_cast<int32>(FMath::RoundUpToPowerOfTwo(NumFrames * OutRowsPerFrame));
	}
	else
	{
		OutRowsPerFrame = FMath::DivideAndRoundUp(NumElements, MaxWidth);
		OutWidth = FMath::DivideAndRoundUp(NumElements, OutRowsPerFrame);
		OutHeight = NumFrames * OutRowsPerFrame;
	}
	return OutWidth > 0 && OutHeight > 0 && OutWidth <= MaxWidth && OutHeight <= MaxHeight;
}

static void NormalizeBoneData(
	const TArray<FVector3f>& Positions,
	const TArray<FVector4f>& Rotations,
	const TArray<FVector3f>& Scales,
	FVector3f& OutMinBBox,
	FVector3f& OutSizeBBox,
	TArray<FVector4f>& OutNormalizedPositions,
	TArray<FVector4f>& OutNormalizedRotations)
{
	const int32 Num = Positions.Num();
	OutMinBBox = FVector3f(FLT_MAX);
	FVector3f MaxBBox(-FLT_MAX);
	for (const FVector3f& P : Positions)
	{
		OutMinBBox = FVector3f::Min(OutMinBBox, P);
		MaxBBox = FVector3f::Max(MaxBBox, P);
	}
	OutSizeBBox = MaxBBox - OutMinBBox;
	OutNormalizedPositions.SetNumUninitialized(Num);
	OutNormalizedRotations.SetNumUninitialized(Num);

	for (int32 I = 0; I < Num; ++I)
	{
		const FVector3f& P = Positions[I];
		FVector3f NP;
		NP.X = OutSizeBBox.X > SMALL_NUMBER ? (P.X - OutMinBBox.X) / OutSizeBBox.X : 0.f;
		NP.Y = OutSizeBBox.Y > SMALL_NUMBER ? (P.Y - OutMinBBox.Y) / OutSizeBBox.Y : 0.f;
		NP.Z = OutSizeBBox.Z > SMALL_NUMBER ? (P.Z - OutMinBBox.Z) / OutSizeBBox.Z : 0.f;
		float UniformScale = 1.f;
		if (Scales.IsValidIndex(I))
		{
			const FVector3f& S = Scales[I];
			const float Prod = FMath::Abs(S.X * S.Y * S.Z);
			UniformScale = Prod > SMALL_NUMBER ? FMath::Pow(Prod, 1.f / 3.f) : 0.f;
		}
		// Uniform bone scale encoded in [0, 2] -> [0, 1]
		const float EncodedScale = FMath::Clamp(UniformScale * 0.5f, 0.f, 1.f);
		OutNormalizedPositions[I] = FVector4f(NP.X, NP.Y, NP.Z, EncodedScale);

		const FVector4f& R = Rotations[I];
		OutNormalizedRotations[I] = FVector4f(
			R.X * 0.5f + 0.5f,
			R.Y * 0.5f + 0.5f,
			R.Z * 0.5f + 0.5f,
			FMath::Fmod(R.W / (2.f * PI) + 1.f, 1.f));
	}
}

static bool WriteVectorsToTexture16(const TArray<FVector4f>& Vectors, int32 NumFrames, int32 RowsPerFrame, int32 Height, int32 Width, UTexture2D* Texture)
{
	if (!Texture || NumFrames <= 0 || RowsPerFrame <= 0 || Height <= 0 || Width <= 0) return false;
	const int32 NumElementsPerFrame = Vectors.Num() / NumFrames;
	TArray<FVector4u16> Pixels;
	Pixels.SetNumZeroed(Height * Width);

	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		for (int32 Elem = 0; Elem < NumElementsPerFrame; ++Elem)
		{
			const int32 SrcIdx = Frame * NumElementsPerFrame + Elem;
			const int32 Row = Frame * RowsPerFrame + (Elem / Width);
			const int32 Col = Elem % Width;
			const int32 DstIdx = Row * Width + Col;
			if (!Vectors.IsValidIndex(SrcIdx) || !Pixels.IsValidIndex(DstIdx)) continue;
			const FVector4f& V = Vectors[SrcIdx];
			FVector4u16& C = Pixels[DstIdx];
			C.X = static_cast<uint16>(FMath::RoundToInt(FMath::Clamp(V.X, 0.f, 1.f) * 65535.f));
			C.Y = static_cast<uint16>(FMath::RoundToInt(FMath::Clamp(V.Y, 0.f, 1.f) * 65535.f));
			C.Z = static_cast<uint16>(FMath::RoundToInt(FMath::Clamp(V.Z, 0.f, 1.f) * 65535.f));
			C.W = static_cast<uint16>(FMath::RoundToInt(FMath::Clamp(V.W, 0.f, 1.f) * 65535.f));
		}
	}

	Texture->Modify();
	Texture->SRGB = false;
	Texture->CompressionSettings = TC_HDR;
	Texture->Filter = TF_Nearest;
	Texture->MipGenSettings = TMGS_NoMipmaps;
	Texture->Source.Init(Width, Height, 1, 1, TSF_RGBA16, reinterpret_cast<const uint8*>(Pixels.GetData()));
	Texture->UpdateResource();
	Texture->PostEditChange();
	Texture->MarkPackageDirty();
	return true;
}
} // namespace

bool BakeSourceScene(UMassBattleATTDataAsset* Data, const TArray<FMassBattleScenePart>& Parts, float Scale, FString& Error)
{
	Error.Reset();
	auto Fail = [&Error](const FString& Reason) { Error = Reason; return false; };
	if (!Data || !Data->GetStaticMesh() || !Data->GetBonePositionTexture() || !Data->GetBoneRotationTexture())
		return Fail(TEXT("Missing scene VAT output mesh or textures"));
	if (Parts.IsEmpty()) return Fail(TEXT("BP scene has no visible mesh components"));
	if (!FMath::IsFinite(Scale) || Scale <= 0 || !FMath::IsFinite(Data->SampleRate) || Data->SampleRate <= 0)
		return Fail(TEXT("Invalid scene scale or VAT sample rate"));

	UStaticMesh* SM = Data->GetStaticMesh();
	FMeshDescription Out;
	FStaticMeshAttributes Dst(Out);
	Dst.Register();
	const int32 BoneUVChannel = FMath::Max(Data->BoneIndexUVChannel, 1);
	Dst.GetVertexInstanceUVs().SetNumChannels(BoneUVChannel + 1);
	TArray<FStaticMaterial> Slots;
	TMap<UMaterialInterface*, FPolygonGroupID> MaterialGroups;
	TArray<FVertexSkinWeight4> Weights;

	struct FRig
	{
		const FMassBattleScenePart* Part = nullptr;
		int32 AttachBone = INDEX_NONE;
		TArray<FTransform> Bind;
		TUniquePtr<FBoneContainer> Bones;
		FTransform Local = FTransform::Identity;
		int32 Start = 0;
	};
	TArray<FRig> Rigs;
	TArray<FVector3f> Positions, Scales;
	TArray<FVector4f> Rotations;

	Data->SkeletalMesh.Reset();
	Data->Mode = EMassBattleATTMode::Bone;
	Data->UVChannel = 1;
	Data->Precision = EMassBattleATTPrecision::SixteenBits;
	Data->MaxHeight = Data->MaxWidth = 8192;
	Data->bEnforcePowerOfTwo = false;
	Data->SetBoneScaleMode(EMassBattleBoneScaleMode::Uniform);
	Data->NumBoneInfluences = EMassBattleATTNumBoneInfluences::Four;

	for (const FMassBattleScenePart& P : Parts)
	{
		UMeshComponent* C = P.Component;
		USkeletalMeshComponent* SKC = Cast<USkeletalMeshComponent>(C);
		USkeletalMesh* SK = SKC ? SKC->GetSkeletalMeshAsset() : nullptr;
		UStaticMeshComponent* ST = Cast<UStaticMeshComponent>(C);
		UStaticMesh* StaticMesh = ST ? ST->GetStaticMesh() : nullptr;
		const FMeshDescription* Src = SK ? SK->GetMeshDescription(0) :
			(StaticMesh && StaticMesh->IsSourceModelValid(0) ? StaticMesh->GetMeshDescription(0) : nullptr);
		if (!Src || !Src->Triangles().Num()) return Fail(GetNameSafe(C) + TEXT(": missing LOD0 geometry"));

		FRig& Rig = Rigs.AddDefaulted_GetRef();
		Rig.Part = &P;
		Rig.Local = P.Local;
		FTransform ComponentBind = Rig.Local;
		if (P.ParentPart != INDEX_NONE)
		{
			if (P.ParentPart < 0 || P.ParentPart >= Rigs.Num() - 1)
				return Fail(C->GetName() + TEXT(": attachment does not refer to an earlier mesh"));
			const FRig& Parent = Rigs[P.ParentPart];
			UMeshComponent* ParentMesh = Parent.Part->Component;
			int32 Bone = 0;
			if (auto* ParentSkin = Cast<USkeletalMeshComponent>(ParentMesh))
			{
				USkeletalMesh* Mesh = ParentSkin->GetSkeletalMeshAsset();
				FName BoneName = P.ParentBone;
				if (const USkeletalMeshSocket* Socket = Mesh->FindSocket(P.ParentBone))
				{
					BoneName = Socket->BoneName;
					Rig.Local *= Socket->GetSocketLocalTransform();
				}
				Bone = Mesh->GetRefSkeleton().FindRawBoneIndex(BoneName);
			}
			else if (ParentMesh->DoesSocketExist(P.ParentBone))
			{
				Rig.Local *= ParentMesh->GetSocketTransform(P.ParentBone, RTS_Component);
			}
			else
			{
				Bone = INDEX_NONE;
			}
			if (!Parent.Bind.IsValidIndex(Bone))
				return Fail(C->GetName() + TEXT(": unresolved BP attachment ") + P.ParentBone.ToString());
			Rig.AttachBone = Parent.Start + Bone;
			ComponentBind = Rig.Local * Parent.Bind[Bone];
		}

		Rig.Start = Positions.Num();
		const int32 Count = SK ? SK->GetRefSkeleton().GetRawBoneNum() : 1;
		if (Count <= 0 || Rig.Start + Count > MAX_uint16)
			return Fail(C->GetName() + TEXT(": invalid bone count for scene VAT"));

		FMemMark Mark(FMemStack::Get());
		FCSPose<FCompactPose> RefPose;
		if (SK)
		{
			if (!SK->GetSkeleton()) return Fail(C->GetName() + TEXT(": missing skeleton"));
			if (Data->SkeletalMesh.IsNull()) Data->SkeletalMesh = SK;
			TArray<FBoneIndexType> Indices;
			for (int32 B = 0; B < Count; ++B) Indices.Add(B);
			Rig.Bones = MakeUnique<FBoneContainer>(Indices, UE::Anim::FCurveFilterSettings(), *SK);
			RefPose.InitPose(Rig.Bones.Get());
		}
		for (int32 B = 0; B < Count; ++B)
		{
			const FTransform Bind = SK
				? RefPose.GetComponentSpaceTransform(Rig.Bones->MakeCompactPoseIndex(FMeshPoseBoneIndex(B))) * ComponentBind
				: ComponentBind;
			Rig.Bind.Add(Bind);
			FVector3f Pos;
			FVector4f Rot;
			DecomposeTransformation(Bind, Pos, Rot);
			Positions.Add(Pos * Scale);
			Rotations.Add(Rot);
			Scales.Add(FVector3f::OneVector);
		}

		FMeshDescription Geometry(*Src);
		FTransform MeshToUnit = ComponentBind;
		if (StaticMesh) MeshToUnit.MultiplyScale3D(StaticMesh->GetSourceModel(0).BuildSettings.BuildScale3D);
		MeshToUnit.MultiplyScale3D(FVector(Scale));
		MeshToUnit.ScaleTranslation(Scale);
		FStaticMeshOperations::ApplyTransform(Geometry, MeshToUnit);

		const FStaticMeshConstAttributes In(Geometry);
		const auto Skin = SK ? FSkeletalMeshConstAttributes(*Src).GetVertexSkinWeights() : FSkinWeightsVertexAttributesConstRef();
		if (SK && !Skin.IsValid()) return Fail(C->GetName() + TEXT(": missing LOD0 skin weights"));

		TMap<FVertexID, FVertexID> Mapping;
		for (FVertexID V : Geometry.Vertices().GetElementIDs())
		{
			const FVertexID ID = Out.CreateVertex();
			Mapping.Add(V, ID);
			Dst.GetVertexPositions()[ID] = In.GetVertexPositions()[V];
			FVertexSkinWeight4 W;
			for (int32 J = 0; J < 4; ++J) { W.MeshBoneIndices[J] = static_cast<uint16>(Rig.Start); W.BoneWeights[J] = 0; }
			int32 Sum = 0;
			if (SK)
			{
				int32 J = 0;
				for (const auto Influence : Skin.Get(V))
				{
					if (Influence.GetWeight() == 0) continue;
					if (J >= 4) return Fail(C->GetName() + TEXT(": more than four VAT influences per vertex"));
					const int32 Bone = Influence.GetBoneIndex();
					if (!Rig.Bind.IsValidIndex(Bone)) return Fail(C->GetName() + TEXT(": skin bone out of range"));
					W.MeshBoneIndices[J] = static_cast<uint16>(Rig.Start + Bone);
					W.BoneWeights[J] = static_cast<uint8>(FMath::RoundToInt(Influence.GetWeight() * 255.f));
					Sum += W.BoneWeights[J++];
				}
				if (!Sum) return Fail(C->GetName() + TEXT(": vertex has no skin weights"));
			}
			W.BoneWeights[0] = static_cast<uint8>(W.BoneWeights[0] + 255 - Sum);
			Weights.Add(W);
		}

		TMap<FPolygonGroupID, FPolygonGroupID> Groups;
		for (FPolygonGroupID G : Geometry.PolygonGroups().GetElementIDs())
		{
			const FName Name = In.GetPolygonGroupMaterialSlotNames()[G];
			int32 Index = C->GetMaterialIndex(Name);
			if (Index < 0) Index = G.GetValue();
			UMaterialInterface* Mat = C->GetMaterial(Index);
			if (!Mat) return Fail(C->GetName() + TEXT(": missing material ") + Name.ToString());
			FPolygonGroupID Merged;
			if (const FPolygonGroupID* Existing = MaterialGroups.Find(Mat))
			{
				Merged = *Existing;
			}
			else
			{
				const FName Unique(*FString::Printf(TEXT("S%d_%s"), Slots.Num(), *Name.ToString()));
				Slots.Emplace(Mat, Unique, Unique);
				Merged = Out.CreatePolygonGroup();
				Dst.GetPolygonGroupMaterialSlotNames()[Merged] = Unique;
				MaterialGroups.Add(Mat, Merged);
			}
			Groups.Add(G, Merged);
		}

		for (FTriangleID T : Geometry.Triangles().GetElementIDs())
		{
			TArray<FVertexInstanceID, TInlineAllocator<3>> Tri;
			for (FVertexInstanceID VI : Geometry.GetTriangleVertexInstances(T))
			{
				const FVertexInstanceID NV = Out.CreateVertexInstance(Mapping.FindChecked(Geometry.GetVertexInstanceVertex(VI)));
				Tri.Add(NV);
				Dst.GetVertexInstanceNormals()[NV] = In.GetVertexInstanceNormals()[VI];
				Dst.GetVertexInstanceTangents()[NV] = In.GetVertexInstanceTangents()[VI];
				Dst.GetVertexInstanceBinormalSigns()[NV] = In.GetVertexInstanceBinormalSigns()[VI];
				Dst.GetVertexInstanceColors()[NV] = In.GetVertexInstanceColors()[VI];
				if (In.GetVertexInstanceUVs().GetNumChannels())
					Dst.GetVertexInstanceUVs().Set(NV, 0, In.GetVertexInstanceUVs().Get(VI, 0));
			}
			Out.CreateTriangle(Groups.FindChecked(Geometry.GetTrianglePolygonGroup(T)), Tri);
		}
	}

	Data->NumBones = Positions.Num();
	TArray<FTransform> Pose;
	Pose.Reserve(Data->NumBones);
	const int32 NumClips = FMath::Max(Data->AnimSequences.Num(), 1);
	for (int32 Clip = 0; Clip < NumClips; ++Clip)
	{
		float Seconds = 0.f;
		for (const auto& Rig : Rigs)
			if (Rig.Part->Clips.IsValidIndex(Clip) && Rig.Part->Clips[Clip])
				Seconds = FMath::Max(Seconds, Rig.Part->Clips[Clip]->GetPlayLength());
		const int32 Frames = 1 + FMath::RoundToInt(Seconds * Data->SampleRate);
		FMassBattleATTAnimInfo& Info = Data->Animations.AddDefaulted_GetRef();
		Info.StartFrame = Data->NumFrames;
		Data->NumFrames += Frames;
		Info.EndFrame = Data->NumFrames - 1;
	}

	int32 Height = 0, Width = 0;
	if (!FindBestResolution(Data->NumFrames + 1, Data->NumBones, Height, Width, Data->BoneRowsPerFrame,
			Data->MaxHeight, Data->MaxWidth, Data->bEnforcePowerOfTwo))
		return Fail(TEXT("BP scene exceeds VAT texture dimensions"));
	Data->BoneWeightRowsPerFrame = 0;

	for (int32 Clip = 0; Clip < NumClips; ++Clip)
	{
		const FMassBattleATTAnimInfo& Info = Data->Animations[Clip];
		for (int32 Frame = 0; Frame <= Info.EndFrame - Info.StartFrame; ++Frame)
		{
			FMemMark Mark(FMemStack::Get());
			Pose.Reset();
			for (const FRig& Rig : Rigs)
			{
				FCSPose<FCompactPose> ComponentSpace;
				if (Rig.Bones)
				{
					UAnimSequence* Seq = Rig.Part->Clips.IsValidIndex(Clip) ? Rig.Part->Clips[Clip] : nullptr;
					if (Seq)
					{
						FCompactPose Local;
						Local.SetBoneContainer(Rig.Bones.Get());
						FBlendedCurve Curve;
						Curve.InitFrom(*Rig.Bones);
						UE::Anim::FStackAttributeContainer Attributes;
						FAnimationPoseData Sample(Local, Curve, Attributes);
						const double Time = FMath::Min(Frame / Data->SampleRate, Seq->GetPlayLength());
						Seq->GetAnimationPose(Sample, FAnimExtractContext(Time));
						ComponentSpace.InitPose(MoveTemp(Local));
					}
					else
					{
						ComponentSpace.InitPose(Rig.Bones.Get());
					}
				}
				const FTransform ComponentPose = Rig.AttachBone == INDEX_NONE
					? Rig.Local : Rig.Local * Pose[Rig.AttachBone];
				for (int32 B = 0; B < Rig.Bind.Num(); ++B)
				{
					const FTransform World = Rig.Bones
						? ComponentSpace.GetComponentSpaceTransform(Rig.Bones->MakeCompactPoseIndex(FMeshPoseBoneIndex(B))) * ComponentPose
						: ComponentPose;
					Pose.Add(World);
					const FTransform Delta = Rig.Bind[B].GetRelativeTransformReverse(World);
					FVector3f Unused;
					FVector4f Rot;
					DecomposeTransformation(Delta, Unused, Rot);
					Positions.Add(FVector3f(World.GetTranslation() - Rig.Bind[B].GetTranslation()) * Scale);
					Rotations.Add(Rot);
					Scales.Add(FVector3f(Delta.GetScale3D()));
				}
			}
		}
	}

	TArray<FVector4f> NP, NR;
	NormalizeBoneData(Positions, Rotations, Scales, Data->BoneMinBBox, Data->BoneSizeBBox, NP, NR);
	if (!WriteVectorsToTexture16(NP, Data->NumFrames + 1, Data->BoneRowsPerFrame, Height, Width, Data->GetBonePositionTexture()) ||
		!WriteVectorsToTexture16(NR, Data->NumFrames + 1, Data->BoneRowsPerFrame, Height, Width, Data->GetBoneRotationTexture()))
		return Fail(TEXT("Failed to write scene VAT textures"));

	// 1.20.7: write 4 bone weights into vertex color and 4 packed bone indices into BoneIndexUVChannel.
	const double BoneCount = static_cast<double>(Data->NumBones);
	const double BoneCountSquared = BoneCount * BoneCount;
	for (FVertexInstanceID VI : Out.VertexInstances().GetElementIDs())
	{
		const int32 I = Out.GetVertexInstanceVertex(VI).GetValue();
		const FVertexSkinWeight4& Row = Weights[I];
		Dst.GetVertexInstanceColors()[VI] = FVector4f(
			Row.BoneWeights[0] / 255.f,
			Row.BoneWeights[1] / 255.f,
			Row.BoneWeights[2] / 255.f,
			Row.BoneWeights[3] / 255.f);
		const double PairX = Row.MeshBoneIndices[0] + Row.MeshBoneIndices[1] * BoneCount;
		const double PairY = Row.MeshBoneIndices[2] + Row.MeshBoneIndices[3] * BoneCount;
		Dst.GetVertexInstanceUVs().Set(VI, BoneUVChannel, FVector2f(
			static_cast<float>(PairX / BoneCountSquared),
			static_cast<float>(PairY / BoneCountSquared)));
	}

	SM->Modify();
	SM->bAllowCPUAccess = true;
	SM->SetNumSourceModels(1);
	SM->GetSectionInfoMap().Clear();
	SM->GetOriginalSectionInfoMap().Clear();
	SM->SetStaticMaterials(Slots);
	auto& Settings = SM->GetSourceModel(0).BuildSettings;
	Settings = FMeshBuildSettings();
	Settings.bGenerateLightmapUVs = false;
	Settings.bUseFullPrecisionUVs = true;
	Settings.bRemoveDegenerates = false;
	Settings.bRecomputeNormals = false;
	Settings.bRecomputeTangents = true;
	SM->SetLightMapCoordinateIndex(0);
	SM->CreateMeshDescription(0, MoveTemp(Out));
	SM->CommitMeshDescription(0);
	SM->SetPositiveBoundsExtension(FVector::ZeroVector);
	SM->SetNegativeBoundsExtension(FVector::ZeroVector);
	SM->Build(false);
	FStaticMeshCompilingManager::Get().FinishCompilation({ SM });
	if (!SM->GetNumVertices(0) || !SM->GetNumTriangles(0))
		return Fail(TEXT("Built scene mesh has no renderable LOD0 geometry"));
	Data->MarkPackageDirty();
	return true;
}
} // namespace MassBattleSceneBake
