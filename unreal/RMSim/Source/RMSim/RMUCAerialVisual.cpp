#include "RMUCAerialVisual.h"
#include "RMUCArmorPresentation.h"

#include "Components/PointLightComponent.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "ProceduralMeshComponent.h"

namespace
{
template <class T>
T* AddComp(AActor& Owner, USceneComponent* Parent = nullptr)
{
    auto* Comp = NewObject<T>(&Owner);
    Owner.AddInstanceComponent(Comp);
    Comp->SetMobility(EComponentMobility::Movable);
    if (Parent) Comp->SetupAttachment(Parent);
    else Owner.SetRootComponent(Comp);
    return Comp;
}

UProceduralMeshComponent* AddProcMesh(AActor& Owner, USceneComponent& Parent, bool bCastShadow = true)
{
    auto* Mesh = AddComp<UProceduralMeshComponent>(Owner, &Parent);
    Mesh->SetCollisionProfileName(TEXT("NoCollision"));
    Mesh->SetGenerateOverlapEvents(false);
    Mesh->SetCanEverAffectNavigation(false);
    Mesh->SetCastShadow(bCastShadow);
    Mesh->SetReceivesDecals(false);
    Mesh->SetAffectDynamicIndirectLighting(false);
    Mesh->SetAffectDistanceFieldLighting(false);
    return Mesh;
}

struct FGeoBuilder
{
    TArray<FVector> Verts;
    TArray<FVector> Norms;
    TArray<int32> Tris;

    void AddQuad(const FVector& A, const FVector& B, const FVector& C, const FVector& D)
    {
        const FVector N = FVector::CrossProduct(B - A, C - A).GetSafeNormal();
        const int32 Base = Verts.Num();
        Verts.Append({ A, B, C, D });
        Norms.Append({ N, N, N, N });
        Tris.Append({ Base, Base + 1, Base + 2, Base, Base + 2, Base + 3 });
    }

    void AddBox(const FVector& Center, const FVector& HalfExt)
    {
        const double X0 = Center.X - HalfExt.X, X1 = Center.X + HalfExt.X;
        const double Y0 = Center.Y - HalfExt.Y, Y1 = Center.Y + HalfExt.Y;
        const double Z0 = Center.Z - HalfExt.Z, Z1 = Center.Z + HalfExt.Z;
        AddQuad({ X1, Y0, Z0 }, { X1, Y1, Z0 }, { X1, Y1, Z1 }, { X1, Y0, Z1 }); // +X
        AddQuad({ X0, Y1, Z0 }, { X0, Y0, Z0 }, { X0, Y0, Z1 }, { X0, Y1, Z1 }); // -X
        AddQuad({ X1, Y1, Z0 }, { X0, Y1, Z0 }, { X0, Y1, Z1 }, { X1, Y1, Z1 }); // +Y
        AddQuad({ X0, Y0, Z0 }, { X1, Y0, Z0 }, { X1, Y0, Z1 }, { X0, Y0, Z1 }); // -Y
        AddQuad({ X0, Y0, Z1 }, { X1, Y0, Z1 }, { X1, Y1, Z1 }, { X0, Y1, Z1 }); // +Z
        AddQuad({ X0, Y1, Z0 }, { X1, Y1, Z0 }, { X1, Y0, Z0 }, { X0, Y0, Z0 }); // -Z
    }

    // Chamfered octagonal prism (sleek industrial bevel!)
    void AddBeveledPrism(const FVector& Center, double Rx, double Ry, double HalfH, double Chamfer, double TopScale = 1.0)
    {
        const double Cx = FMath::Min(Chamfer, Rx * 0.45);
        const double Cy = FMath::Min(Chamfer, Ry * 0.45);
        const FVector2D Ring[8] = {
            {  Rx,       Ry - Cy }, {  Rx - Cx,  Ry      },
            { -Rx + Cx,  Ry      }, { -Rx,       Ry - Cy },
            { -Rx,      -Ry + Cy }, { -Rx + Cx, -Ry      },
            {  Rx - Cx, -Ry      }, {  Rx,      -Ry + Cy }
        };
        const double Z0 = Center.Z - HalfH, Z1 = Center.Z + HalfH;
        for (int32 I = 0; I < 8; ++I)
        {
            const int32 J = (I + 1) % 8;
            const FVector B0(Center.X + Ring[I].X, Center.Y + Ring[I].Y, Z0);
            const FVector B1(Center.X + Ring[J].X, Center.Y + Ring[J].Y, Z0);
            const FVector T0(Center.X + Ring[I].X * TopScale, Center.Y + Ring[I].Y * TopScale, Z1);
            const FVector T1(Center.X + Ring[J].X * TopScale, Center.Y + Ring[J].Y * TopScale, Z1);
            AddQuad(B0, B1, T1, T0);
        }
        // Top & bottom caps
        const int32 TopBase = Verts.Num();
        Verts.Add(FVector(Center.X, Center.Y, Z1));
        Norms.Add(FVector::UpVector);
        for (int32 I = 0; I < 8; ++I)
        {
            Verts.Add(FVector(Center.X + Ring[I].X * TopScale, Center.Y + Ring[I].Y * TopScale, Z1));
            Norms.Add(FVector::UpVector);
        }
        for (int32 I = 0; I < 8; ++I)
        {
            Tris.Append({ TopBase, TopBase + 1 + I, TopBase + 1 + ((I + 1) % 8) });
        }
        const int32 BotBase = Verts.Num();
        Verts.Add(FVector(Center.X, Center.Y, Z0));
        Norms.Add(FVector::DownVector);
        for (int32 I = 0; I < 8; ++I)
        {
            Verts.Add(FVector(Center.X + Ring[I].X, Center.Y + Ring[I].Y, Z0));
            Norms.Add(FVector::DownVector);
        }
        for (int32 I = 0; I < 8; ++I)
        {
            Tris.Append({ BotBase, BotBase + 1 + ((I + 1) % 8), BotBase + 1 + I });
        }
    }

    // Oriented rectangular strut between two 3D points
    void AddStrut(const FVector& A, const FVector& B, double HalfW, double HalfH)
    {
        const FVector Dir = (B - A).GetSafeNormal();
        if (Dir.IsNearlyZero()) return;
        const FVector UpRef = FMath::Abs(Dir.Z) > 0.92 ? FVector::ForwardVector : FVector::UpVector;
        const FVector Side = FVector::CrossProduct(UpRef, Dir).GetSafeNormal() * HalfW;
        const FVector Up = FVector::CrossProduct(Dir, Side.GetSafeNormal()).GetSafeNormal() * HalfH;
        const FVector A0 = A - Side - Up, A1 = A + Side - Up, A2 = A + Side + Up, A3 = A - Side + Up;
        const FVector B0 = B - Side - Up, B1 = B + Side - Up, B2 = B + Side + Up, B3 = B - Side + Up;
        AddQuad(A0, B0, B1, A1);
        AddQuad(A1, B1, B2, A2);
        AddQuad(A2, B2, B3, A3);
        AddQuad(A3, B3, B0, A0);
        AddQuad(A0, A1, A2, A3);
        AddQuad(B1, B0, B3, B2);
    }

    // Thick-walled cylindrical shroud/duct (for full-enclosed propeller guards!)
    void AddHollowCylinder(const FVector& Center, double InnerR, double OuterR, double HalfH, int32 Segs = 24)
    {
        const double Z0 = Center.Z - HalfH, Z1 = Center.Z + HalfH;
        for (int32 I = 0; I < Segs; ++I)
        {
            const double A0 = 2.0 * PI * double(I) / double(Segs);
            const double A1 = 2.0 * PI * double(I + 1) / double(Segs);
            const FVector D0(FMath::Cos(A0), FMath::Sin(A0), 0.0);
            const FVector D1(FMath::Cos(A1), FMath::Sin(A1), 0.0);
            const FVector OB0 = Center + D0 * OuterR + FVector(0, 0, -HalfH);
            const FVector OB1 = Center + D1 * OuterR + FVector(0, 0, -HalfH);
            const FVector OT0 = Center + D0 * OuterR + FVector(0, 0,  HalfH);
            const FVector OT1 = Center + D1 * OuterR + FVector(0, 0,  HalfH);
            const FVector IB0 = Center + D0 * InnerR + FVector(0, 0, -HalfH);
            const FVector IB1 = Center + D1 * InnerR + FVector(0, 0, -HalfH);
            const FVector IT0 = Center + D0 * InnerR + FVector(0, 0,  HalfH);
            const FVector IT1 = Center + D1 * InnerR + FVector(0, 0,  HalfH);
            AddQuad(OB0, OB1, OT1, OT0); // Outer wall
            AddQuad(IB1, IB0, IT0, IT1); // Inner wall
            AddQuad(IT0, OT0, OT1, IT1); // Top rim
            AddQuad(OB0, IB0, IB1, OB1); // Bottom rim
        }
    }

    // Solid cylinder (for brushless motor bells, optical pods, pylons)
    void AddCylinder(const FVector& Center, double Radius, double HalfH, int32 Segs = 18)
    {
        const double Z0 = Center.Z - HalfH, Z1 = Center.Z + HalfH;
        for (int32 I = 0; I < Segs; ++I)
        {
            const double A0 = 2.0 * PI * double(I) / double(Segs);
            const double A1 = 2.0 * PI * double(I + 1) / double(Segs);
            const FVector D0(FMath::Cos(A0), FMath::Sin(A0), 0.0);
            const FVector D1(FMath::Cos(A1), FMath::Sin(A1), 0.0);
            AddQuad(
                Center + D0 * Radius + FVector(0, 0, -HalfH),
                Center + D1 * Radius + FVector(0, 0, -HalfH),
                Center + D1 * Radius + FVector(0, 0,  HalfH),
                Center + D0 * Radius + FVector(0, 0,  HalfH));
        }
        const int32 TB = Verts.Num();
        Verts.Add(FVector(Center.X, Center.Y, Z1));
        Norms.Add(FVector::UpVector);
        for (int32 I = 0; I < Segs; ++I)
        {
            const double A = 2.0 * PI * double(I) / double(Segs);
            Verts.Add(FVector(Center.X + FMath::Cos(A) * Radius, Center.Y + FMath::Sin(A) * Radius, Z1));
            Norms.Add(FVector::UpVector);
        }
        for (int32 I = 0; I < Segs; ++I) Tris.Append({ TB, TB + 1 + I, TB + 1 + ((I + 1) % Segs) });
        const int32 BB = Verts.Num();
        Verts.Add(FVector(Center.X, Center.Y, Z0));
        Norms.Add(FVector::DownVector);
        for (int32 I = 0; I < Segs; ++I)
        {
            const double A = 2.0 * PI * double(I) / double(Segs);
            Verts.Add(FVector(Center.X + FMath::Cos(A) * Radius, Center.Y + FMath::Sin(A) * Radius, Z0));
            Norms.Add(FVector::DownVector);
        }
        for (int32 I = 0; I < Segs; ++I) Tris.Append({ BB, BB + 1 + ((I + 1) % Segs), BB + 1 + I });
    }

    // Smooth upper hemisphere dome (for RMUC 2027 Top Navigation Appearance Light!)
    void AddHemisphere(const FVector& Center, double Radius, int32 Rings = 6, int32 Segs = 18)
    {
        for (int32 R = 0; R < Rings; ++R)
        {
            const double Phi0 = (0.5 * PI) * double(R) / double(Rings);
            const double Phi1 = (0.5 * PI) * double(R + 1) / double(Rings);
            const double R0 = Radius * FMath::Cos(Phi0), Z0 = Radius * FMath::Sin(Phi0);
            const double R1 = Radius * FMath::Cos(Phi1), Z1 = Radius * FMath::Sin(Phi1);
            for (int32 S = 0; S < Segs; ++S)
            {
                const double T0 = 2.0 * PI * double(S) / double(Segs);
                const double T1 = 2.0 * PI * double(S + 1) / double(Segs);
                const FVector P00 = Center + FVector(R0 * FMath::Cos(T0), R0 * FMath::Sin(T0), Z0);
                const FVector P01 = Center + FVector(R0 * FMath::Cos(T1), R0 * FMath::Sin(T1), Z0);
                const FVector P11 = Center + FVector(R1 * FMath::Cos(T1), R1 * FMath::Sin(T1), Z1);
                const FVector P10 = Center + FVector(R1 * FMath::Cos(T0), R1 * FMath::Sin(T0), Z1);
                if (R + 1 < Rings)
                {
                    AddQuad(P00, P01, P11, P10);
                }
                else
                {
                    const FVector Top = Center + FVector(0, 0, Radius);
                    const FVector N = ((P00 - Center) + (P01 - Center) + (Top - Center)).GetSafeNormal();
                    const int32 Base = Verts.Num();
                    Verts.Append({ P00, P01, Top });
                    Norms.Append({ N, N, N });
                    Tris.Append({ Base, Base + 1, Base + 2 });
                }
            }
        }
    }

    void Apply(UProceduralMeshComponent& Mesh, int32 Section) const
    {
        Mesh.CreateMeshSection_LinearColor(Section, Verts, Tris, Norms, {}, {}, {}, false);
    }
};

UMaterialInstanceDynamic* MakeBasicColor(AActor& Owner, UMaterialInterface* Base, const FLinearColor& Color)
{
    if (!Base) return nullptr;
    auto* Mat = UMaterialInstanceDynamic::Create(Base, &Owner);
    if (Mat) Mat->SetVectorParameterValue(TEXT("Color"), Color);
    return Mat;
}

void SetEmitterColor(UMaterialInstanceDynamic* Mat, const FLinearColor& Color, float Gain)
{
    if (!Mat) return;
    Mat->SetVectorParameterValue(RMUCArmorPresentation::LampColor, Color * Gain);
}
} // namespace

bool FRMUCAerialVisualSystem::Spawn(UWorld& World)
{
    if (bSpawned) return true;
    bool bOk = true;
    for (int32 T = 0; T < 2; ++T)
    {
        const bool bRed = (T == 0);
        bOk &= BuildHangar(World, bRed, Hangars[T]);
        for (int32 I = 0; I < FRMUCAerialSystemRules::DronesPerTeam; ++I)
        {
            bOk &= BuildDrone(World, bRed, I, Drones[T][I]);
        }
    }
    bSpawned = bOk;
    return bSpawned;
}

void FRMUCAerialVisualSystem::Destroy()
{
    for (auto& H : Hangars)
    {
        if (AActor* A = H.Actor.Get(); IsValid(A)) A->Destroy();
        H = {};
    }
    for (auto& TeamDrones : Drones)
    {
        for (auto& D : TeamDrones)
        {
            if (AActor* A = D.Actor.Get(); IsValid(A)) A->Destroy();
            D = {};
        }
    }
    bSpawned = false;
}

bool FRMUCAerialVisualSystem::BuildHangar(UWorld& World, bool bRed, FHangarRig& OutRig)
{
    FActorSpawnParameters Params;
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    AActor* Display = World.SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
    if (!Display) return false;

    auto* Root = AddComp<USceneComponent>(*Display);
    Root->RegisterComponent();
    const FRMUCAerialVec3 HC = FRMUCAerialSystemRules::HangarCenterCm(bRed);
    // Align strictly edge-to-edge & corner-to-corner with the 45-deg rotated CAD Hangar Platform
    Display->SetActorLocationAndRotation(
        FVector(HC.X, HC.Y, HC.Z),
        FRotator(0.0, FRMUCAerialSystemRules::HangarYawDeg, 0.0));

    UMaterialInterface* Basic = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
    const FLinearColor TeamCol = RMUCArmorPresentation::TeamColor(bRed);
    auto* DarkTitanium = MakeBasicColor(*Display, Basic, FLinearColor(0.06f, 0.075f, 0.095f));
    auto* BrushedSteel = MakeBasicColor(*Display, Basic, FLinearColor(0.36f, 0.41f, 0.47f));
    auto* ChampagneGold = MakeBasicColor(*Display, Basic, FLinearColor(0.68f, 0.56f, 0.34f));
    auto* TeamTrim = MakeBasicColor(*Display, Basic, TeamCol * 0.45f);

    // 1. Edge-aligned Armored Base Platform (35.6x35.6x2.2 cm — strictly inside 36.0x36.0 cm CAD flat deck)
    auto* StructMesh = AddProcMesh(*Display, *Root, true);
    FGeoBuilder BaseGeo, MetalGeo, GoldGeo, TrimGeo;
    const double BaseHalf = FRMUCAerialSystemRules::HangarBaseHalfCm; // 17.8 cm
    const double BayOff = FRMUCAerialSystemRules::BayOffsetLocalCm;   // 8.6 cm
    BaseGeo.AddBeveledPrism(FVector(0, 0, 1.1), BaseHalf, BaseHalf, 1.1, 0.65, 0.99);

    // 4 recessed docking pads & L-shaped metallic alignment guides (all strictly within ±17.8 cm)
    for (int32 I = 0; I < 4; ++I)
    {
        const double SX = (I % 2 == 0) ? -BayOff : BayOff;
        const double SY = (I < 2) ? -BayOff : BayOff;
        BaseGeo.AddBeveledPrism(FVector(SX, SY, 2.3), 6.5, 6.5, 0.16, 0.65, 1.0);
        // 4 corner guide brackets per docking bay (8.6 + 6.0 + 0.55 = 15.15 cm < 17.8 cm)
        for (double DX : { -5.9, 5.9 })
        {
            for (double DY : { -5.9, 5.9 })
            {
                MetalGeo.AddBox(FVector(SX + DX, SY + DY, 2.58), FVector(0.55, 0.55, 0.22));
            }
        }
    }

    // 4 sleek corner gantry pylons + side guard rails strictly inside ±17.8 cm footprint
    for (double PX : { -16.6, 16.6 })
    {
        for (double PY : { -16.6, 16.6 })
        {
            MetalGeo.AddBeveledPrism(FVector(PX, PY, 4.4), 0.85, 0.85, 2.4, 0.22, 0.80);
            GoldGeo.AddBox(FVector(PX, PY, 6.95), FVector(0.72, 0.72, 0.22));
        }
    }
    MetalGeo.AddStrut(FVector(-16.6, -16.6, 4.1), FVector(16.6, -16.6, 4.1), 0.28, 0.28);
    MetalGeo.AddStrut(FVector(-16.6,  16.6, 4.1), FVector(16.6,  16.6, 4.1), 0.28, 0.28);
    MetalGeo.AddStrut(FVector(-16.6, -16.6, 4.1), FVector(-16.6, 16.6, 4.1), 0.28, 0.28);
    MetalGeo.AddStrut(FVector( 16.6, -16.6, 4.1), FVector( 16.6, 16.6, 4.1), 0.28, 0.28);
    TrimGeo.AddBox(FVector(0.0, -17.35, 1.15), FVector(13.5, 0.30, 0.55));
    TrimGeo.AddBox(FVector(0.0,  17.35, 1.15), FVector(13.5, 0.30, 0.55));
    TrimGeo.AddBox(FVector(-17.35, 0.0, 1.15), FVector(0.30, 13.5, 0.55));
    TrimGeo.AddBox(FVector( 17.35, 0.0, 1.15), FVector(0.30, 13.5, 0.55));

    // Central visible-light optical communication spine between the 4 bays
    BaseGeo.AddCylinder(FVector(0, 0, 4.4), 1.45, 2.2, 16);
    MetalGeo.AddCylinder(FVector(0, 0, 6.8), 1.10, 0.38, 16);

    BaseGeo.Apply(*StructMesh, 0);
    MetalGeo.Apply(*StructMesh, 1);
    GoldGeo.Apply(*StructMesh, 2);
    TrimGeo.Apply(*StructMesh, 3);
    if (DarkTitanium) StructMesh->SetMaterial(0, DarkTitanium);
    if (BrushedSteel) StructMesh->SetMaterial(1, BrushedSteel);
    if (ChampagneGold) StructMesh->SetMaterial(2, ChampagneGold);
    if (TeamTrim) StructMesh->SetMaterial(3, TeamTrim);
    StructMesh->RegisterComponent();

    // Central optical transceiver glowing ring
    auto* OptMesh = AddProcMesh(*Display, *Root, false);
    FGeoBuilder OptGeo;
    OptGeo.AddHollowCylinder(FVector(0, 0, 7.5), 0.65, 1.15, 0.42, 18);
    OptGeo.Apply(*OptMesh, 0);
    auto* OptMat = RMUCArmorPresentation::MakeEmitter(*Display, bRed, 2.2f);
    if (OptMat) OptMesh->SetMaterial(0, OptMat);
    OptMesh->RegisterComponent();
    OutRig.OpticalTowerMat = OptMat;

    // 4 individual dynamic bay LED status rings (8.6 + 5.75 = 14.35 cm < 17.8 cm)
    for (int32 I = 0; I < FRMUCAerialSystemRules::DronesPerTeam; ++I)
    {
        const double SX = (I % 2 == 0) ? -BayOff : BayOff;
        const double SY = (I < 2) ? -BayOff : BayOff;
        auto* BayMesh = AddProcMesh(*Display, *Root, false);
        FGeoBuilder LedGeo;
        LedGeo.AddHollowCylinder(FVector(SX, SY, 2.52), 5.20, 5.75, 0.12, 20);
        LedGeo.Apply(*BayMesh, 0);
        auto* BayMat = RMUCArmorPresentation::MakeEmitter(*Display, bRed, 1.8f);
        if (BayMat) BayMesh->SetMaterial(0, BayMat);
        BayMesh->RegisterComponent();
        OutRig.BayLedMats[I] = BayMat;
    }

    OutRig.Actor = Display;
    return true;
}

bool FRMUCAerialVisualSystem::BuildDrone(UWorld& World, bool bRed, int32 SlotIndex, FDroneRig& OutRig)
{
    FActorSpawnParameters Params;
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    AActor* Display = World.SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
    if (!Display) return false;

    auto* Root = AddComp<USceneComponent>(*Display);
    Root->RegisterComponent();
    auto* Body = AddComp<USceneComponent>(*Display, Root);
    Body->RegisterComponent();

    UMaterialInterface* Basic = LoadObject<UMaterialInterface>(nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
    const FLinearColor TeamCol = RMUCArmorPresentation::TeamColor(bRed);
    auto* CarbonMat = MakeBasicColor(*Display, Basic, FLinearColor(0.045f, 0.055f, 0.070f));
    auto* CanopyMat = MakeBasicColor(*Display, Basic, FLinearColor(0.18f, 0.22f, 0.27f));
    auto* MetalMat  = MakeBasicColor(*Display, Basic, FLinearColor(0.58f, 0.64f, 0.70f));
    auto* TeamMat   = MakeBasicColor(*Display, Basic, TeamCol * 0.58f);
    auto* LensMat   = MakeBasicColor(*Display, Basic, FLinearColor(0.06f, 0.32f, 0.42f));

    // Detailed multi-material compact micro-quadcopter (outer half-span 6.38cm -> all 4 fit strictly inside 36x36cm CAD pad!)
    auto* FrameMesh = AddProcMesh(*Display, *Body, true);
    FGeoBuilder CarbonGeo, CanopyGeo, MetalGeo, TeamGeo, LensGeo;

    // 1. Sculpted octagonal carbon chassis + swept avionics top canopy + 4Wh LiPo pack underneath
    CarbonGeo.AddBeveledPrism(FVector(0.0, 0.0, 0.0), 2.45, 1.98, 0.52, 0.65, 0.92);
    CanopyGeo.AddBeveledPrism(FVector(0.18, 0.0, 0.84), 2.15, 1.70, 0.40, 0.60, 0.68);
    TeamGeo.AddBeveledPrism(FVector(0.28, 0.0, 1.22), 1.40, 0.72, 0.12, 0.24, 0.85);
    // 4Wh LiPo battery pack slung under center frame with silver contact rails
    CarbonGeo.AddBeveledPrism(FVector(-0.15, 0.0, -1.04), 1.72, 0.96, 0.50, 0.22, 0.94);
    MetalGeo.AddBox(FVector(-0.15,  0.98, -1.04), FVector(1.32, 0.07, 0.22));
    MetalGeo.AddBox(FVector(-0.15, -0.98, -1.04), FVector(1.32, 0.07, 0.22));

    // Dual curved landing skids below battery (touch Z = -2.40 cm)
    for (double SideY : { -1.65, 1.65 })
    {
        CarbonGeo.AddStrut(FVector(-1.80, SideY, -2.24), FVector(2.00, SideY, -2.24), 0.17, 0.17);
        CarbonGeo.AddStrut(FVector(-1.05, SideY * 0.75, -0.48), FVector(-1.15, SideY, -2.24), 0.15, 0.15);
        CarbonGeo.AddStrut(FVector( 1.05, SideY * 0.75, -0.48), FVector( 1.15, SideY, -2.24), 0.15, 0.15);
    }

    // Front optical micro-gimbal camera pod (+X nose)
    CarbonGeo.AddBeveledPrism(FVector(2.50, 0.0, -0.08), 0.68, 0.82, 0.60, 0.18, 0.90);
    MetalGeo.AddCylinder(FVector(3.10, 0.0, -0.08), 0.46, 0.12, 14);
    LensGeo.AddBeveledPrism(FVector(3.20, 0.0, -0.08), 0.22, 0.38, 0.38, 0.11, 0.90);

    // 4 Tapered X-Frame Carbon Arms + Full-Enclosed Ducted Propeller Shrouds + Brushless Motor Bells
    // Max outer XY extent = 4.9*cos(45) + 2.92 = 6.385 cm (8.6 + 6.385 = 14.985 cm < 17.8 cm < 18.0 cm CAD pad!)
    static constexpr double ArmAngles[4] = { 0.785398, 2.356194, -2.356194, -0.785398 };
    static constexpr double MotorRadiusCm = 4.9;
    for (int32 M = 0; M < 4; ++M)
    {
        const double Ang = ArmAngles[M];
        const FVector MotorPos(FMath::Cos(Ang) * MotorRadiusCm, FMath::Sin(Ang) * MotorRadiusCm, 0.18);
        const FVector RootPos(FMath::Cos(Ang) * 1.75, FMath::Sin(Ang) * 1.50, 0.0);
        // Main carbon arm + lower reinforcement strut
        CarbonGeo.AddStrut(RootPos, MotorPos, 0.36, 0.23);
        CarbonGeo.AddStrut(RootPos + FVector(0, 0, -0.34), MotorPos + FVector(0, 0, -0.38), 0.20, 0.14);

        // Full-enclosed circular ducted propeller shroud (outer R = 2.85cm, inner R = 2.45cm, H = 1.36cm)
        CarbonGeo.AddHollowCylinder(MotorPos + FVector(0, 0, 0.32), 2.45, 2.85, 0.68, 24);
        // Team-colored outer trim accent ring on each shroud
        TeamGeo.AddHollowCylinder(MotorPos + FVector(0, 0, 0.84), 2.55, 2.92, 0.16, 24);

        // 3 radial stator struts supporting the shroud ring
        for (int32 St = 0; St < 3; ++St)
        {
            const double SA = Ang + (2.0 * PI * St) / 3.0;
            const FVector RimPt = MotorPos + FVector(FMath::Cos(SA) * 2.55, FMath::Sin(SA) * 2.55, -0.18);
            CarbonGeo.AddStrut(MotorPos + FVector(0, 0, -0.18), RimPt, 0.14, 0.11);
        }

        // Brushed-aluminum brushless motor bell
        MetalGeo.AddCylinder(MotorPos + FVector(0, 0, 0.22), 0.66, 0.42, 16);
    }

    CarbonGeo.Apply(*FrameMesh, 0);
    CanopyGeo.Apply(*FrameMesh, 1);
    MetalGeo.Apply(*FrameMesh, 2);
    TeamGeo.Apply(*FrameMesh, 3);
    LensGeo.Apply(*FrameMesh, 4);
    if (CarbonMat) FrameMesh->SetMaterial(0, CarbonMat);
    if (CanopyMat) FrameMesh->SetMaterial(1, CanopyMat);
    if (MetalMat)  FrameMesh->SetMaterial(2, MetalMat);
    if (TeamMat)   FrameMesh->SetMaterial(3, TeamMat);
    if (LensMat)   FrameMesh->SetMaterial(4, LensMat);
    FrameMesh->RegisterComponent();

    // 4 animated spinning twin-blade rotors inside the shrouds
    for (int32 M = 0; M < 4; ++M)
    {
        const double Ang = ArmAngles[M];
        const FVector RotorHubPos(FMath::Cos(Ang) * MotorRadiusCm, FMath::Sin(Ang) * MotorRadiusCm, 0.85);
        auto* RotorPivot = AddComp<USceneComponent>(*Display, Body);
        RotorPivot->SetRelativeLocation(RotorHubPos);
        RotorPivot->RegisterComponent();

        auto* RotorMesh = AddProcMesh(*Display, *RotorPivot, false);
        FGeoBuilder BladeGeo, HubGeo;
        // Twin swept aerodynamic rotor blades (span 4.5 cm inside 4.9 cm inner duct diameter)
        BladeGeo.AddBox(FVector( 1.18, 0.0, 0.0), FVector(1.08, 0.28, 0.05));
        BladeGeo.AddBox(FVector(-1.18, 0.0, 0.0), FVector(1.08, 0.28, 0.05));
        HubGeo.AddCylinder(FVector::ZeroVector, 0.34, 0.18, 12);
        BladeGeo.Apply(*RotorMesh, 0);
        HubGeo.Apply(*RotorMesh, 1);
        if (CanopyMat) RotorMesh->SetMaterial(0, CanopyMat);
        if (MetalMat)  RotorMesh->SetMaterial(1, MetalMat);
        RotorMesh->RegisterComponent();
        OutRig.Rotors[M] = RotorPivot;
    }

    // RMUC 2027 Top Navigation Appearance Light Dome (hemisphere + crisp emissive glow)
    auto* DomeMesh = AddProcMesh(*Display, *Body, false);
    FGeoBuilder DomeGeo;
    DomeGeo.AddHemisphere(FVector(0.10, 0.0, 1.32), 1.12, 6, 18);
    DomeGeo.Apply(*DomeMesh, 0);
    auto* DomeMat = RMUCArmorPresentation::MakeEmitter(*Display, bRed, 3.2f);
    if (DomeMat) DomeMesh->SetMaterial(0, DomeMat);
    DomeMesh->RegisterComponent();
    OutRig.NavDomeMat = DomeMat;

    // Side battery charge indicator strip on the 4Wh LiPo pack
    auto* BattMesh = AddProcMesh(*Display, *Body, false);
    FGeoBuilder BattGeo;
    BattGeo.AddBox(FVector(-1.88, 0.0, -1.04), FVector(0.12, 0.66, 0.20));
    BattGeo.Apply(*BattMesh, 0);
    auto* BattMat = RMUCArmorPresentation::MakeEmitter(*Display, bRed, 2.0f);
    if (BattMat) BattMesh->SetMaterial(0, BattMat);
    BattMesh->RegisterComponent();
    OutRig.BattLedMat = BattMat;

    // Subtle local navigation glow light
    OutRig.NavLight = RMUCArmorPresentation::AddPointLight(
        *Display, *Body, FVector(0.1, 0.0, 3.2), TeamCol, 65.0f, 2.5f);

    // Sleek dive-strike wake trail ribbon (world-space procedural strip attached to actor root)
    auto* Trail = AddProcMesh(*Display, *Root, false);
    auto* TrailMat = RMUCArmorPresentation::MakeEmitter(*Display, bRed, 2.6f);
    if (TrailMat) Trail->SetMaterial(0, TrailMat);
    Trail->SetVisibility(false);
    Trail->RegisterComponent();
    OutRig.TrailMesh = Trail;
    OutRig.TrailMat = TrailMat;

    const FRMUCAerialVec3 Dock = FRMUCAerialSystemRules::BayDockPosCm(bRed, SlotIndex);
    Display->SetActorLocation(FVector(Dock.X, Dock.Y, Dock.Z));
    OutRig.Actor = Display;
    OutRig.BodyRoot = Body;
    return true;
}

void FRMUCAerialVisualSystem::UpdateTrail(FDroneRig& Rig, const FVector& WorldPosCm, bool bActiveDive, double SimTimeSec)
{
    UProceduralMeshComponent* Mesh = Rig.TrailMesh.Get();
    AActor* Owner = Rig.Actor.Get();
    if (!Mesh || !Owner) return;

    if (!bActiveDive)
    {
        if (Rig.TrailPoints.Num() > 0)
        {
            Rig.TrailPoints.Reset();
            Mesh->SetVisibility(false);
        }
        return;
    }

    if (SimTimeSec - Rig.LastTrailSampleSec >= 0.035 || Rig.TrailPoints.IsEmpty())
    {
        Rig.LastTrailSampleSec = SimTimeSec;
        Rig.TrailPoints.Add(WorldPosCm);
        if (Rig.TrailPoints.Num() > 14) Rig.TrailPoints.RemoveAt(0);
    }

    if (Rig.TrailPoints.Num() < 2) return;
    const FVector ActorLoc = Owner->GetActorLocation();
    TArray<FVector> Verts;
    TArray<FVector> Norms;
    TArray<int32> Tris;
    const int32 N = Rig.TrailPoints.Num();
    Verts.Reserve(N * 2);
    Norms.Reserve(N * 2);
    for (int32 I = 0; I < N; ++I)
    {
        const float Frac = float(I) / float(N - 1);
        const double HalfW = 1.2 + 5.5 * Frac;
        const FVector LocalP = Rig.TrailPoints[I] - ActorLoc;
        const FVector Tangent = (I + 1 < N)
            ? (Rig.TrailPoints[I + 1] - Rig.TrailPoints[I]).GetSafeNormal()
            : (Rig.TrailPoints[I] - Rig.TrailPoints[I - 1]).GetSafeNormal();
        const FVector Side = FVector::CrossProduct(Tangent, FVector::UpVector).GetSafeNormal();
        const FVector WidthVec = Side.IsNearlyZero() ? FVector(0, 1, 0) : Side;
        Verts.Add(LocalP - WidthVec * HalfW);
        Verts.Add(LocalP + WidthVec * HalfW);
        Norms.Add(FVector::UpVector);
        Norms.Add(FVector::UpVector);
        if (I > 0)
        {
            const int32 B = (I - 1) * 2;
            Tris.Append({ B, B + 1, B + 3, B, B + 3, B + 2, B, B + 3, B + 1, B, B + 2, B + 3 });
        }
    }
    Mesh->CreateMeshSection_LinearColor(0, Verts, Tris, Norms, {}, {}, {}, false);
    if (!Mesh->IsVisible()) Mesh->SetVisibility(true);
}

void FRMUCAerialVisualSystem::Sync(const FRMUCAerialSystemRules& Rules, double SimTimeSec)
{
    if (!bSpawned) return;
    const FLinearColor MintCol(0.18f, 0.92f, 0.62f);
    const FLinearColor AmberCol(1.0f, 0.66f, 0.14f);
    const FLinearColor RedAlertCol(1.0f, 0.10f, 0.12f);

    for (int32 T = 0; T < 2; ++T)
    {
        const bool bRed = (T == 0);
        const FLinearColor TeamCol = RMUCArmorPresentation::TeamColor(bRed);
        const float TowerPulse = 1.6f + 0.8f * static_cast<float>(FMath::Sin(SimTimeSec * 3.0 + T * 1.5));
        SetEmitterColor(Hangars[T].OpticalTowerMat.Get(), TeamCol, TowerPulse);

        for (int32 I = 0; I < FRMUCAerialSystemRules::DronesPerTeam; ++I)
        {
            const FRMUCAerialDrone& D = Rules.Teams[T].Drones[I];
            FDroneRig& Rig = Drones[T][I];
            AActor* Actor = Rig.Actor.Get();
            USceneComponent* Body = Rig.BodyRoot.Get();
            if (!IsValid(Actor) || !IsValid(Body)) continue;

            const FVector PosCm(D.PosCm.X, D.PosCm.Y, D.PosCm.Z);
            Actor->SetActorLocation(PosCm);
            const FRotator BodyRot(
                FMath::RadiansToDegrees(D.PitchRad),
                FMath::RadiansToDegrees(D.YawRad),
                FMath::RadiansToDegrees(D.RollRad));
            Body->SetRelativeRotation(BodyRot);

            // Spin counter-rotating quadcopter blades proportional to live RPM
            for (int32 M = 0; M < 4; ++M)
            {
                if (USceneComponent* Rotor = Rig.Rotors[M].Get())
                {
                    const double DirSign = (M % 2 == 0) ? 1.0 : -1.0;
                    Rotor->SetRelativeRotation(FRotator(0.0, FMath::RadiansToDegrees(D.RotorPhaseRad * DirSign), 0.0));
                }
            }

            // Dynamic RMUC 2027 Top Navigation Light Dome + Hangar Bay LED Strip
            FLinearColor DomeCol = TeamCol;
            float DomeGain = 2.6f;
            float LightCandela = 3.5f;
            FLinearColor BayCol = MintCol;
            float BayGain = 1.8f;

            if (D.IsGrounded())
            {
                DomeCol = RedAlertCol;
                DomeGain = 0.45f;
                LightCandela = 0.0f;
                BayCol = RedAlertCol;
                BayGain = 2.2f;
            }
            else if (D.State == ERMUCAerialState::DiveStrike || D.ImpactFlashSec > 0.0)
            {
                const bool bStrobe = FMath::Fmod(SimTimeSec * 14.0, 1.0) > 0.35;
                DomeCol = D.ImpactFlashSec > 0.0 ? FLinearColor(1.0f, 0.92f, 0.55f) : TeamCol;
                DomeGain = bStrobe ? 7.5f : 2.2f;
                LightCandela = bStrobe ? 10.0f : 3.0f;
                BayCol = TeamCol;
                BayGain = 2.6f;
            }
            else if (D.State == ERMUCAerialState::ReturningToBase)
            {
                const float Pulse = 1.5f + 1.5f * static_cast<float>(FMath::Sin(SimTimeSec * 8.0));
                DomeCol = AmberCol;
                DomeGain = Pulse;
                LightCandela = 3.5f;
                BayCol = AmberCol;
                BayGain = Pulse;
            }
            else if (D.State == ERMUCAerialState::Recharging)
            {
                const float Pulse = 0.8f + 1.2f * static_cast<float>(FMath::Sin(SimTimeSec * 4.5));
                DomeCol = AmberCol;
                DomeGain = Pulse;
                LightCandela = 1.2f;
                BayCol = AmberCol;
                BayGain = Pulse * 1.3f;
            }
            else if (D.State == ERMUCAerialState::DockedReady)
            {
                DomeCol = TeamCol;
                DomeGain = 1.2f;
                LightCandela = 1.0f;
                BayCol = MintCol;
                BayGain = 2.2f;
            }
            else
            {
                // Airborne patrol / takeoff / approach
                BayCol = TeamCol;
                BayGain = 1.6f;
            }

            SetEmitterColor(Rig.NavDomeMat.Get(), DomeCol, DomeGain);
            RMUCArmorPresentation::SetPointLight(Rig.NavLight.Get(), DomeCol, LightCandela);
            SetEmitterColor(Hangars[T].BayLedMats[I].Get(), BayCol, BayGain);

            // Battery LED color on LiPo pack: green >50%, amber 22..50%, red <=22%
            const double BF = D.BatteryFraction();
            const FLinearColor BattCol = BF > 0.50 ? MintCol : (BF > 0.22 ? AmberCol : RedAlertCol);
            SetEmitterColor(Rig.BattLedMat.Get(), BattCol, 2.2f);

            const bool bShowWake = (D.State == ERMUCAerialState::DiveStrike || D.State == ERMUCAerialState::PullUp);
            UpdateTrail(Rig, PosCm, bShowWake, SimTimeSec);
        }
    }
}
