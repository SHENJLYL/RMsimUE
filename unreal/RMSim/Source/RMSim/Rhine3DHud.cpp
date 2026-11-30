#include "Rhine3DHud.h"

#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "InputCoreTypes.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Framework/Application/SlateApplication.h"
#include "Fonts/FontMeasure.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBackgroundBlur.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SConstraintCanvas.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

namespace Rhine3DInternal
{
    static constexpr int32 NumBlurSlots = 10;

    bool IsOutpostPreviewEnabled()
    {
#if WITH_DEV_AUTOMATION_TESTS
        static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("RhineHudOutpostPreview"));
        return bEnabled;
#else
        return false;
#endif
    }

    inline FColor Col8(uint8 R, uint8 G, uint8 B, uint8 A = 255) { return FColor(R, G, B, A); }
    inline FLinearColor LinCol(uint8 R, uint8 G, uint8 B, uint8 A = 255) { return FLinearColor::FromSRGBColor(FColor(R, G, B, A)); }

    // Rhine Lab High-Contrast Optical Glass Palette
    const FColor C_Ivory      = Col8(252, 252, 248, 255);
    const FColor C_IvorySoft  = Col8(242, 244, 240, 252);
    const FColor C_Sage       = Col8(212, 226, 224, 248);
    const FColor C_SageDark   = Col8(156, 174, 172, 235);
    const FColor C_Gold       = Col8(236, 198, 146, 252);
    const FColor C_GoldHi     = Col8(255, 224, 176, 255);
    const FColor C_Teal       = Col8(98,  208, 232, 255);
    const FColor C_TealDeep   = Col8(42,  140, 172, 255);
    const FColor C_Verm       = Col8(252, 128, 72,  255);
    const FColor C_VermDeep   = Col8(224, 76,  42,  255);
    const FColor C_Mint       = Col8(96,  214, 168, 255);
    const FColor C_MintHi     = Col8(152, 242, 206, 255);
    const FColor C_Crimson    = Col8(245, 82,  72,  255);
    const FColor C_NeutralGry = Col8(186, 196, 200, 242);

    inline FSlateFontInfo MakeRhineFont(int32 Size, bool bBold)
    {
        static const FString BoldPath = TEXT("C:/Windows/Fonts/msyhbd.ttc");
        static const FString RegPath  = TEXT("C:/Windows/Fonts/msyh.ttc");
        static const bool bHasBold = FPaths::FileExists(BoldPath);
        static const bool bHasReg  = FPaths::FileExists(RegPath);

        FSlateFontInfo FontInfo = (bBold && bHasBold)
            ? FSlateFontInfo(BoldPath, Size)
            : ((!bBold && bHasReg) ? FSlateFontInfo(RegPath, Size)
            : (bHasBold ? FSlateFontInfo(BoldPath, Size)
            : FCoreStyle::GetDefaultFontStyle(bBold ? "Bold" : "Regular", Size)));
        FontInfo.OutlineSettings.OutlineSize = 1;
        FontInfo.OutlineSettings.OutlineColor = FLinearColor(0.01f, 0.015f, 0.02f, 0.92f);
        return FontInfo;
    }

    inline FVector3f Rot3D(float X, float Y, float Z, float Rx, float Ry, float Rz)
    {
        float C = FMath::Cos(Rz), Si = FMath::Sin(Rz);
        const float X1 = X * C - Y * Si, Y1 = X * Si + Y * C, Z1 = Z;
        C = FMath::Cos(Ry); Si = FMath::Sin(Ry);
        const float X2 = X1 * C + Z1 * Si, Y2 = Y1, Z2 = -X1 * Si + Z1 * C;
        C = FMath::Cos(Rx); Si = FMath::Sin(Rx);
        return FVector3f(X2, Y2 * C - Z2 * Si, Y2 * Si + Z2 * C);
    }

    inline FVector2f Proj3D(const FVector3f& P, float CX, float CY, float Fov, float Dist)
    {
        const float Denom = FMath::Max(0.25f, Dist + P.Z);
        const float Sc = Fov / Denom;
        return FVector2f(CX + P.X * Sc, CY + P.Y * Sc);
    }

    inline float EaseRhineOut(float T)
    {
        T = FMath::Clamp(T, 0.0f, 1.0f);
        return 1.0f - FMath::Pow(1.0f - T, 4.0f);
    }

    inline FColor TeamColor8(int32 TeamSign, uint8 Alpha = 248)
    {
        if (TeamSign > 0) return Col8(238, 126, 62, Alpha);
        if (TeamSign < 0) return Col8(94, 188, 200, Alpha);
        return Col8(221, 183, 136, Alpha);
    }

    struct FPanel3DBounds
    {
        FVector2f MinPt = FVector2f::ZeroVector;
        FVector2f MaxPt = FVector2f::ZeroVector;
        bool bVisible = false;
    };
}

// =============================================================================
// LAYER 1: CUSTOM SLATE 3D OPTICAL HUD CANVAS (RENDERS ON TOP OF SBackgroundBlur!)
// =============================================================================
class SRhine3DHudCanvasLayer : public SLeafWidget
{
public:
    SLATE_BEGIN_ARGS(SRhine3DHudCanvasLayer) {}
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs, FRhine3DHudController* InOwner, TArray<Rhine3DInternal::FPanel3DBounds>* InBlurBounds)
    {
        Owner = InOwner;
        BlurBounds = InBlurBounds;
        SetVisibility(EVisibility::HitTestInvisible);
        VertScratch.Reserve(1024);
        IdxScratch.Reserve(2048);
        LineScratch.Reserve(128);
        MinimapBrush.DrawAs = ESlateBrushDrawType::Image;
        MinimapBrush.Tiling = ESlateBrushTileType::NoTile;
    }

    virtual FVector2D ComputeDesiredSize(float) const override { return FVector2D::ZeroVector; }

    virtual int32 OnPaint(
        const FPaintArgs& Args,
        const FGeometry& AllottedGeometry,
        const FSlateRect& MyCullingRect,
        FSlateWindowElementList& OutDrawElements,
        int32 LayerId,
        const FWidgetStyle& InWidgetStyle,
        bool bParentEnabled) const override
    {
        using namespace Rhine3DInternal;
        if (!Owner || !Owner->IsEnabled()) return LayerId;

        const FVector2f ViewSize = AllottedGeometry.GetLocalSize();
        if (ViewSize.X < 64.0f || ViewSize.Y < 64.0f) return LayerId;

        const float W = ViewSize.X;
        const float H = ViewSize.Y;
        const float S = FMath::Clamp(FMath::Min(W / 1920.0f, H / 1080.0f), 0.58f, 1.5f);
        const float CX = W * 0.5f;
        const float CY = H * 0.5f;
        const float T = Owner->ElapsedSec;

        const FRhine3DHudState& St = Owner->GetDisplayState();
        const FSlateRenderTransform& RT = AllottedGeometry.GetAccumulatedRenderTransform();
        const FSlateBrush* WhiteBrush = FCoreStyle::Get().GetBrush("WhiteBrush");
        const FSlateResourceHandle WhiteHandle = FSlateApplication::Get().GetRenderer()->GetResourceHandle(*WhiteBrush);

        if (BlurBounds && BlurBounds->Num() == NumBlurSlots)
        {
            for (FPanel3DBounds& B : *BlurBounds) B.bVisible = false;
        }

        auto DrawPoly = [&](const FVector2f* Pts, int32 Count, const FColor* Cols)
        {
            if (Count < 3) return;
            VertScratch.Reset();
            IdxScratch.Reset();
            for (int32 I = 0; I < Count; ++I)
                VertScratch.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RT, Pts[I], FVector2f(0.f, 0.f), Cols[I]));
            for (int32 I = 1; I < Count - 1; ++I)
            {
                IdxScratch.Add(0); IdxScratch.Add(static_cast<SlateIndex>(I)); IdxScratch.Add(static_cast<SlateIndex>(I + 1));
            }
            FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, WhiteHandle, VertScratch, IdxScratch, nullptr, 0, 0);
        };

        auto DrawSolidPoly = [&](const FVector2f* Pts, int32 Count, const FColor& Col)
        {
            if (Count < 3) return;
            VertScratch.Reset();
            IdxScratch.Reset();
            for (int32 I = 0; I < Count; ++I)
                VertScratch.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RT, Pts[I], FVector2f(0.f, 0.f), Col));
            for (int32 I = 1; I < Count - 1; ++I)
            {
                IdxScratch.Add(0); IdxScratch.Add(static_cast<SlateIndex>(I)); IdxScratch.Add(static_cast<SlateIndex>(I + 1));
            }
            FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, WhiteHandle, VertScratch, IdxScratch, nullptr, 0, 0);
        };

        auto DrawLineSeg = [&](const FVector2f& A, const FVector2f& B, const FLinearColor& Col, float Thick = 1.0f)
        {
            LineScratch.Reset();
            LineScratch.Add(FVector2D(A.X, A.Y));
            LineScratch.Add(FVector2D(B.X, B.Y));
            FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 1, AllottedGeometry.ToPaintGeometry(),
                LineScratch, ESlateDrawEffect::None, Col, true, Thick);
        };

        auto DrawPolyline = [&](const FVector2f* Pts, int32 Count, const FLinearColor& Col, float Thick = 1.0f, bool bClose = false)
        {
            if (Count < 2) return;
            LineScratch.Reset();
            for (int32 I = 0; I < Count; ++I) LineScratch.Add(FVector2D(Pts[I].X, Pts[I].Y));
            if (bClose) LineScratch.Add(FVector2D(Pts[0].X, Pts[0].Y));
            FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 1, AllottedGeometry.ToPaintGeometry(),
                LineScratch, ESlateDrawEffect::None, Col, true, Thick);
        };

        auto MeasureTextW = [&](const FString& Txt, int32 FontSize, bool bBold) -> float
        {
            const int32 ScaledSize = FMath::Max(8, FMath::RoundToInt(FontSize * S));
            const FSlateFontInfo FontInfo = MakeRhineFont(ScaledSize, bBold);
            const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
            return static_cast<float>(Measure->Measure(Txt, FontInfo).X);
        };

        auto DrawTextEx = [&](const FString& Txt, const FVector2f& Pos, int32 FontSize, bool bBold, const FColor& Col, int32 AlignX = -1)
        {
            const int32 ScaledSize = FMath::Max(8, FMath::RoundToInt(FontSize * S));
            const FSlateFontInfo FontInfo = MakeRhineFont(ScaledSize, bBold);
            FVector2f DrawPos = Pos;
            if (AlignX >= 0)
            {
                const TSharedRef<FSlateFontMeasure> Measure = FSlateApplication::Get().GetRenderer()->GetFontMeasureService();
                const FVector2D Sz = Measure->Measure(Txt, FontInfo);
                if (AlignX == 0) DrawPos.X -= static_cast<float>(Sz.X) * 0.5f;
                else if (AlignX == 1) DrawPos.X -= static_cast<float>(Sz.X);
            }
            // Crisp dark drop shadow for maximum legibility against bright arena surfaces
            FSlateDrawElement::MakeText(
                OutDrawElements, LayerId + 2,
                AllottedGeometry.ToPaintGeometry(FVector2f(W, H), FSlateLayoutTransform(DrawPos + FVector2f(1.2f * S, 1.2f * S))),
                Txt, FontInfo, ESlateDrawEffect::None, FLinearColor(0.0f, 0.0f, 0.0f, 0.78f * (Col.A / 255.0f)));
            FSlateDrawElement::MakeText(
                OutDrawElements, LayerId + 2,
                AllottedGeometry.ToPaintGeometry(FVector2f(W, H), FSlateLayoutTransform(DrawPos)),
                Txt, FontInfo, ESlateDrawEffect::None, FLinearColor::FromSRGBColor(Col));
        };

        auto DrawArcStrip = [&](const FVector2f& Center, float RIn, float ROut, float DegA, float DegB,
            const FColor& ColA, const FColor& ColB, int32 Segs)
        {
            VertScratch.Reset();
            IdxScratch.Reset();
            for (int32 I = 0; I <= Segs; ++I)
            {
                const float U = float(I) / float(Segs);
                const float Rad = FMath::DegreesToRadians(FMath::Lerp(DegA, DegB, U));
                const float Ca = FMath::Cos(Rad), Sa = FMath::Sin(Rad);
                const FColor C(
                    FMath::Lerp(ColA.R, ColB.R, U), FMath::Lerp(ColA.G, ColB.G, U),
                    FMath::Lerp(ColA.B, ColB.B, U), FMath::Lerp(ColA.A, ColB.A, U));
                VertScratch.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RT, FVector2f(Center.X + Ca * RIn,  Center.Y + Sa * RIn),  FVector2f(0.f, 0.f), C));
                VertScratch.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RT, FVector2f(Center.X + Ca * ROut, Center.Y + Sa * ROut), FVector2f(0.f, 0.f), C));
            }
            for (int32 I = 0; I < Segs; ++I)
            {
                const SlateIndex Base = static_cast<SlateIndex>(I * 2);
                IdxScratch.Add(Base); IdxScratch.Add(Base + 1); IdxScratch.Add(Base + 3);
                IdxScratch.Add(Base); IdxScratch.Add(Base + 3); IdxScratch.Add(Base + 2);
            }
            FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, WhiteHandle, VertScratch, IdxScratch, nullptr, 0, 0);
        };

        const float RigShiftX = St.bCommanderMode ? 0.0f : (-Owner->ParX * 16.0f * S + Owner->ShakeX * S);
        const float RigShiftY = St.bCommanderMode ? 0.0f : (-Owner->ParY * 10.0f * S + Owner->ShakeY * S);

        const float BootT = Owner->bBootActive ? Owner->BootProgress : 1.60f;
        const float RingBoot = EaseRhineOut((BootT - 0.35f) / 0.70f);
        const float PanelBoot = EaseRhineOut((BootT - 0.62f) / 0.88f);
        const float PanelAlphaMul = FMath::Clamp(PanelBoot, 0.0f, 1.0f);

        struct FPanel3DTransform
        {
            float AnchorX, AnchorY, PW, PH;
            float YawRad, PitchRad, ZOff, Fov;
            FVector2f Map(float U, float V) const
            {
                const float LX = (U - 0.5f) * PW;
                const float LY = (V - 0.5f) * PH;
                const FVector3f R = Rot3D(LX, LY, 0.0f, PitchRad, YawRad, 0.0f);
                const float Den = FMath::Max(200.0f, Fov + R.Z + ZOff);
                const float Sc = Fov / Den;
                return FVector2f(AnchorX + R.X * Sc, AnchorY + R.Y * Sc);
            }
        };

        auto DrawTiltedGlassPanel = [&](int32 BlurSlotIdx, const FPanel3DTransform& P3, float ChamferPx, float AlphaScale = 1.0f)
        {
            const float EffA = PanelAlphaMul * AlphaScale;
            if (EffA < 0.02f) return;
            const float Cu = FMath::Clamp(ChamferPx / FMath::Max(1.0f, P3.PW), 0.0f, 0.25f);
            const float Cv = FMath::Clamp(ChamferPx / FMath::Max(1.0f, P3.PH), 0.0f, 0.25f);
            const FVector2f Poly[6] = {
                P3.Map(0.0f, 0.0f), P3.Map(1.0f - Cu, 0.0f), P3.Map(1.0f, Cv),
                P3.Map(1.0f, 1.0f), P3.Map(Cu, 1.0f), P3.Map(0.0f, 1.0f - Cv)
            };
            if (BlurBounds && BlurSlotIdx >= 0 && BlurSlotIdx < BlurBounds->Num())
            {
                FVector2f Mn(1e9f, 1e9f), Mx(-1e9f, -1e9f);
                for (int32 I = 0; I < 6; ++I)
                {
                    Mn.X = FMath::Min(Mn.X, Poly[I].X); Mn.Y = FMath::Min(Mn.Y, Poly[I].Y);
                    Mx.X = FMath::Max(Mx.X, Poly[I].X); Mx.Y = FMath::Max(Mx.Y, Poly[I].Y);
                }
                (*BlurBounds)[BlurSlotIdx].MinPt = Mn;
                (*BlurBounds)[BlurSlotIdx].MaxPt = Mx;
                (*BlurBounds)[BlurSlotIdx].bVisible = (EffA > 0.25f);
            }
            // Deepened smoked optical glass for high contrast while retaining frosted GPU blur depth
            const FColor TopL = Col8(34, 42, 44, static_cast<uint8>(182 * EffA));
            const FColor MidG = Col8(14, 19, 21, static_cast<uint8>(208 * EffA));
            const FColor BotR = Col8(9,  12, 14, static_cast<uint8>(226 * EffA));
            const FColor PolyCols[6] = { TopL, MidG, MidG, BotR, BotR, MidG };
            DrawPoly(Poly, 6, PolyCols);
            DrawPolyline(Poly, 6, LinCol(244, 243, 235, static_cast<uint8>(122 * EffA)), 1.1f, true);
            const FVector2f RimMid = P3.Map((1.0f - Cu) * 0.52f, 0.0f);
            DrawLineSeg(Poly[0], RimMid, LinCol(248, 248, 242, static_cast<uint8>(235 * EffA)), 1.5f);
            DrawLineSeg(RimMid, Poly[1], LinCol(236, 198, 146, static_cast<uint8>(165 * EffA)), 1.2f);
            DrawLineSeg(Poly[0], P3.Map(0.0f, 0.45f), LinCol(244, 243, 235, static_cast<uint8>(150 * EffA)), 1.1f);
        };

        auto DrawPanelQuad = [&](const FPanel3DTransform& P3, float U0, float V0, float U1, float V1, const FColor& ColA, const FColor& ColB)
        {
            const FVector2f Q[4] = { P3.Map(U0, V0), P3.Map(U1, V0), P3.Map(U1, V1), P3.Map(U0, V1) };
            const FColor QC[4] = { ColA, ColB, ColB, ColA };
            DrawPoly(Q, 4, QC);
        };

        // Subtle Layer-1 outer optical reference frame
        const FLinearColor FrameCol = LinCol(244, 243, 235, 24);
        DrawLineSeg(FVector2f(16 * S, 16 * S), FVector2f(W - 16 * S, 16 * S), FrameCol, 1.0f);
        DrawLineSeg(FVector2f(16 * S, H - 16 * S), FVector2f(W - 16 * S, H - 16 * S), FrameCol, 1.0f);
        DrawLineSeg(FVector2f(16 * S, 16 * S), FVector2f(16 * S, H - 16 * S), FrameCol, 1.0f);
        DrawLineSeg(FVector2f(W - 16 * S, 16 * S), FVector2f(W - 16 * S, H - 16 * S), FrameCol, 1.0f);
        DrawTextEx(TEXT("+"), FVector2f(12 * S, 9 * S), 10, false, Col8(244, 243, 235, 110));
        DrawTextEx(TEXT("+"), FVector2f(W - 22 * S, H - 23 * S), 10, false, Col8(244, 243, 235, 110));

        // =====================================================================
        // 01. TOP CURVED 3D TELEMETRY HEADER (BASE HP + DEDICATED OUTPOST HP & CAPTURE STATE + 5 UNITS)
        // =====================================================================
        const float BootZSlide = (1.0f - PanelBoot) * 260.0f * S;
        const float BootYDrop  = (1.0f - PanelBoot) * -42.0f * S;
        const float TopW = FMath::Min(1220.0f * S, W * 0.92f);
        const float ClockW = 224.0f * S;
        const float WingGap = 12.0f * S;
        const float WingW = (TopW - ClockW - WingGap * 2.0f) * 0.5f;
        const float TopH = 114.0f * S;
        const float TopCY = 16.0f * S + TopH * 0.5f + RigShiftY * 0.45f + BootYDrop;

        const FPanel3DTransform PTopL = { CX - ClockW * 0.5f - WingGap - WingW * 0.5f + RigShiftX * 0.5f, TopCY, WingW, TopH,
            FMath::DegreesToRadians(-8.0f), FMath::DegreesToRadians(6.5f), BootZSlide, 1450.0f * S };
        const FPanel3DTransform PTopC = { CX + RigShiftX * 0.5f, TopCY - 2.0f * S, ClockW, TopH,
            0.0f, FMath::DegreesToRadians(6.5f), BootZSlide, 1450.0f * S };
        const FPanel3DTransform PTopR = { CX + ClockW * 0.5f + WingGap + WingW * 0.5f + RigShiftX * 0.5f, TopCY, WingW, TopH,
            FMath::DegreesToRadians(8.0f), FMath::DegreesToRadians(6.5f), BootZSlide, 1450.0f * S };

        DrawTiltedGlassPanel(0, PTopL, 9.0f * S);
        DrawTiltedGlassPanel(1, PTopC, 12.0f * S);
        DrawTiltedGlassPanel(2, PTopR, 9.0f * S);

        // Apply optional simulated Outpost Capture preview mode (for [O] button testing)
        FRhine3DOutpostState EffRedPost = St.RedOutpost;
        FRhine3DOutpostState EffBluePost = St.BlueOutpost;
        if (Owner->GetSimOutpostMode() == 1)
        {
            EffRedPost.Hp = 420;
            EffRedPost.bControllerRed = true;
            EffRedPost.bFullControl = false;
            EffRedPost.TransitionPct = 0.62f;
            EffRedPost.PhaseLabel = TEXT("CAPTURING");
        }
        else if (Owner->GetSimOutpostMode() == 2)
        {
            EffRedPost.Hp = 1000;
            EffRedPost.bOwnerRed = false;
            EffRedPost.bControllerRed = false;
            EffRedPost.bFullControl = true;
            EffRedPost.TransitionPct = 1.0f;
            EffRedPost.PhaseLabel = TEXT("CAPTURED");
        }

        auto DrawOutpostStrip = [&](const FPanel3DTransform& P3, bool bSiteRed, const FRhine3DOutpostState& Post, float GhostPct)
        {
            const bool bControlledByEnemy = Post.bControllerRed != bSiteRed;
            const bool bDestroyed = (Post.Hp <= 0);
            const bool bContested = Post.PhaseLabel == TEXT("CONTESTED");
            const bool bReturning = Post.PhaseLabel == TEXT("RETURNING");
            const bool bCapturing = Post.PhaseLabel == TEXT("CAPTURING");
            const bool bTransitioning = Post.TransitionPct > 0.01f;

            // Outpost bar fill color reflects CURRENT OWNER (switches to enemy faction color when captured/rebuilt!)
            const FColor OwnerColA = bDestroyed ? C_NeutralGry : (Post.bOwnerRed ? C_VermDeep : C_TealDeep);
            const FColor OwnerColB = bDestroyed ? C_NeutralGry : (Post.bOwnerRed ? C_Verm : C_Teal);
            const FColor CtrlCol   = Post.bControllerRed ? C_Verm : C_Teal;

            // Strip container background (highlights with enemy border glow when captured!)
            DrawPanelQuad(P3, 0.03f, 0.34f, 0.97f, 0.57f,
                bControlledByEnemy ? Col8(CtrlCol.R, CtrlCol.G, CtrlCol.B, 34) : Col8(244, 243, 235, 16),
                bControlledByEnemy ? Col8(CtrlCol.R, CtrlCol.G, CtrlCol.B, 22) : Col8(244, 243, 235, 16));
            const FVector2f BoxPts[4] = { P3.Map(0.03f, 0.34f), P3.Map(0.97f, 0.34f), P3.Map(0.97f, 0.57f), P3.Map(0.03f, 0.57f) };
            DrawPolyline(BoxPts, 4,
                bControlledByEnemy ? FLinearColor::FromSRGBColor(CtrlCol) : (bTransitioning ? LinCol(240, 210, 168, 220) : LinCol(244, 243, 235, 48)),
                bControlledByEnemy ? 1.5f : 0.9f, true);

            // Outpost HP bar (inner left/right portion)
            const float BarU0 = 0.042f, BarU1 = 0.68f;
            DrawPanelQuad(P3, BarU0, 0.48f, BarU1, 0.54f, Col8(244, 243, 235, 26), Col8(244, 243, 235, 26));
            const float HpPct = FMath::Clamp(float(Post.Hp) / float(FMath::Max(1, Post.MaxHp)), 0.0f, 1.0f);
            if (GhostPct > HpPct + 0.002f)
            {
                DrawPanelQuad(P3, BarU0, 0.48f, BarU0 + (BarU1 - BarU0) * GhostPct, 0.54f, Col8(244, 243, 235, 185), Col8(244, 243, 235, 185));
            }
            if (HpPct > 0.004f)
            {
                DrawPanelQuad(P3, BarU0, 0.48f, BarU0 + (BarU1 - BarU0) * HpPct, 0.54f, OwnerColA, OwnerColB);
            }

            // Capture / Transition progress bar along very bottom edge of Outpost strip
            if (bTransitioning)
            {
                const FColor ChallCol = Post.bControllerRed ? C_Teal : C_Verm;
                DrawPanelQuad(P3, 0.03f, 0.55f, 0.03f + 0.94f * FMath::Clamp(Post.TransitionPct, 0.0f, 1.0f), 0.57f, ChallCol, C_GoldHi);
            }

            // Outpost text: HP + Explicit Ownership / Capture State Badge!
            const FString HpText = bDestroyed
                ? TEXT("前哨站  已摧毁")
                : FString::Printf(TEXT("前哨站  %d / %d"), Post.Hp, Post.MaxHp);
            DrawTextEx(HpText, P3.Map(0.042f, 0.355f), 8, true, bDestroyed ? C_NeutralGry : C_Ivory);

            FString StateBadge;
            FColor BadgeCol = CtrlCol;
            if (bContested)
            {
                StateBadge = TEXT("双方争夺  计时暂停");
                BadgeCol = C_GoldHi;
            }
            else if (bCapturing || bReturning)
            {
                StateBadge = FString::Printf(TEXT("%s %d%%"), bDestroyed ? TEXT("重建进度") : TEXT("控制易手"),
                    FMath::RoundToInt(Post.TransitionPct * 100));
                BadgeCol = C_GoldHi;
            }
            else if (Post.PhaseLabel == TEXT("DECAYING"))
            {
                StateBadge = FString::Printf(TEXT("夺取进度回退 %d%%"), FMath::RoundToInt(Post.TransitionPct * 100));
                BadgeCol = C_GoldHi;
            }
            else
            {
                StateBadge = FString::Printf(TEXT("%s%s"), Post.bControllerRed ? TEXT("红方") : TEXT("蓝方"),
                    Post.bFullControl ? TEXT("完全控制") : TEXT("临时控制"));
                if (bDestroyed) StateBadge += TEXT("  待重建");
            }
            DrawTextEx(StateBadge, P3.Map(0.955f, 0.385f), 8, true, BadgeCol, 1);
        };

        if (PanelAlphaMul > 0.25f)
        {
            const auto BaseStatus = [](bool bProtected, bool bLargeExposed)
            {
                if (bProtected) return TEXT("护盾保护");
                return bLargeExposed ? TEXT("大装甲展开") : TEXT("仅小装甲可受击");
            };
            // RED Wing: Row 1 Base HP + current damageable armor + Tech Core defense tag.
            const FString RedDefTag = St.RedPermanentDefencePct > 0
                ? FString::Printf(TEXT(" · 核心-%d%%"), St.RedPermanentDefencePct) : FString();
            DrawTextEx(FString::Printf(TEXT("红方阵营%s"), *RedDefTag), PTopL.Map(0.03f, 0.055f), 10, true, C_Verm);
            DrawTextEx(FString::Printf(TEXT("基地 %d  [%s]"), St.RedBaseHp, BaseStatus(St.bRedBaseProtected, St.bRedBaseLargeArmorExposed)),
                PTopL.Map(0.97f, 0.06f), 8, true, St.bRedBaseProtected ? C_IvorySoft : C_GoldHi, 1);
            DrawPanelQuad(PTopL, 0.03f, 0.22f, 0.97f, 0.295f, Col8(244, 243, 235, 34), Col8(244, 243, 235, 34));
            const float RedPct = FMath::Clamp(float(St.RedBaseHp) / float(FMath::Max(1, St.BaseMaxHp)), 0.0f, 1.0f);
            if (Owner->RedBaseGhostPct > RedPct + 0.002f)
                DrawPanelQuad(PTopL, 0.97f - 0.94f * Owner->RedBaseGhostPct, 0.22f, 0.97f, 0.295f, Col8(244, 243, 235, 195), Col8(244, 243, 235, 195));
            if (RedPct > 0.004f)
                DrawPanelQuad(PTopL, 0.97f - 0.94f * RedPct, 0.22f, 0.97f, 0.295f, C_VermDeep, C_Verm);

            // Row 2 Dedicated Outpost HP & Capture State Strip
            DrawOutpostStrip(PTopL, true, EffRedPost, Owner->RedOutpostGhostPct);

            // Row 3: RMUC 2027 Active Ground Roster Unit Cards (4 units: 重装H1, 步兵I3, 步兵I4, 哨兵S7)
            const int32 RedCount = FMath::Min(5, St.RedUnits.Num());
            const float RedStep = RedCount > 0 ? (0.94f / float(RedCount)) : 0.235f;
            for (int32 I = 0; I < RedCount; ++I)
            {
                const auto& U = St.RedUnits[I];
                const float U0 = 0.03f + I * RedStep, U1 = U0 + RedStep - 0.012f;
                DrawPanelQuad(PTopL, U0, 0.62f, U1, 0.93f, Col8(244, 243, 235, 22), Col8(244, 243, 235, 22));
                const FVector2f B[4] = { PTopL.Map(U0, 0.62f), PTopL.Map(U1, 0.62f), PTopL.Map(U1, 0.93f), PTopL.Map(U0, 0.93f) };
                DrawPolyline(B, 4, U.bIsOwnUnit ? LinCol(255, 224, 176, 235) : LinCol(244, 243, 235, 58), U.bIsOwnUnit ? 1.5f : 0.9f, true);
                const bool bMaskRobotHp = St.bDartBlackoutActive || (!St.bCommanderMode && St.bFpvVideoCut);
                DrawTextEx(U.Code, PTopL.Map(U0 + 0.010f, 0.64f), 8, true, (bMaskRobotHp || U.Hp <= 0) ? C_SageDark : C_Ivory);
                DrawTextEx(bMaskRobotHp ? TEXT("---") : (U.Hp > 0 ? FString::FromInt(U.Hp) : TEXT("阵亡")),
                    PTopL.Map(U1 - 0.010f, 0.64f), 8, false, C_Sage, 1);
                const float P = bMaskRobotHp ? 0.0f : FMath::Clamp(float(U.Hp) / float(FMath::Max(1, U.MaxHp)), 0.0f, 1.0f);
                DrawPanelQuad(PTopL, U0 + 0.012f, 0.84f, U1 - 0.012f, 0.89f, Col8(244, 243, 235, 36), Col8(244, 243, 235, 36));
                if (P > 0.01f) DrawPanelQuad(PTopL, U0 + 0.012f, 0.84f, U0 + 0.012f + (U1 - U0 - 0.024f) * P, 0.89f, C_Verm, C_Verm);
            }

            // BLUE Wing: Row 1 Base HP + Protected tag + Tech Core defense tag.
            const FString BlueDefTag = St.BluePermanentDefencePct > 0
                ? FString::Printf(TEXT("核心-%d%% · "), St.BluePermanentDefencePct) : FString();
            DrawTextEx(FString::Printf(TEXT("[%s]  基地 %d"), BaseStatus(St.bBlueBaseProtected, St.bBlueBaseLargeArmorExposed), St.BlueBaseHp),
                PTopR.Map(0.03f, 0.06f), 8, true, St.bBlueBaseProtected ? C_IvorySoft : C_GoldHi);
            DrawTextEx(FString::Printf(TEXT("%s蓝方阵营"), *BlueDefTag), PTopR.Map(0.97f, 0.055f), 10, true, C_Teal, 1);
            DrawPanelQuad(PTopR, 0.03f, 0.22f, 0.97f, 0.295f, Col8(244, 243, 235, 34), Col8(244, 243, 235, 34));
            const float BluePct = FMath::Clamp(float(St.BlueBaseHp) / float(FMath::Max(1, St.BaseMaxHp)), 0.0f, 1.0f);
            if (Owner->BlueBaseGhostPct > BluePct + 0.002f)
                DrawPanelQuad(PTopR, 0.03f, 0.22f, 0.03f + 0.94f * Owner->BlueBaseGhostPct, 0.295f, Col8(244, 243, 235, 195), Col8(244, 243, 235, 195));
            if (BluePct > 0.004f)
                DrawPanelQuad(PTopR, 0.03f, 0.22f, 0.03f + 0.94f * BluePct, 0.295f, C_Teal, C_TealDeep);

            // Row 2 Dedicated Outpost HP & Capture State Strip
            DrawOutpostStrip(PTopR, false, EffBluePost, Owner->BlueOutpostGhostPct);

            // Row 3: RMUC 2027 Active Ground Roster Unit Cards
            const int32 BlueCount = FMath::Min(5, St.BlueUnits.Num());
            const float BlueStep = BlueCount > 0 ? (0.94f / float(BlueCount)) : 0.235f;
            for (int32 I = 0; I < BlueCount; ++I)
            {
                const auto& U = St.BlueUnits[I];
                const float U0 = 0.03f + I * BlueStep, U1 = U0 + BlueStep - 0.012f;
                DrawPanelQuad(PTopR, U0, 0.62f, U1, 0.93f, Col8(244, 243, 235, 22), Col8(244, 243, 235, 22));
                const FVector2f B[4] = { PTopR.Map(U0, 0.62f), PTopR.Map(U1, 0.62f), PTopR.Map(U1, 0.93f), PTopR.Map(U0, 0.93f) };
                DrawPolyline(B, 4, U.bIsOwnUnit ? LinCol(255, 224, 176, 235) : LinCol(244, 243, 235, 58), U.bIsOwnUnit ? 1.5f : 0.9f, true);
                const bool bMaskRobotHp = St.bDartBlackoutActive || (!St.bCommanderMode && St.bFpvVideoCut);
                DrawTextEx(U.Code, PTopR.Map(U0 + 0.010f, 0.64f), 8, true, (bMaskRobotHp || U.Hp <= 0) ? C_SageDark : C_Ivory);
                DrawTextEx(bMaskRobotHp ? TEXT("---") : (U.Hp > 0 ? FString::FromInt(U.Hp) : TEXT("阵亡")),
                    PTopR.Map(U1 - 0.010f, 0.64f), 8, false, C_Sage, 1);
                const float P = bMaskRobotHp ? 0.0f : FMath::Clamp(float(U.Hp) / float(FMath::Max(1, U.MaxHp)), 0.0f, 1.0f);
                DrawPanelQuad(PTopR, U0 + 0.012f, 0.84f, U1 - 0.012f, 0.89f, Col8(244, 243, 235, 36), Col8(244, 243, 235, 36));
                if (P > 0.01f) DrawPanelQuad(PTopR, U0 + 0.012f, 0.84f, U0 + 0.012f + (U1 - U0 - 0.024f) * P, 0.89f, C_Teal, C_Teal);
            }

            // Center Clock Core + RMUC 2027 Economy & Tech Core Strip
            DrawTextEx(FString::Printf(TEXT("< + >  %s  < + >"), *St.MatchPhaseText), PTopC.Map(0.5f, 0.07f), 9, true, C_GoldHi, 0);
            const int32 Sec = FMath::Max(0, FMath::FloorToInt(St.StageRemainSeconds));
            DrawTextEx(FString::Printf(TEXT("%02d:%02d"), Sec / 60, Sec % 60), PTopC.Map(0.5f, 0.24f), 28, true, C_Ivory, 0);
            DrawPanelQuad(PTopC, 0.06f, 0.67f, 0.30f, 0.70f, C_Verm, C_Gold);
            DrawPanelQuad(PTopC, 0.30f, 0.67f, 0.52f, 0.70f, C_Gold, C_Mint);
            DrawPanelQuad(PTopC, 0.52f, 0.67f, 0.94f, 0.70f, C_Mint, C_Teal);
            DrawTextEx(FString::Printf(TEXT("%dG·C%d"), St.RedGold, St.RedTechCoreLevel), PTopC.Map(0.07f, 0.75f), 8, true, C_Verm);
            DrawTextEx(TEXT("核心/金币"), PTopC.Map(0.50f, 0.76f), 7, false, C_Sage, 0);
            DrawTextEx(FString::Printf(TEXT("C%d·%dG"), St.BlueTechCoreLevel, St.BlueGold), PTopC.Map(0.93f, 0.75f), 8, true, C_Teal, 1);

            if (Owner->PhaseSweepTimer > 0.01f)
            {
                const float Sw = 1.0f - FMath::Clamp(Owner->PhaseSweepTimer / 0.75f, 0.0f, 1.0f);
                DrawPanelQuad(PTopC, FMath::Clamp(Sw - 0.14f, 0.0f, 1.0f), 0.02f, FMath::Clamp(Sw + 0.04f, 0.0f, 1.0f), 0.98f,
                    Col8(240, 210, 168, 0), Col8(240, 210, 168, 120));
            }
        }

        // =====================================================================
        // 02. CENTER 3D ASTROLABE RETICLE + FLOWING OVERHEAT + BALLISTIC CARD
        //     (Hidden in Commander / Dart-Only mode so viewport stays unobstructed)
        // =====================================================================
        const float EffectiveHit = FMath::Max(St.OwnHitFlash, Owner->SimHitFlash);
        if (!St.bCommanderMode)
        {
        const float RCX = CX + Owner->ShakeX * 0.5f * S;
        const float RCY = CY + Owner->ShakeY * 0.5f * S;
        const float Lock = Owner->LockBlend;
        const float Rec = Owner->Recoil;
        const float RetR = 166.0f * S * FMath::Lerp(0.18f, 1.0f, RingBoot);

        auto DrawRing3D = [&](float Rad, float Rx, float Ry, float Rz, const FLinearColor& Col, float Thick, int32 Segs, int32 Ticks)
        {
            if (RingBoot < 0.05f) return;
            const float Fov = 540.0f * S;
            for (int32 I = 0; I < Segs; ++I)
            {
                if (I % 2 == 1) continue;
                const float A0 = (float(I) / float(Segs)) * 2.0f * PI, A1 = (float(I + 1) / float(Segs)) * 2.0f * PI;
                DrawLineSeg(
                    Proj3D(Rot3D(FMath::Cos(A0) * Rad, FMath::Sin(A0) * Rad, 0, Rx, Ry, Rz), RCX, RCY, Fov, Fov),
                    Proj3D(Rot3D(FMath::Cos(A1) * Rad, FMath::Sin(A1) * Rad, 0, Rx, Ry, Rz), RCX, RCY, Fov, Fov), Col, Thick);
            }
            for (int32 K = 0; K < Ticks; ++K)
            {
                const float A = (float(K) / float(Ticks)) * 2.0f * PI;
                const float R1 = Rad - 4.0f * S, R2 = Rad + ((K % 4 == 0) ? 7.0f : 3.0f) * S;
                DrawLineSeg(
                    Proj3D(Rot3D(FMath::Cos(A) * R1, FMath::Sin(A) * R1, 0, Rx, Ry, Rz), RCX, RCY, Fov, Fov),
                    Proj3D(Rot3D(FMath::Cos(A) * R2, FMath::Sin(A) * R2, 0, Rx, Ry, Rz), RCX, RCY, Fov, Fov), Col, Thick);
            }
        };

        const float TiltFade = 1.0f - Lock * 0.78f;
        DrawRing3D(RetR * (1.06f - Lock * 0.14f) + Rec * 20 * S,  0.34f * TiltFade + Owner->ParY * 0.22f, -0.26f * TiltFade + Owner->ParX * 0.24f,  T * 0.22f,
            Lock > 0.5f ? LinCol(240, 210, 168, 155) : LinCol(244, 243, 235, 86), 1.15f, 72, 24);
        DrawRing3D(RetR * (0.76f - Lock * 0.12f) + Rec * 12 * S, -0.42f * TiltFade - Owner->ParY * 0.16f,  0.36f * TiltFade - Owner->ParX * 0.18f, -T * 0.38f,
            Lock > 0.5f ? LinCol(221, 183, 136, 210) : LinCol(169, 184, 182, 128), 1.30f, 56, 12);
        DrawRing3D(RetR * (0.42f - Lock * 0.10f) + Rec * 6 * S,   0.18f * TiltFade,                       -0.20f * TiltFade,                        T * 0.65f,
            LinCol(244, 243, 235, 168), 1.05f, 44, 0);

        const float Gap = (8.0f + Rec * 10.0f - Lock * 3.0f) * S;
        const float Arm = 18.0f * S;
        const FLinearColor CrossL = Lock > 0.5f ? LinCol(240, 210, 168, 248) : LinCol(244, 243, 235, 245);
        DrawLineSeg(FVector2f(RCX - Gap - Arm, RCY), FVector2f(RCX - Gap, RCY), CrossL, 1.5f);
        DrawLineSeg(FVector2f(RCX + Gap, RCY), FVector2f(RCX + Gap + Arm, RCY), CrossL, 1.5f);
        DrawLineSeg(FVector2f(RCX, RCY - Gap - Arm * 0.75f), FVector2f(RCX, RCY - Gap), CrossL, 1.5f);
        DrawLineSeg(FVector2f(RCX, RCY + Gap), FVector2f(RCX, RCY + Gap + Arm * 1.15f), CrossL, 1.5f);
        for (int32 D = 1; D <= 3; ++D)
        {
            const float Ty = RCY + Gap + 9.0f * D * S, Tw = (9.0f - D * 2.0f) * S;
            DrawLineSeg(FVector2f(RCX - Tw, Ty), FVector2f(RCX + Tw, Ty), CrossL, 1.2f);
        }

        if (Lock > 0.05f)
        {
            const float D = (26.0f - Lock * 7.0f) * S, Rd = (1.0f - Lock) * 0.52f;
            const float Cd = FMath::Cos(Rd), Sd = FMath::Sin(Rd);
            const FVector2f DP[4] = {
                FVector2f(RCX + (-(-D) * Sd), RCY + (-D) * Cd), FVector2f(RCX + (D * Cd), RCY + (D * Sd)),
                FVector2f(RCX + (-D * Sd), RCY + (D * Cd)),     FVector2f(RCX + ((-D) * Cd), RCY + ((-D) * Sd))
            };
            DrawPolyline(DP, 4, LinCol(240, 210, 168, static_cast<uint8>(Lock * 240.0f)), 1.65f, true);
        }

        const float ArcR = RetR * 1.26f;
        const float HeatPct = FMath::Clamp(Owner->IsOverheatPreview() ? 0.94f : St.BarrelHeatPct, 0.0f, 1.0f);
        const float BufPct  = FMath::Clamp(St.SupercapPct, 0.0f, 1.0f);
        DrawArcStrip(FVector2f(RCX, RCY), ArcR - 5.0f * S, ArcR, 130.0f, 230.0f, Col8(244, 243, 235, 34), Col8(244, 243, 235, 34), 24);
        if (HeatPct > 0.005f)
        {
            const FColor HTop = HeatPct > 0.85f ? C_Crimson : (HeatPct > 0.55f ? C_Verm : C_Teal);
            const FColor HBot = HeatPct > 0.55f ? C_Gold : C_Teal;
            DrawArcStrip(FVector2f(RCX, RCY), ArcR - 5.5f * S, ArcR + 0.5f * S, 230.0f - 100.0f * HeatPct, 230.0f, HTop, HBot, 22);
        }
        if (HeatPct > 0.85f)
        {
            const float FlowDeg = FMath::Fmod(T * 52.0f, 10.0f);
            for (float A = 132.0f + FlowDeg; A < 226.0f; A += 10.0f)
            {
                const float R1 = ArcR - 14.0f * S, R2 = ArcR - 7.0f * S;
                const float Rad1 = FMath::DegreesToRadians(A), Rad2 = FMath::DegreesToRadians(A + 4.0f);
                DrawLineSeg(FVector2f(RCX + FMath::Cos(Rad1) * R1, RCY + FMath::Sin(Rad1) * R1),
                            FVector2f(RCX + FMath::Cos(Rad2) * R2, RCY + FMath::Sin(Rad2) * R2), LinCol(224, 67, 56, 210), 2.4f * S);
            }
            const uint8 PulseA = static_cast<uint8>(165 + 85 * FMath::Sin(T * 14.0f));
            DrawTextEx(TEXT("枪口过热 // 热量告警"), FVector2f(RCX - ArcR - 16 * S, RCY - 6 * S), 10, true, Col8(245, 82, 72, PulseA), 1);
        }

        DrawArcStrip(FVector2f(RCX, RCY), ArcR - 5.0f * S, ArcR, -50.0f, 50.0f, Col8(244, 243, 235, 34), Col8(244, 243, 235, 34), 24);
        if (BufPct > 0.005f)
            DrawArcStrip(FVector2f(RCX, RCY), ArcR - 5.5f * S, ArcR + 0.5f * S, 50.0f - 100.0f * BufPct, 50.0f, BufPct < 0.25f ? C_Gold : C_Mint, C_MintHi, 22);

        const float BalW = 176 * S, BalH = 104 * S;
        const FPanel3DTransform PBal = { RCX + ArcR + 28 * S + BalW * 0.5f + RigShiftX * 0.35f, RCY - 8 * S + RigShiftY * 0.35f,
            BalW, BalH, FMath::DegreesToRadians(11.0f), 0.0f, BootZSlide * 0.6f, 1300.0f * S };
        if (PanelAlphaMul > 0.25f)
        {
            const FVector2f LeadA(RCX + ArcR * 0.96f, RCY - 26 * S), LeadB(RCX + ArcR + 18 * S, RCY - 36 * S);
            DrawLineSeg(LeadA, LeadB, LinCol(244, 243, 235, 145), 1.0f);
            DrawLineSeg(LeadB, PBal.Map(0.0f, 0.24f), LinCol(244, 243, 235, 145), 1.0f);
        }
        DrawTiltedGlassPanel(5, PBal, 8.0f * S);
        if (PanelAlphaMul > 0.25f)
        {
            DrawTextEx(TEXT("火控弹道"), PBal.Map(0.07f, 0.08f), 8, false, C_Sage);
            DrawTextEx(Lock > 0.5f ? TEXT("已锁定") : TEXT("自由瞄准"), PBal.Map(0.93f, 0.08f), 8, true, Lock > 0.5f ? C_GoldHi : C_Sage, 1);
            DrawTextEx(TEXT("17mm 弹量"), PBal.Map(0.07f, 0.34f), 8, false, C_Sage);
            DrawTextEx(FString::FromInt(St.Ammo17mm), PBal.Map(0.93f, 0.24f), 20, true, C_GoldHi, 1);
            DrawTextEx(TEXT("弹丸初速"), PBal.Map(0.07f, 0.59f), 8, false, C_Sage);
            DrawTextEx(FString::Printf(TEXT("%.1f m/s"), St.MuzzleSpeedMs), PBal.Map(0.93f, 0.56f), 11, true, C_Ivory, 1);
            DrawTextEx(TEXT("热量 / 电容"), PBal.Map(0.07f, 0.78f), 8, false, C_Sage);
            DrawTextEx(FString::Printf(TEXT("%d%% / %d%%"), FMath::RoundToInt(HeatPct * 100), FMath::RoundToInt(BufPct * 100)),
                PBal.Map(0.93f, 0.77f), 10, false, C_IvorySoft, 1);
        }

        if (EffectiveHit > 0.02f)
        {
            const uint8 HA = static_cast<uint8>(FMath::Clamp(EffectiveHit * 245.0f, 30.0f, 245.0f));
            const uint8 ArmId = Owner->SimHitFlash > St.OwnHitFlash ? Owner->SimHitArmorId : St.LastArmorId;
            const float SDeg = (ArmId == 0) ? -125.0f : (ArmId == 1) ? 145.0f : (ArmId == 2) ? 55.0f : -35.0f;
            const float HR = RetR * (0.90f + (1.0f - FMath::Clamp(EffectiveHit, 0.0f, 1.0f)) * 0.14f);
            DrawArcStrip(FVector2f(RCX, RCY), HR, HR + 8.0f * S, SDeg, SDeg + 70.0f, Col8(224, 67, 56, HA), Col8(224, 67, 56, HA), 16);
        }
        if (St.HitConfirmFlash > 0.02f)
        {
            const FLinearColor HC = LinCol(238, 126, 62, 248);
            DrawLineSeg(FVector2f(RCX - 13 * S, RCY - 13 * S), FVector2f(RCX - 5 * S, RCY - 5 * S), HC, 2.2f);
            DrawLineSeg(FVector2f(RCX + 13 * S, RCY - 13 * S), FVector2f(RCX + 5 * S, RCY - 5 * S), HC, 2.2f);
            DrawLineSeg(FVector2f(RCX - 13 * S, RCY + 13 * S), FVector2f(RCX - 5 * S, RCY + 5 * S), HC, 2.2f);
            DrawLineSeg(FVector2f(RCX + 13 * S, RCY + 13 * S), FVector2f(RCX + 5 * S, RCY + 5 * S), HC, 2.2f);
            DrawTextEx(FString::Printf(TEXT("-%d"), St.LastHitDamage), FVector2f(RCX + 20 * S, RCY - 16 * S), 16, true, C_GoldHi);
        }
        } // end !St.bCommanderMode (Center Reticle)

        // =====================================================================
        // 03. BOTTOM-LEFT 3D HOLOGRAPHIC POD (Vehicle Vitals OR Rhine Commander Console)
        // =====================================================================
        if (St.bCommanderMode)
        {
            const float CmdW = 508.0f * S, CmdH = 266.0f * S;
            const FPanel3DTransform PCmd = {
                28.0f * S + CmdW * 0.5f + RigShiftX * 0.65f - (1.0f - PanelBoot) * 75.0f * S,
                H - 52.0f * S - CmdH * 0.5f + RigShiftY * 0.55f,
                CmdW, CmdH, FMath::DegreesToRadians(-11.0f), FMath::DegreesToRadians(-3.5f), BootZSlide, 1400.0f * S
            };
            DrawTiltedGlassPanel(3, PCmd, 12.0f * S);
            if (PanelAlphaMul > 0.25f)
            {
                const FColor TeamC = St.bFriendlyRed ? C_Verm : C_Teal;
                DrawPanelQuad(PCmd, 0.025f, 0.025f, 0.975f, 0.042f, TeamC, C_Gold);
                const FString Header = St.bDartOnlyMode
                    ? FString::Printf(TEXT("飞镖专项测试终端  //  %s"), *St.CommanderCameraLabel)
                    : FString::Printf(TEXT("%s 指挥手终端  //  %s"), St.bFriendlyRed ? TEXT("红方") : TEXT("蓝方"), *St.CommanderCameraLabel);
                DrawTextEx(Header, PCmd.Map(0.035f, 0.062f), 10, true, C_GoldHi);
                DrawTextEx(FString::Printf(TEXT("余弹 %d / 4"), St.CommanderDartsRemaining), PCmd.Map(0.965f, 0.062f), 10, true, C_Ivory, 1);

                // Dart Launcher Optical Laser & Ballistics Well
                const FVector2f DartWell[4] = { PCmd.Map(0.03f, 0.165f), PCmd.Map(0.97f, 0.165f), PCmd.Map(0.97f, 0.615f), PCmd.Map(0.03f, 0.615f) };
                DrawSolidPoly(DartWell, 4, Col8(12, 16, 18, 120));
                DrawPolyline(DartWell, 4, LinCol(244, 243, 235, 48), 1.0f, true);

                DrawTextEx(FString::Printf(TEXT("闸门: %s"), *St.CommanderGateText), PCmd.Map(0.05f, 0.195f), 9, true, C_Ivory);
                DrawTextEx(FString::Printf(TEXT("目标: %s"), *St.CommanderTargetText), PCmd.Map(0.95f, 0.195f), 9, true, C_GoldHi, 1);
                DrawTextEx(FString::Printf(TEXT("激光/低分视觉 %s  |  斜距 %.1f m"), *St.CommanderLaserFilterText, St.CommanderLaserSlantM),
                    PCmd.Map(0.05f, 0.285f), 8, false, C_MintHi);
                DrawTextEx(FString::Printf(TEXT("偏航 %+.1f°  |  固定仰角 31.98°  |  初速 %.1f m/s"), St.CommanderDartYawDeg, St.CommanderDartSpeedMps),
                    PCmd.Map(0.05f, 0.365f), 8, false, C_Sage);

                // Dynamic Spring Pull Bar
                const float PullPct = FMath::Clamp(St.CommanderDartPullPct, 0.0f, 1.0f);
                DrawTextEx(FString::Printf(TEXT("弹簧拉距 %.0f%% (%.1fcm)"), PullPct * 100.0f, PullPct * 14.5f),
                    PCmd.Map(0.05f, 0.445f), 8, true, C_Gold);
                DrawPanelQuad(PCmd, 0.36f, 0.455f, 0.95f, 0.495f, Col8(244, 243, 235, 30), Col8(244, 243, 235, 30));
                if (PullPct > 0.01f)
                    DrawPanelQuad(PCmd, 0.36f, 0.455f, 0.36f + 0.59f * PullPct, 0.495f, C_Gold, C_Verm);

                DrawTextEx(FString::Printf(TEXT("525nm 制导: %s   舵偏 %+.1f°   |   %s"),
                    St.bCommanderGuidanceLocked ? TEXT("已锁定 (PN)") : TEXT("待命/搜寻"),
                    St.CommanderRudderDeg, *St.CommanderLastShotText),
                    PCmd.Map(0.05f, 0.530f), 8, false, St.bCommanderGuidanceLocked ? C_MintHi : C_IvorySoft);

                // Friendly Team Spectate Roster (1-3) + Auto-Drone Reserved Slot
                const FVector2f TeamWell[4] = { PCmd.Map(0.03f, 0.645f), PCmd.Map(0.97f, 0.645f), PCmd.Map(0.97f, 0.955f), PCmd.Map(0.03f, 0.955f) };
                DrawSolidPoly(TeamWell, 4, Col8(12, 16, 18, 110));
                DrawPolyline(TeamWell, 4, LinCol(244, 243, 235, 42), 1.0f, true);
                if (St.bDartBlackoutActive)
                {
                    DrawTextEx(TEXT("己方编队遥测 // 飞镖干扰离线"), PCmd.Map(0.05f, 0.695f), 9, true, C_Crimson);
                    DrawTextEx(FString::Printf(TEXT("敌我车辆血量隐藏中 (%.1fs)"), St.DartBlackoutRemainS), PCmd.Map(0.05f, 0.790f), 8, false, C_GoldHi);
                }
                else if (St.CommanderFriendlyRows.Num() > 0 && !St.bDartOnlyMode)
                {
                    DrawTextEx(TEXT("己方编队 [1-3 观战]"), PCmd.Map(0.05f, 0.660f), 8, true, TeamC);
                    float RY = 0.728f;
                    for (int32 I = 0; I < St.CommanderFriendlyRows.Num() && I < 3; ++I)
                    {
                        DrawTextEx(St.CommanderFriendlyRows[I], PCmd.Map(0.05f, RY), 8, false, C_Ivory);
                        RY += 0.064f;
                    }
                    // Right half of TeamWell: 4 Autonomous Micro-Aerial Drones (4Wh Hangar Telemetry)
                    if (St.CommanderAerialRows.Num() > 0)
                    {
                        DrawLineSeg(PCmd.Map(0.56f, 0.660f), PCmd.Map(0.56f, 0.900f), LinCol(244, 243, 235, 42), 1.0f);
                        DrawTextEx(TEXT("微型机库 // 自动巡飞"),
                            PCmd.Map(0.585f, 0.660f), 8, true, C_MintHi);
                        for (int32 A = 0; A < St.CommanderAerialRows.Num() && A < 4; ++A)
                        {
                            const FRhine3DAerialDroneRow& DR = St.CommanderAerialRows[A];
                            const float AX = (A % 2 == 0) ? 0.585f : 0.780f;
                            const float AY = (A < 2) ? 0.732f : 0.808f;
                            const FColor DCol = DR.bGrounded ? C_Crimson
                                : (DR.bDiving ? C_GoldHi : (DR.bAirborne ? C_MintHi : C_IvorySoft));
                            DrawTextEx(FString::Printf(TEXT("%s %s %.0f%%"), *DR.Code, *DR.StateText, DR.BatteryPct * 100.0f),
                                PCmd.Map(AX, AY), 7, DR.bDiving, DCol);
                        }
                    }
                }
                else
                {
                    DrawTextEx(TEXT("纯飞镖测试模式 // 无限弹药与即时开闸已启用"), PCmd.Map(0.05f, 0.715f), 9, true, C_MintHi);
                }
                const int32 OwnTcLv = St.bFriendlyRed ? St.RedTechCoreLevel : St.BlueTechCoreLevel;
                const int32 OwnTcRate = St.bFriendlyRed ? St.RedTechCoreCoinsPer10s : St.BlueTechCoreCoinsPer10s;
                const int32 OwnCap = St.bFriendlyRed ? St.RedTeamLevelCap : St.BlueTeamLevelCap;
                const int32 OwnDef = St.bFriendlyRed ? St.RedPermanentDefencePct : St.BluePermanentDefencePct;
                DrawTextEx(FString::Printf(TEXT("科技核心 Lv.%d (+%dG/10s) · 等级上限 Lv.%d · 永久防 %d%%"),
                    OwnTcLv, OwnTcRate, OwnCap, OwnDef),
                    PCmd.Map(0.95f, 0.875f), 8, false, C_GoldHi, 1);
            }

            // Left-Middle 3D Optical Radar Tactical Array (strictly in full Commander mode, never Dart-Only)
            if (!St.bDartOnlyMode)
            {
                const float RadW = 456.0f * S, RadH = 208.0f * S;
                const FPanel3DTransform PRad = {
                    28.0f * S + RadW * 0.5f + RigShiftX * 0.60f - (1.0f - PanelBoot) * 75.0f * S,
                    H - 52.0f * S - CmdH - 14.0f * S - RadH * 0.5f + RigShiftY * 0.50f,
                    RadW, RadH, FMath::DegreesToRadians(-10.5f), FMath::DegreesToRadians(-2.5f), BootZSlide, 1400.0f * S
                };
                DrawTiltedGlassPanel(-1, PRad, 10.0f * S, 0.94f);
                if (PanelAlphaMul > 0.25f)
                {
                    const FColor TeamC = St.bFriendlyRed ? C_Verm : C_Teal;
                    DrawPanelQuad(PRad, 0.025f, 0.028f, 0.975f, 0.048f, C_Gold, TeamC);
                    DrawTextEx(FString::Printf(TEXT("%s 雷达战术阵列  //  游戏化视线扫描"),
                        St.bFriendlyRed ? TEXT("红方") : TEXT("蓝方")),
                        PRad.Map(0.04f, 0.072f), 9, true, C_GoldHi);
                    const FString LinkTag = St.bFriendlyRadarSuppressed
                        ? TEXT("被敌方干扰压制")
                        : (St.bEnemyRadarSuppressed ? TEXT("已压制敌方雷达") : TEXT("信道正常"));
                    const FColor LinkCol = St.bFriendlyRadarSuppressed ? C_Crimson
                        : (St.bEnemyRadarSuppressed ? C_MintHi : C_Sage);
                    DrawTextEx(LinkTag, PRad.Map(0.96f, 0.072f), 8, true, LinkCol, 1);

                    // Per-Enemy Progress Bars P in [0, 150] with 100 & 120 threshold ticks
                    const FVector2f ListWell[4] = {
                        PRad.Map(0.03f, 0.20f), PRad.Map(0.97f, 0.20f),
                        PRad.Map(0.97f, 0.72f), PRad.Map(0.03f, 0.72f)
                    };
                    DrawSolidPoly(ListWell, 4, Col8(12, 16, 18, 118));
                    DrawPolyline(ListWell, 4, LinCol(244, 243, 235, 44), 1.0f, true);

                    const int32 RowN = FMath::Min(3, St.RadarEnemyRows.Num());
                    for (int32 R = 0; R < RowN; ++R)
                    {
                        const FRhine3DRadarTargetRow& Row = St.RadarEnemyRows[R];
                        const float Y0 = 0.235f + R * 0.162f;
                        const float Pct = FMath::Clamp(Row.Progress / 150.0f, 0.0f, 1.0f);
                        const bool bLocked = Row.Progress >= 100.0f;
                        DrawTextEx(Row.Code, PRad.Map(0.05f, Y0), 8, true, Row.bAlive ? C_Ivory : C_SageDark);

                        // Gauge track [0.24 .. 0.73]
                        const float GX0 = 0.24f, GX1 = 0.73f, GW = GX1 - GX0;
                        DrawPanelQuad(PRad, GX0, Y0 + 0.025f, GX1, Y0 + 0.085f,
                            Col8(244, 243, 235, 24), Col8(244, 243, 235, 24));
                        if (Pct > 0.005f)
                        {
                            const FColor FillA = bLocked ? C_Gold : C_Sage;
                            const FColor FillB = (Row.Progress >= 120.0f) ? C_Crimson : (bLocked ? C_GoldHi : C_Mint);
                            DrawPanelQuad(PRad, GX0, Y0 + 0.025f, GX0 + GW * Pct, Y0 + 0.085f, FillA, FillB);
                        }
                        // Official threshold ticks at P=100 (15% vuln) and P=120 (20% vuln)
                        const float T100 = GX0 + GW * (100.0f / 150.0f);
                        const float T120 = GX0 + GW * (120.0f / 150.0f);
                        DrawLineSeg(PRad.Map(T100, Y0 + 0.010f), PRad.Map(T100, Y0 + 0.100f), LinCol(240, 210, 168, 220), 1.4f);
                        DrawLineSeg(PRad.Map(T120, Y0 + 0.010f), PRad.Map(T120, Y0 + 0.100f), LinCol(232, 72, 68, 220), 1.4f);

                        FString StatusTxt;
                        FColor StatusCol = C_Sage;
                        if (!Row.bAlive)
                        {
                            StatusTxt = FString::Printf(TEXT("战亡 P%.0f"), Row.Progress);
                            StatusCol = C_SageDark;
                        }
                        else if (Row.VulnPct > 0)
                        {
                            StatusTxt = FString::Printf(TEXT("P%.0f +%d%%易伤"), Row.Progress, Row.VulnPct);
                            StatusCol = Row.VulnPct >= 30 ? C_Crimson : C_GoldHi;
                        }
                        else if (bLocked && St.bFriendlyRadarSuppressed)
                        {
                            StatusTxt = FString::Printf(TEXT("P%.0f 被压制"), Row.Progress);
                            StatusCol = C_Crimson;
                        }
                        else
                        {
                            StatusTxt = FString::Printf(TEXT("P%.0f %s"), Row.Progress,
                                Row.bVisibleLos ? TEXT("扫描中") : TEXT("盲区"));
                            StatusCol = Row.bVisibleLos ? C_MintHi : C_Sage;
                        }
                        DrawTextEx(StatusTxt, PRad.Map(0.955f, Y0), 8, bLocked, StatusCol, 1);
                    }
                    if (RowN == 0)
                    {
                        DrawTextEx(TEXT("等待敌方单位进入战场..."), PRad.Map(0.5f, 0.42f), 8, false, C_Sage, 0);
                    }

                    // Bottom Action Strip: [V] Double Vulnerability (with explicit X/2 lifetime counter) + [J] EM Jammer / Decrypt
                    const int32 RemQuota = FMath::Max(0, 2 - St.FriendlyRadarDoubleVulnUsed);
                    FString DvTxt;
                    FColor DvCol = C_IvorySoft;
                    if (St.FriendlyRadarDoubleVulnActiveS > 0.0f)
                    {
                        DvTxt = FString::Printf(TEXT("[V] 双倍易伤 %.1fs (已用 %d/2)"),
                            St.FriendlyRadarDoubleVulnActiveS, St.FriendlyRadarDoubleVulnUsed);
                        DvCol = C_GoldHi;
                    }
                    else if (St.bFriendlyRadarDoubleVulnExhausted)
                    {
                        DvTxt = TEXT("[V] 双倍易伤已耗尽 (2/2)");
                        DvCol = C_SageDark;
                    }
                    else if (St.FriendlyRadarDoubleVulnCharges > 0)
                    {
                        DvTxt = FString::Printf(TEXT("[V] 双倍易伤就绪 x%d (已用 %d/2)"),
                            St.FriendlyRadarDoubleVulnCharges, St.FriendlyRadarDoubleVulnUsed);
                        DvCol = C_MintHi;
                    }
                    else
                    {
                        DvTxt = FString::Printf(TEXT("[V] 双倍易伤 %.0f/60s (余 %d/2)"),
                            St.FriendlyRadarDoubleVulnAccumS, RemQuota);
                        DvCol = C_IvorySoft;
                    }
                    DrawTextEx(DvTxt, PRad.Map(0.04f, 0.775f), 8, true, DvCol);

                    const bool bCanCounterDecrypt = St.EnemyRadarJammerLevel >= 1 &&
                        (St.bFriendlyRadarSuppressed || St.EnemyRadarJammerLevel >= St.FriendlyRadarJammerLevel);
                    FString JamTxt;
                    FColor JamCol = C_IvorySoft;
                    if (bCanCounterDecrypt)
                    {
                        if (St.FriendlyRadarCounterCooldownS > 0.0f)
                        {
                            JamTxt = FString::Printf(TEXT("[J] 破译冷却 %.0fs (Lv.%d vs %d)"),
                                St.FriendlyRadarCounterCooldownS, St.FriendlyRadarJammerLevel, St.EnemyRadarJammerLevel);
                            JamCol = C_Crimson;
                        }
                        else
                        {
                            JamTxt = FString::Printf(TEXT("[J] 破译反制敌 Lv.%d!"), St.EnemyRadarJammerLevel);
                            JamCol = St.bFriendlyRadarSuppressed ? C_Crimson : C_GoldHi;
                        }
                    }
                    else if (St.FriendlyRadarJammerCooldownS > 0.0f)
                    {
                        JamTxt = FString::Printf(TEXT("[J] 干扰波 Lv.%d/敌%d (%.0fs)"),
                            St.FriendlyRadarJammerLevel, St.EnemyRadarJammerLevel, St.FriendlyRadarJammerCooldownS);
                        JamCol = St.bEnemyRadarSuppressed ? C_MintHi : C_IvorySoft;
                    }
                    else
                    {
                        JamTxt = FString::Printf(TEXT("[J] 干扰波 Lv.%d/敌%d %s"),
                            St.FriendlyRadarJammerLevel, St.EnemyRadarJammerLevel,
                            St.FriendlyRadarJammerLevel < 3 ? TEXT("[升级]") : TEXT("[满级]"));
                        JamCol = St.bEnemyRadarSuppressed ? C_MintHi : C_IvorySoft;
                    }
                    DrawTextEx(JamTxt, PRad.Map(0.96f, 0.775f), 8, true, JamCol, 1);

                    DrawTextEx(TEXT("§5.7.4 游戏化多点视线雷达  |  敌方干扰时按 [J] 限时破译反超"),
                        PRad.Map(0.5f, 0.885f), 7, false, C_Sage, 0);
                }
            }

            // Sleek Optical Corner Brackets when viewing from the High Radar Platform ([4])
            if (St.bCommanderRadarStandView && !St.bDecryptActive && PanelAlphaMul > 0.25f)
            {
                const float M = 66.0f * S, BLen = 28.0f * S;
                const FLinearColor BCol = LinCol(240, 210, 168, 175);
                DrawLineSeg(FVector2f(M, M + 74.0f * S), FVector2f(M + BLen, M + 74.0f * S), BCol, 1.8f);
                DrawLineSeg(FVector2f(M, M + 74.0f * S), FVector2f(M, M + 74.0f * S + BLen), BCol, 1.8f);
                DrawLineSeg(FVector2f(W - M, M + 74.0f * S), FVector2f(W - M - BLen, M + 74.0f * S), BCol, 1.8f);
                DrawLineSeg(FVector2f(W - M, M + 74.0f * S), FVector2f(W - M, M + 74.0f * S + BLen), BCol, 1.8f);
                DrawTextEx(TEXT("高台固定机位  //  右键拖拽微调视角  ·  滚轮光学变焦  ·  多点物理射线扫描"),
                    FVector2f(CX, 126.0f * S), 8, true, C_GoldHi, 0);
            }

            // Center-Screen Rhine Lab 3D EM Decryption Modal (locks all other Commander operations while active)
            if (St.bDecryptActive && PanelAlphaMul > 0.25f)
            {
                // Peripheral tactical focus veil
                const FVector2f Veil[4] = { FVector2f(0, 0), FVector2f(W, 0), FVector2f(W, H), FVector2f(0, H) };
                DrawSolidPoly(Veil, 4, Col8(8, 12, 14, 128));

                const float DW = 572.0f * S, DH = 324.0f * S;
                const float ErrShake = St.DecryptErrorFlashS > 0.0f
                    ? FMath::Sin(T * 58.0f) * 6.0f * S * FMath::Min(1.0f, St.DecryptErrorFlashS * 2.5f) : 0.0f;
                const FPanel3DTransform PDec = {
                    CX + ErrShake, CY - 10.0f * S,
                    DW, DH, 0.0f, FMath::DegreesToRadians(-2.5f), 0.0f, 1500.0f * S
                };
                DrawTiltedGlassPanel(-1, PDec, 14.0f * S, 0.98f);

                const bool bUrgent = St.DecryptTimeRemainS <= 3.0f;
                const FColor RailA = St.DecryptErrorFlashS > 0.0f ? C_Crimson : (bUrgent ? C_Crimson : C_Gold);
                const FColor RailB = St.DecryptErrorFlashS > 0.0f ? C_Verm : C_MintHi;
                DrawPanelQuad(PDec, 0.02f, 0.02f, 0.98f, 0.042f, RailA, RailB);

                const TCHAR* StageLabel = St.DecryptStage == 1 ? TEXT("STAGE 1 · 初级干扰波")
                    : (St.DecryptStage == 2 ? TEXT("STAGE 2 · 中级干扰波") : TEXT("STAGE 3 · 高压干扰波"));
                const TCHAR* ModeLabel = St.DecryptMode == 0 ? TEXT("模式 I : 矢量序列锁")
                    : (St.DecryptMode == 1 ? TEXT("模式 II : 相位共振锁") : TEXT("模式 III : 频谱配平锁"));
                DrawTextEx(FString::Printf(TEXT("莱茵电磁密钥破译终端  //  %s"), StageLabel),
                    PDec.Map(0.04f, 0.068f), 10, true, C_GoldHi);
                DrawTextEx(TEXT("指挥权锁定"), PDec.Map(0.96f, 0.068f), 9, true, C_Crimson, 1);
                DrawTextEx(ModeLabel, PDec.Map(0.04f, 0.145f), 9, true, C_MintHi);
                DrawTextEx(FString::Printf(TEXT("倒计时 %.1fs"), St.DecryptTimeRemainS),
                    PDec.Map(0.96f, 0.145f), 10, true, bUrgent ? C_Crimson : C_Ivory, 1);

                // Countdown progress rail
                const float TimeFrac = FMath::Clamp(St.DecryptTimeRemainS / FMath::Max(0.1f, St.DecryptTimeLimitS), 0.0f, 1.0f);
                DrawPanelQuad(PDec, 0.04f, 0.222f, 0.96f, 0.248f, Col8(244, 243, 235, 28), Col8(244, 243, 235, 28));
                if (TimeFrac > 0.005f)
                {
                    DrawPanelQuad(PDec, 0.04f, 0.222f, 0.04f + 0.92f * TimeFrac, 0.248f,
                        bUrgent ? C_Crimson : C_Gold, bUrgent ? C_Verm : C_MintHi);
                }

                // Inner dark optical arena well
                const FVector2f InnerWell[4] = {
                    PDec.Map(0.04f, 0.285f), PDec.Map(0.96f, 0.285f),
                    PDec.Map(0.96f, 0.825f), PDec.Map(0.04f, 0.825f)
                };
                DrawSolidPoly(InnerWell, 4, Col8(10, 14, 16, 175));
                DrawPolyline(InnerWell, 4,
                    St.DecryptErrorFlashS > 0.0f ? LinCol(232, 72, 68, 220) : LinCol(240, 210, 168, 86), 1.2f, true);

                // Helper to draw crisp vector direction arrows (0=Up,1=Right,2=Down,3=Left)
                auto DrawVecArrow = [&](const FVector2f& Ctr, float Rad, uint8 Dir, const FLinearColor& Col)
                {
                    const float Ang = (Dir == 0) ? (-PI * 0.5f) : (Dir == 1 ? 0.0f : (Dir == 2 ? (PI * 0.5f) : PI));
                    const FVector2f Fwd(FMath::Cos(Ang), FMath::Sin(Ang));
                    const FVector2f Perp(-Fwd.Y, Fwd.X);
                    const FVector2f Tail = Ctr - Fwd * (Rad * 0.75f);
                    const FVector2f Tip  = Ctr + Fwd * (Rad * 0.85f);
                    const FVector2f WingL = Tip - Fwd * (Rad * 0.65f) + Perp * (Rad * 0.55f);
                    const FVector2f WingR = Tip - Fwd * (Rad * 0.65f) - Perp * (Rad * 0.55f);
                    DrawLineSeg(Tail, Tip, Col, 2.8f * S);
                    DrawLineSeg(Tip, WingL, Col, 2.8f * S);
                    DrawLineSeg(Tip, WingR, Col, 2.8f * S);
                };

                if (St.DecryptMode == 0) // Mode I: CipherSeq
                {
                    const int32 N = FMath::Clamp(St.DecryptSeqLen, 1, St.DecryptSeqArrows.Num());
                    const float TileSpan = 0.84f / FMath::Max(4.0f, float(N));
                    const float StartU = 0.5f - (N * TileSpan) * 0.5f;
                    for (int32 K = 0; K < N; ++K)
                    {
                        const float U0 = StartU + K * TileSpan + 0.012f;
                        const float U1 = StartU + (K + 1) * TileSpan - 0.012f;
                        const bool bDone = K < St.DecryptSeqIndex;
                        const bool bCur = K == St.DecryptSeqIndex;
                        const bool bInv = K < St.DecryptSeqInverted.Num() && St.DecryptSeqInverted[K] != 0;
                        const FVector2f Box[4] = { PDec.Map(U0, 0.42f), PDec.Map(U1, 0.42f), PDec.Map(U1, 0.68f), PDec.Map(U0, 0.68f) };
                        const FColor FillC = bDone ? Col8(46, 128, 98, 125)
                            : (bInv ? Col8(142, 32, 34, bCur ? 165 : 95) : (bCur ? Col8(126, 102, 58, 130) : Col8(24, 30, 34, 150)));
                        const FLinearColor BorderC = bDone ? LinCol(138, 226, 192, 240)
                            : (bInv ? LinCol(244, 88, 84, bCur ? 255 : 195) : (bCur ? LinCol(248, 222, 168, 255) : LinCol(169, 184, 182, 105)));
                        DrawSolidPoly(Box, 4, FillC);
                        DrawPolyline(Box, 4, BorderC, bCur ? 2.4f * S : 1.3f * S, true);
                        const FVector2f Mid = PDec.Map(0.5f * (U0 + U1), 0.55f);
                        DrawVecArrow(Mid, 16.0f * S, St.DecryptSeqArrows[K],
                            bDone ? LinCol(138, 226, 192, 245) : (bInv ? LinCol(255, 196, 192, 255) : LinCol(244, 243, 235, 250)));
                        if (bInv)
                        {
                            DrawTextEx(TEXT("逆向"), PDec.Map(0.5f * (U0 + U1), 0.34f), 8, true, C_Crimson, 0);
                        }
                    }
                    const FString SeqTip = St.DecryptStage == 1
                        ? TEXT("按顺序输入高亮方向键 [↑ ↓ ← →]")
                        : (St.DecryptStage == 2
                            ? TEXT("按顺序输入方向键  ·  红框 [逆向] 需按相反方向!")
                            : TEXT("高压模式: 红框 [逆向] 按相反方向  ·  按错序列归零!"));
                    DrawTextEx(SeqTip, PDec.Map(0.5f, 0.735f), 8, true, St.DecryptStage >= 2 ? C_GoldHi : C_IvorySoft, 0);
                }
                else if (St.DecryptMode == 1) // Mode II: PhaseSync
                {
                    // Layer lock indicators
                    DrawTextEx(FString::Printf(TEXT("共振锁定进度: %d / %d 层"), St.DecryptPhaseLocked, St.DecryptPhaseNeeded),
                        PDec.Map(0.5f, 0.335f), 9, true, C_GoldHi, 0);
                    const float TrackU0 = 0.09f, TrackU1 = 0.91f, TrackW = TrackU1 - TrackU0;
                    DrawPanelQuad(PDec, TrackU0, 0.485f, TrackU1, 0.615f, Col8(24, 32, 36, 190), Col8(24, 32, 36, 190));
                    // Subtle sine reference wave inside oscilloscope track
                    for (int32 Seg = 0; Seg < 36; ++Seg)
                    {
                        const float T0 = float(Seg) / 36.0f, T1 = float(Seg + 1) / 36.0f;
                        const float V0 = 0.55f + 0.042f * FMath::Sin(T0 * 14.0f + T * 5.0f);
                        const float V1 = 0.55f + 0.042f * FMath::Sin(T1 * 14.0f + T * 5.0f);
                        DrawLineSeg(PDec.Map(TrackU0 + TrackW * T0, V0), PDec.Map(TrackU0 + TrackW * T1, V1),
                            LinCol(94, 188, 200, 92), 1.2f);
                    }
                    // Glowing mint target window
                    const float WinL = FMath::Clamp(St.DecryptPhaseWinCenter - St.DecryptPhaseWinWidth * 0.5f, 0.0f, 1.0f);
                    const float WinR = FMath::Clamp(St.DecryptPhaseWinCenter + St.DecryptPhaseWinWidth * 0.5f, 0.0f, 1.0f);
                    const float WU0 = TrackU0 + TrackW * WinL, WU1 = TrackU0 + TrackW * WinR;
                    DrawPanelQuad(PDec, WU0, 0.465f, WU1, 0.635f, Col8(54, 184, 138, 125), Col8(102, 232, 186, 145));
                    DrawLineSeg(PDec.Map(WU0, 0.465f), PDec.Map(WU0, 0.635f), LinCol(138, 226, 192, 250), 2.0f);
                    DrawLineSeg(PDec.Map(WU1, 0.465f), PDec.Map(WU1, 0.635f), LinCol(138, 226, 192, 250), 2.0f);

                    // Sweeping champagne-gold cursor needle
                    const float CurU = TrackU0 + TrackW * FMath::Clamp(St.DecryptPhaseCursor, 0.0f, 1.0f);
                    const bool bInsideWin = FMath::Abs(St.DecryptPhaseCursor - St.DecryptPhaseWinCenter) <= St.DecryptPhaseWinWidth * 0.5f;
                    DrawLineSeg(PDec.Map(CurU, 0.435f), PDec.Map(CurU, 0.665f),
                        bInsideWin ? LinCol(255, 245, 196, 255) : LinCol(240, 210, 168, 245), 3.4f * S);

                    const FString PhaseTip = St.DecryptStage >= 3
                        ? TEXT("游标进入绿区时按 [SPACE] 锁定  ·  高压模式按偏回退 1 层!")
                        : TEXT("游标进入绿色共振区时按 [SPACE / ENTER] 锁定该层");
                    DrawTextEx(PhaseTip, PDec.Map(0.5f, 0.725f), 8, true, bInsideWin ? C_MintHi : C_IvorySoft, 0);
                }
                else // Mode III: FreqMatrix
                {
                    const int32 Cnt = FMath::Clamp(St.DecryptFreqCount, 1, St.DecryptFreqCurrent.Num());
                    const int32 MaxLv = FMath::Max(2, St.DecryptFreqMaxLevel);
                    const float ColSpan = 0.72f / float(Cnt);
                    const float StartU = 0.5f - (Cnt * ColSpan) * 0.5f;
                    for (int32 C = 0; C < Cnt; ++C)
                    {
                        const float MidU = StartU + (C + 0.5f) * ColSpan;
                        const float BarW = ColSpan * 0.42f;
                        const bool bSel = (C == St.DecryptFreqSelected);
                        const bool bInv = C < St.DecryptFreqInverted.Num() && St.DecryptFreqInverted[C] != 0;
                        const int32 CurV = St.DecryptFreqCurrent[C];
                        const int32 TgtV = C < St.DecryptFreqTarget.Num() ? St.DecryptFreqTarget[C] : 1;
                        const bool bMatch = (CurV == TgtV);

                        const float TopV = 0.38f, BotV = 0.70f, SpanV = BotV - TopV;
                        const FVector2f ColBox[4] = {
                            PDec.Map(MidU - BarW * 0.5f, TopV), PDec.Map(MidU + BarW * 0.5f, TopV),
                            PDec.Map(MidU + BarW * 0.5f, BotV), PDec.Map(MidU - BarW * 0.5f, BotV)
                        };
                        DrawSolidPoly(ColBox, 4, Col8(20, 26, 30, 185));
                        DrawPolyline(ColBox, 4,
                            bSel ? LinCol(248, 222, 168, 255) : (bMatch ? LinCol(110, 224, 178, 210) : LinCol(169, 184, 182, 95)),
                            bSel ? 2.4f * S : 1.2f * S, true);

                        const float FillFrac = float(CurV) / float(MaxLv);
                        const float FillTopV = BotV - SpanV * FillFrac;
                        DrawPanelQuad(PDec, MidU - BarW * 0.42f, FillTopV, MidU + BarW * 0.42f, BotV,
                            bMatch ? C_Mint : (bInv ? C_Crimson : C_Teal),
                            bMatch ? C_MintHi : (bSel ? C_Gold : C_Sage));

                        // Target gold hairline marker
                        const float TgtFrac = float(TgtV) / float(MaxLv);
                        const float TgtLineV = BotV - SpanV * TgtFrac;
                        DrawLineSeg(PDec.Map(MidU - BarW * 0.72f, TgtLineV), PDec.Map(MidU + BarW * 0.72f, TgtLineV),
                            bMatch ? LinCol(138, 226, 192, 255) : LinCol(248, 222, 168, 250), 2.4f * S);

                        if (bInv)
                        {
                            DrawTextEx(TEXT("反相"), PDec.Map(MidU, 0.315f), 8, true, C_Crimson, 0);
                        }
                        DrawTextEx(FString::Printf(TEXT("CH%d %d/%d"), C + 1, CurV, TgtV),
                            PDec.Map(MidU, 0.722f), 8, bSel, bMatch ? C_MintHi : (bSel ? C_GoldHi : C_IvorySoft), 0);
                    }
                    const FString FreqTip = St.bDecryptFreqRequiresConfirm
                        ? (St.bDecryptFreqAllAligned
                            ? TEXT("全部频段已对齐! 立即按 [SPACE] 确认锁频!")
                            : TEXT("[←/→] 选通道  [↑/↓] 调频率 ([反相]上下颠倒)  ·  齐平后按 [SPACE] 确认"))
                        : TEXT("[←/→] 切换通道  [↑/↓] 调节频率对齐金色目标线 ([反相]上下颠倒)");
                    DrawTextEx(FreqTip, PDec.Map(0.5f, 0.772f), 8, true,
                        St.bDecryptFreqAllAligned ? C_MintHi : C_GoldHi, 0);
                }

                DrawTextEx(TEXT("[↑ ↓ ← →] / [SPACE] 破译操作   ·   其余指挥操作已锁定   ·   [ESC] 放弃破译"),
                    PDec.Map(0.5f, 0.880f), 8, true, C_Sage, 0);
            }
        }
        else
        {
        const float PodW = 424.0f * S, PodH = 180.0f * S;
        const FPanel3DTransform PVit = {
            28.0f * S + PodW * 0.5f + RigShiftX * 0.65f - (1.0f - PanelBoot) * 75.0f * S,
            H - 52.0f * S - PodH * 0.5f + RigShiftY * 0.55f,
            PodW, PodH, FMath::DegreesToRadians(-12.0f), FMath::DegreesToRadians(-4.0f), BootZSlide, 1400.0f * S
        };
        DrawTiltedGlassPanel(3, PVit, 12.0f * S);

        if (PanelAlphaMul > 0.25f)
        {
            const FVector2f WellQ[4] = { PVit.Map(0.03f, 0.08f), PVit.Map(0.36f, 0.08f), PVit.Map(0.36f, 0.92f), PVit.Map(0.03f, 0.92f) };
            DrawSolidPoly(WellQ, 4, Col8(14, 17, 16, 95));
            DrawPolyline(WellQ, 4, LinCol(244, 243, 235, 45), 1.0f, true);

            const FVector2f ChC = PVit.Map(0.195f, 0.54f);
            const bool bGyroOn = FMath::Abs(St.GyroRadS) > 0.65f;
            const float ChFov = 220.0f * S, ChDist = 4.6f, ChRx = 0.62f;
            auto ProjCh = [&](float X, float Y, float Z) -> FVector2f { return Proj3D(Rot3D(X, Y, Z, ChRx, 0.0f, 0.0f), ChC.X, ChC.Y, ChFov, ChDist); };
            const FLinearColor CompL = bGyroOn ? LinCol(240, 210, 168, 220) : LinCol(244, 243, 235, 68);
            for (int32 I = 0; I < 36; ++I)
            {
                const float A0 = (float(I) / 36.0f) * 2.0f * PI, A1 = (float(I + 1) / 36.0f) * 2.0f * PI;
                DrawLineSeg(ProjCh(FMath::Cos(A0) * 1.35f, 0.35f, FMath::Sin(A0) * 1.35f),
                            ProjCh(FMath::Cos(A1) * 1.35f, 0.35f, FMath::Sin(A1) * 1.35f), CompL, bGyroOn ? 1.6f : 1.0f);
            }
            auto DrawWireBox3D = [&](float BX, float BY, float BZ, float SX, float SY, float SZ, float Yaw, const FLinearColor& EdgeC)
            {
                const float Off[8][3] = {{-SX,-SY,-SZ},{SX,-SY,-SZ},{SX,SY,-SZ},{-SX,SY,-SZ},{-SX,-SY,SZ},{SX,-SY,SZ},{SX,SY,SZ},{-SX,SY,SZ}};
                FVector2f P[8];
                for (int32 K = 0; K < 8; ++K)
                {
                    const FVector3f R1 = Rot3D(Off[K][0] + BX, Off[K][1] + BY, Off[K][2] + BZ, 0.0f, Yaw, 0.0f);
                    P[K] = ProjCh(R1.X, R1.Y, R1.Z);
                }
                const int32 Edges[12][2] = {{0,1},{1,2},{2,3},{3,0},{4,5},{5,6},{6,7},{7,4},{0,4},{1,5},{2,6},{3,7}};
                for (int32 E = 0; E < 12; ++E) DrawLineSeg(P[Edges[E][0]], P[Edges[E][1]], EdgeC, 1.15f);
            };
            const FLinearColor HullL = St.bFriendlyRed ? LinCol(238, 126, 62, 230) : LinCol(94, 188, 200, 230);
            const float WPos[4][3] = {{-0.66f,0.22f,-0.58f},{0.66f,0.22f,-0.58f},{-0.66f,0.22f,0.58f},{0.66f,0.22f,0.58f}};
            for (int32 K = 0; K < 4; ++K) DrawWireBox3D(WPos[K][0], WPos[K][1], WPos[K][2], 0.15f, 0.15f, 0.22f, Owner->ChassisYawRad, LinCol(244, 243, 235, 150));
            DrawWireBox3D(0.0f, 0.10f, 0.0f, 0.54f, 0.17f, 0.68f, Owner->ChassisYawRad, HullL);
            DrawWireBox3D(0.0f, -0.25f, 0.0f, 0.32f, 0.18f, 0.36f, 0.0f, LinCol(244, 243, 235, 235));
            DrawWireBox3D(0.0f, -0.27f, -0.62f, 0.055f, 0.055f, 0.48f, 0.0f, LinCol(240, 210, 168, 245));
            DrawTextEx(bGyroOn ? FString::Printf(TEXT("小陀螺 %.1f rad/s"), FMath::Abs(St.GyroRadS)) : TEXT("小陀螺 关闭"),
                PVit.Map(0.045f, 0.10f), 8, true, bGyroOn ? C_GoldHi : C_Sage);

            const bool bInfantry = St.OwnRobotNumber == 3 || St.OwnRobotNumber == 4;
            DrawTextEx(bInfantry ? FString::Printf(TEXT("%02d号 步兵  Lv.%d/%d"), St.OwnRobotNumber, St.OwnLevel, St.OwnTeamLevelCap)
                    : FString(TEXT("07号 // 哨兵S7")), PVit.Map(0.39f, 0.08f), 8, false, C_Sage);
            DrawTextEx(bInfantry ? FString::Printf(TEXT("经验 %.1f"), St.OwnExperienceTenths / 10.)
                    : FString(St.bFriendlyRed ? TEXT("红方 S7") : TEXT("蓝方 S7")),
                PVit.Map(0.96f, 0.08f), 9, true, St.bFriendlyRed ? C_Verm : C_Teal, 1);
            const float HpPct = FMath::Clamp(float(St.OwnHp) / float(FMath::Max(1, St.OwnMaxHp)), 0.0f, 1.0f);
            const FColor HpCol = HpPct < 0.30f ? C_Crimson : (HpPct < 0.60f ? C_Gold : C_Mint);
            DrawTextEx(FString::FromInt(St.OwnHp), PVit.Map(0.39f, 0.16f), 24, true, C_Ivory);
            DrawTextEx(FString::Printf(TEXT("/ %d 血量"), St.OwnMaxHp), PVit.Map(0.58f, 0.25f), 9, false, C_Sage);
            DrawTextEx(HpPct < 0.30f ? TEXT("危急") : (HpPct < 0.60f ? TEXT("警戒") : TEXT("正常")),
                PVit.Map(0.96f, 0.25f), 8, true, HpCol, 1);

            const FVector2f HpBg[4] = { PVit.Map(0.405f, 0.37f), PVit.Map(0.96f, 0.37f), PVit.Map(0.945f, 0.44f), PVit.Map(0.39f, 0.44f) };
            DrawSolidPoly(HpBg, 4, Col8(244, 243, 235, 30));
            if (Owner->OwnHpGhostPct > HpPct + 0.002f)
            {
                const float UE = 0.39f + 0.555f * Owner->OwnHpGhostPct;
                const FVector2f GQ[4] = { PVit.Map(0.405f, 0.37f), PVit.Map(UE + 0.015f, 0.37f), PVit.Map(UE, 0.44f), PVit.Map(0.39f, 0.44f) };
                DrawSolidPoly(GQ, 4, Col8(244, 243, 235, 195));
            }
            if (HpPct > 0.005f)
            {
                const float UE = 0.39f + 0.555f * HpPct;
                const FVector2f FQ[4] = { PVit.Map(0.405f, 0.37f), PVit.Map(UE + 0.015f, 0.37f), PVit.Map(UE, 0.44f), PVit.Map(0.39f, 0.44f) };
                const FColor FC[4] = { HpCol, C_MintHi, C_MintHi, HpCol };
                DrawPoly(FQ, 4, FC);
            }

            const FVector2f EcgQ[4] = { PVit.Map(0.39f, 0.49f), PVit.Map(0.96f, 0.49f), PVit.Map(0.96f, 0.74f), PVit.Map(0.39f, 0.74f) };
            DrawSolidPoly(EcgQ, 4, Col8(14, 17, 16, 92));
            DrawPolyline(EcgQ, 4, LinCol(244, 243, 235, 38), 1.0f, true);
            const TArray<float>& Ecg = Owner->GetEcgSamples();
            if (Ecg.Num() > 2)
            {
                LineScratch.Reset();
                for (int32 I = 0; I < Ecg.Num(); ++I)
                {
                    const FVector2f Pt = PVit.Map(0.395f + (float(I) / float(Ecg.Num() - 1)) * 0.56f, 0.625f - Ecg[I] * 0.10f);
                    LineScratch.Add(FVector2D(Pt.X, Pt.Y));
                }
                FSlateDrawElement::MakeLines(OutDrawElements, LayerId + 2, AllottedGeometry.ToPaintGeometry(),
                    LineScratch, ESlateDrawEffect::None, EffectiveHit > 0.15f ? LinCol(224, 67, 56, 245) : LinCol(88, 184, 148, 240), true, 1.5f);
            }

            const TCHAR* Mods[7] = { TEXT("裁判"), TEXT("图传"), TEXT("底盘"), TEXT("发射"), TEXT("视觉"), TEXT("通信"), TEXT("电容") };
            for (int32 I = 0; I < 7; ++I)
            {
                const float U0 = 0.39f + I * 0.082f, U1 = U0 + 0.075f;
                const bool bOk = (St.ModuleStatusMask & (1 << I)) != 0;
                const FVector2f MQ[4] = { PVit.Map(U0, 0.79f), PVit.Map(U1, 0.79f), PVit.Map(U1, 0.92f), PVit.Map(U0, 0.92f) };
                DrawSolidPoly(MQ, 4, Col8(244, 243, 235, 24));
                DrawLineSeg(PVit.Map(U0, 0.79f), PVit.Map(U1, 0.79f), bOk ? LinCol(96, 214, 168, 250) : LinCol(245, 82, 72, 250), 2.4f);
                DrawTextEx(Mods[I], PVit.Map((U0 + U1) * 0.5f, 0.815f), 7, true, C_Ivory, 0);
            }
        }
        } // end !St.bCommanderMode (Bottom-Left Vitals)

        // =====================================================================
        // 04. BOTTOM-RIGHT HIGH-RES ARCHITECTURAL RMUC2027 3D/2D TACTICAL MINIMAP
        // =====================================================================
        const float MapW = 436.0f * S, MapH = 290.0f * S;
        const FPanel3DTransform PMap = {
            W - 28.0f * S - MapW * 0.5f + RigShiftX * 0.65f + (1.0f - PanelBoot) * 75.0f * S,
            H - 52.0f * S - MapH * 0.5f + RigShiftY * 0.55f,
            MapW, MapH, FMath::DegreesToRadians(11.0f), FMath::DegreesToRadians(-4.0f), BootZSlide, 1400.0f * S
        };
        DrawTiltedGlassPanel(4, PMap, 12.0f * S);

        if (PanelAlphaMul > 0.25f)
        {
            DrawTextEx(TEXT("RMUC 2027 // 战术全息沙盘"), PMap.Map(0.032f, 0.028f), 8, false, C_Sage);
            DrawTextEx(Owner->IsMinimap3D() ? TEXT("[M] 3D 全息") : TEXT("[M] 2D 平面"), PMap.Map(0.968f, 0.028f), 8, true, C_GoldHi, 1);

            const FVector2f MWell[4] = { PMap.Map(0.032f, 0.105f), PMap.Map(0.968f, 0.105f), PMap.Map(0.968f, 0.905f), PMap.Map(0.032f, 0.905f) };
            DrawSolidPoly(MWell, 4, Col8(10, 14, 16, 175));
            DrawPolyline(MWell, 4, LinCol(244, 243, 235, 56), 1.0f, true);

            const bool bMapOfflineOverheat = !St.bCommanderMode && St.bFpvVideoCut;
            if (St.bDartBlackoutActive || bMapOfflineOverheat)
            {
                DrawTextEx(TEXT("MAP OFFLINE // 地图信号离线"), PMap.Map(0.5f, 0.39f), 11, true, C_Crimson, 0);
                if (St.bDartBlackoutActive)
                {
                    DrawTextEx(FString::Printf(TEXT("敌方飞镖干扰 — 剩余 %.1f 秒恢复"), St.DartBlackoutRemainS),
                        PMap.Map(0.5f, 0.54f), 9, false, C_GoldHi, 0);
                    DrawTextEx(TEXT("敌我车辆血量与实时定位暂时隐藏"), PMap.Map(0.5f, 0.67f), 8, false, C_SageDark, 0);
                }
                else
                {
                    DrawTextEx(St.bOverheatMatchLocked
                        ? TEXT("枪口严重超热 — 本局发射机构永久锁定")
                        : FString::Printf(TEXT("枪口热量超限 — 冷却至 0 后恢复 (当前 %.0f%%)"), St.BarrelHeatPct * 100.0f),
                        PMap.Map(0.5f, 0.54f), 9, false, C_GoldHi, 0);
                    DrawTextEx(TEXT("第一视角图传与战术小地图暂时下线"), PMap.Map(0.5f, 0.67f), 8, false, C_SageDark, 0);
                }
            }
            else
            {
            // Project the REAL high-resolution architectural RMUC2027 blueprint onto a 14x8 subdivided 3D floor mesh!
            // Pull MDist back in 3D tilted mode so the closer bottom corners stay 100% inside the glass well frame.
            const float Tilt = Owner->MapTiltRad;
            const float TiltNorm = FMath::Clamp(Tilt / 0.56f, 0.0f, 1.0f);
            const FVector2f MC = PMap.Map(0.5f, 0.505f - 0.028f * TiltNorm);
            const float MYaw = FMath::Sin(T * 0.30f) * 0.030f * TiltNorm;
            const float MFov = 342.0f * S;
            const float MDist = 26.4f + TiltNorm * 6.8f;

            auto ProjMap = [&](float AX, float AY, float AZ) -> FVector2f
            {
                const float Rx = -Tilt * 1.26f;
                const FVector3f R = Rot3D(AX, AY, -AZ, Rx, 0.0f, MYaw);
                return Proj3D(R, MC.X, MC.Y, MFov, MDist);
            };

            // 4A. High-Resolution Architectural RMUC2027 Texture (TexMinimap = 1120x640 real blueprint!)
            if (St.MinimapTexture && IsValid(St.MinimapTexture))
            {
                if (MinimapBrush.GetResourceObject() != St.MinimapTexture)
                {
                    MinimapBrush.SetResourceObject(St.MinimapTexture);
                    MinimapBrush.ImageSize = FVector2D(St.MinimapTexture->GetSizeX(), St.MinimapTexture->GetSizeY());
                }
                const FSlateResourceHandle MapHandle = FSlateApplication::Get().GetRenderer()->GetResourceHandle(MinimapBrush);
                // Exact texture padding matching generate_rmuc2026_ui.py (pad_x=24/1120, pad_y=20/640)
                const float PadU = 24.0f / 1120.0f;
                const float PadV = 20.0f / 640.0f;
                constexpr int32 SubX = 14, SubY = 8;
                VertScratch.Reset();
                IdxScratch.Reset();
                const FColor MapTint = Col8(242, 246, 248, 242);
                for (int32 Iy = 0; Iy <= SubY; ++Iy)
                {
                    const float Fy = float(Iy) / float(SubY);
                    const float AY = (Fy - 0.5f) * 16.0f;
                    const float V  = FMath::Lerp(PadV, 1.0f - PadV, Fy);
                    for (int32 Ix = 0; Ix <= SubX; ++Ix)
                    {
                        const float Fx = float(Ix) / float(SubX);
                        const float AX = (Fx - 0.5f) * 28.0f;
                        const float U  = FMath::Lerp(PadU, 1.0f - PadU, Fx);
                        const FVector2f Pos = ProjMap(AX, AY, 0.0f);
                        VertScratch.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RT, Pos, FVector2f(U, V), MapTint));
                    }
                }
                for (int32 Iy = 0; Iy < SubY; ++Iy)
                {
                    for (int32 Ix = 0; Ix < SubX; ++Ix)
                    {
                        const SlateIndex R0 = static_cast<SlateIndex>(Iy * (SubX + 1) + Ix);
                        const SlateIndex R1 = static_cast<SlateIndex>((Iy + 1) * (SubX + 1) + Ix);
                        IdxScratch.Add(R0); IdxScratch.Add(R0 + 1); IdxScratch.Add(R1 + 1);
                        IdxScratch.Add(R0); IdxScratch.Add(R1 + 1); IdxScratch.Add(R1);
                    }
                }
                FSlateDrawElement::MakeCustomVerts(OutDrawElements, LayerId, MapHandle, VertScratch, IdxScratch, nullptr, 0, 0);
            }

            // Crisp Arena Perimeter Frame
            const FVector2f FloorC[4] = { ProjMap(-14, -8, 0), ProjMap(14, -8, 0), ProjMap(14, 8, 0), ProjMap(-14, 8, 0) };
            DrawPolyline(FloorC, 4, LinCol(244, 243, 235, 130), 1.2f, true);

            // 4B. Subtle 3D Elevation Wireframe Stems ONLY in 3D Holo Mode (preserves crisp blueprint detail!)
            if (Tilt > 0.08f)
            {
                const TArray<FRhine3DMapCell>& Cells = Owner->GetArenaCells();
                const float HFactor = 0.72f * (Tilt / 0.56f);
                for (int32 I = 0; I < Cells.Num(); I += 2)
                {
                    const FRhine3DMapCell& C = Cells[I];
                    const float H3D = C.HeightM * HFactor;
                    if (H3D > 0.32f)
                    {
                        DrawLineSeg(ProjMap(C.ArenaX, C.ArenaY, 0.0f), ProjMap(C.ArenaX, C.ArenaY, H3D),
                            LinCol(244, 243, 235, 32), 0.75f);
                    }
                }
            }

            // 4C. Live Outpost Gain-Zone Color Flip + Compact CAD Tower Ring on the Minimap!
            auto DrawMapOutpost = [&](const FRhine3DOutpostState& Post, bool bSiteRed)
            {
                const float OX = Post.bHasMapPos ? Post.ArenaX : (bSiteRed ? -3.06f : 3.06f);
                const float OY = Post.bHasMapPos ? Post.ArenaY : (bSiteRed ? -3.89f : 3.89f);
                const FVector2f OP = ProjMap(OX, OY, 0.08f);
                const bool bCaptured = (Post.bControllerRed != bSiteRed) || (Post.bOwnerRed != bSiteRed);
                const bool bTransitioning = Post.TransitionPct > 0.01f || Post.PhaseLabel == TEXT("CONTESTED");
                const bool bDestroyed = (Post.Hp <= 0);
                const FColor OuterC = !bDestroyed ? (Post.bOwnerRed ? C_Verm : C_Teal) : C_NeutralGry;
                const FColor CtrlC  = Post.bControllerRed ? C_Verm : C_Teal;

                const FColor ContourColor = Post.PhaseLabel == TEXT("CONTESTED") ? C_GoldHi :
                    (bTransitioning ? (Post.bControllerRed ? C_Teal : C_Verm) : CtrlC);
                const auto DrawZoneOutline = [&](const TArray<FVector2f>& Points, float Height)
                {
                    if (Points.Num() < 3) return;
                    TArray<FVector2f, TInlineAllocator<16>> Projected;
                    for (const auto& Point : Points)
                    {
                        Projected.Add(ProjMap(Point.X, Point.Y, Height));
                    }
                    const bool bEmphasis = bCaptured || bTransitioning || bDestroyed;
                    DrawPolyline(Projected.GetData(), Projected.Num(),
                        LinCol(ContourColor.R, ContourColor.G, ContourColor.B, bEmphasis ? 235 : 145),
                        bEmphasis ? 1.6f : 1.0f, true);
                };
                DrawZoneOutline(Post.ZonePolyArena, 0.04f);
                DrawZoneOutline(Post.HighlandPolyArena, 0.04f);

                // Compact hollow/dual-ring tower badge centered directly on the CAD outpost tower
                if (bCaptured || bTransitioning)
                {
                    const float PulseR = (6.5f + 4.0f * FMath::Abs(FMath::Sin(T * 4.2f))) * S;
                    DrawArcStrip(OP, PulseR - 1.3f * S, PulseR, 0.0f, 360.0f, C_GoldHi, C_GoldHi, 20);
                }
                DrawArcStrip(OP, 3.2f * S, 5.2f * S, 0.0f, 360.0f, OuterC, OuterC, 18);
                DrawArcStrip(OP, 0.0f, 2.6f * S, 0.0f, 360.0f, CtrlC, CtrlC, 16);
                DrawArcStrip(OP, 5.2f * S, 6.0f * S, 0.0f, 360.0f, Col8(244, 243, 235, 210), Col8(244, 243, 235, 210), 18);
            };
            DrawMapOutpost(EffRedPost, true);
            DrawMapOutpost(EffBluePost, false);

            // 4D. Sweeping Champagne-Gold Radar Scan Beam
            const float Ra = Owner->RadarAngleRad;
            const FVector2f MCent = ProjMap(0, 0, 0.06f);
            const FVector2f B1 = ProjMap(FMath::Cos(Ra) * 14.0f, FMath::Sin(Ra) * 8.0f, 0.06f);
            const FVector2f B2 = ProjMap(FMath::Cos(Ra - 0.34f) * 14.0f, FMath::Sin(Ra - 0.34f) * 8.0f, 0.06f);
            const FVector2f BeamTri[3] = { MCent, B1, B2 };
            const FColor BeamCol[3] = { Col8(240, 210, 168, 56), Col8(240, 210, 168, 72), Col8(240, 210, 168, 0) };
            DrawPoly(BeamTri, 3, BeamCol);
            DrawLineSeg(MCent, B1, LinCol(240, 210, 168, 210), 1.3f);

            // 4E. Live Robot Unit Pins + Clamped Player FOV Cone + Radar Ping Ripples
            const TArray<float>& Pulses = Owner->GetPinPulses();
            for (int32 I = 0; I < St.MapPins.Num(); ++I)
            {
                const FRhine3DMapPin& Pin = St.MapPins[I];
                const FVector2f P0 = ProjMap(Pin.ArenaX, Pin.ArenaY, 0.06f);
                const FVector2f P1 = ProjMap(Pin.ArenaX, Pin.ArenaY, 0.20f + (Tilt / 0.56f) * 0.85f);
                const FColor PCol = Pin.bIsRed ? C_Verm : C_Teal;

                if (Pin.bIsSelf)
                {
                    auto ClampRay = [&](float Ang) -> FVector2f
                    {
                        const float DX = FMath::Cos(Ang), DY = FMath::Sin(Ang);
                        float MaxLen = 4.5f;
                        if (DX > 1e-4f)  MaxLen = FMath::Min(MaxLen, (13.85f - Pin.ArenaX) / DX);
                        if (DX < -1e-4f) MaxLen = FMath::Min(MaxLen, (-13.85f - Pin.ArenaX) / DX);
                        if (DY > 1e-4f)  MaxLen = FMath::Min(MaxLen, (7.85f - Pin.ArenaY) / DY);
                        if (DY < -1e-4f) MaxLen = FMath::Min(MaxLen, (-7.85f - Pin.ArenaY) / DY);
                        MaxLen = FMath::Max(0.2f, MaxLen);
                        return ProjMap(Pin.ArenaX + DX * MaxLen, Pin.ArenaY + DY * MaxLen, 0.08f);
                    };
                    const FVector2f F1 = ClampRay(Pin.HeadingRad - 0.38f);
                    const FVector2f F2 = ClampRay(Pin.HeadingRad + 0.38f);
                    const FVector2f FovTri[3] = { P0, F1, F2 };
                    DrawSolidPoly(FovTri, 3, Col8(244, 243, 235, 58));
                }
                if (I < Pulses.Num() && Pulses[I] > 0.03f)
                {
                    const float Pulse = Pulses[I];
                    const float RipR = (5.0f + (1.0f - Pulse) * 16.0f) * S;
                    DrawArcStrip(P0, RipR - 1.3f * S, RipR, 0.0f, 360.0f,
                        Col8(240, 210, 168, static_cast<uint8>(Pulse * 215)),
                        Col8(240, 210, 168, static_cast<uint8>(Pulse * 215)), 18);
                }
                if (Tilt > 0.08f) DrawLineSeg(P0, P1, FLinearColor::FromSRGBColor(PCol), 1.3f);
                const float PinR = (Pin.bIsSelf ? 8.2f : 6.8f) * S;
                if (Pin.bRadarMarked)
                {
                    const float LockPulse = 0.5f + 0.5f * FMath::Sin(T * 7.5f + I * 1.3f);
                    const float LockR = PinR + (2.6f + LockPulse * 2.4f) * S;
                    const FColor LockCol = Pin.RadarVulnPct >= 30 ? C_Crimson : C_GoldHi;
                    DrawArcStrip(P1, LockR - 1.3f * S, LockR, 0.0f, 360.0f, LockCol, LockCol, 18);
                }
                else if (Pin.bRadarFriendlyTagged && !Pin.bIsSelf)
                {
                    DrawArcStrip(P1, PinR + 1.4f * S, PinR + 2.4f * S, 0.0f, 360.0f, C_Mint, C_Mint, 16);
                }
                DrawArcStrip(P1, 0.0f, PinR + 1.5f * S, 0.0f, 360.0f, Col8(14, 17, 16, 220), Col8(14, 17, 16, 220), 16);
                DrawArcStrip(P1, 0.0f, PinR, 0.0f, 360.0f, PCol, PCol, 16);
                if (Pin.bIsSelf) DrawArcStrip(P1, PinR + 0.5f * S, PinR + 2.0f * S, 0.0f, 360.0f, C_GoldHi, C_GoldHi, 16);
                DrawTextEx(Pin.Label, FVector2f(P1.X, P1.Y - 6.0f * S), 8, true, C_Ivory, 0);
                if (Pin.bRadarMarked && Pin.RadarVulnPct > 0)
                {
                    DrawTextEx(FString::Printf(TEXT("+%d%%"), Pin.RadarVulnPct),
                        FVector2f(P1.X, P1.Y - PinR - 11.0f * S), 7, true,
                        Pin.RadarVulnPct >= 30 ? C_Crimson : C_GoldHi, 0);
                }
            }

            // 4F. Airborne Micro-Aerial Drone Diamonds (elevated above ground pins on 3D minimap)
            for (const FRhine3DAerialMapPin& AP : St.AerialMapPins)
            {
                const FVector2f GroundP = ProjMap(AP.ArenaX, AP.ArenaY, 0.06f);
                const FVector2f AirP = ProjMap(AP.ArenaX, AP.ArenaY, 0.45f + (Tilt / 0.56f) * 1.45f);
                const FColor DCol = AP.bDiving ? C_GoldHi : (AP.bIsRed ? C_Verm : C_Teal);
                DrawLineSeg(GroundP, AirP, LinCol(DCol.R, DCol.G, DCol.B, 130), 1.0f);
                const float DR = (AP.bDiving ? 5.8f : 4.6f) * S;
                const FVector2f Dia[4] = {
                    FVector2f(AirP.X, AirP.Y - DR), FVector2f(AirP.X + DR, AirP.Y),
                    FVector2f(AirP.X, AirP.Y + DR), FVector2f(AirP.X - DR, AirP.Y)
                };
                DrawSolidPoly(Dia, 4, DCol);
                DrawPolyline(Dia, 4, LinCol(244, 243, 235, 225), 1.1f, true);
            }

            DrawTextEx(TEXT("RMUC 2027 真实场地  28m x 16m"), PMap.Map(0.032f, 0.922f), 7, false, C_Sage);
            DrawTextEx(FString::Printf(TEXT("扫描 %03d°"), FMath::RoundToInt(FMath::RadiansToDegrees(Ra))),
                PMap.Map(0.968f, 0.922f), 8, false, C_GoldHi, 1);
            } // end !St.bDartBlackoutActive
        }

        // =====================================================================
        // 05. EVENT TOAST, FACTION+VEHICLE COMBAT BROADCAST FEED & BUFF CHIPS
        // =====================================================================
        auto FitText = [&](FString Txt, float MaxPx, int32 Size, bool bBold) -> FString
        {
            if (MaxPx <= 12.0f * S || Txt.IsEmpty()) return FString();
            if (MeasureTextW(Txt, Size, bBold) <= MaxPx) return Txt;
            while (Txt.Len() > 1 && MeasureTextW(Txt + TEXT("…"), Size, bBold) > MaxPx)
            {
                Txt.LeftChopInline(1, EAllowShrinking::No);
            }
            return Txt + TEXT("…");
        };

        const bool bShowToast = (St.BannerEventTimer > 0.0f && !St.BannerEventText.IsEmpty()) || (Owner->SimToastTimer > 0.0f);
        if (bShowToast && PanelAlphaMul > 0.3f)
        {
            const float Wipe = EaseRhineOut(Owner->ToastWipeProgress);
            const float FullTW = 500.0f * S;
            const float TW = FullTW * FMath::Max(0.05f, Wipe);
            const float TH = 56.0f * S;
            const FPanel3DTransform PToast = { CX - (FullTW - TW) * 0.5f, 146.0f * S + TH * 0.5f, TW, TH, 0.0f, 0.0f, 0.0f, 1400.0f * S };
            DrawTiltedGlassPanel(6, PToast, 8.0f * S);
            DrawLineSeg(PToast.Map(1.0f, 0.0f), PToast.Map(1.0f, 1.0f), LinCol(240, 210, 168, 250), 2.5f * S);
            if (Wipe > 0.55f)
            {
                const FString& RawMsg = Owner->SimToastTimer > 0.0f ? Owner->SimToastText : St.BannerEventText;
                const FString Msg = FitText(RawMsg, FullTW - 36.0f * S, 12, true);
                DrawTextEx(TEXT("战术事件 // 优先播报"), FVector2f(CX, 152.0f * S), 8, true, C_GoldHi, 0);
                DrawTextEx(Msg, FVector2f(CX, 168.0f * S), 12, true, C_Ivory, 0);
            }
        }

        // Top-Right Structured Faction + Vehicle Combat Broadcast Feed (strictly clipped inside frame!)
        const int32 FeedCount = FMath::Min(5, St.BroadcastFeed.Num());
        if (FeedCount > 0 && PanelAlphaMul > 0.25f)
        {
            const float FW = 436.0f * S, RowH = 32.0f * S;
            const float TotalFH = FeedCount * RowH + 10.0f * S;
            const FPanel3DTransform PFeed = { W - 28.0f * S - FW * 0.5f + RigShiftX * 0.5f, 144.0f * S + TotalFH * 0.5f,
                FW, TotalFH, FMath::DegreesToRadians(9.0f), 0.0f, BootZSlide * 0.8f, 1400.0f * S };
            DrawTiltedGlassPanel(8, PFeed, 8.0f * S, 0.92f);

            for (int32 I = 0; I < FeedCount; ++I)
            {
                const FRhine3DBroadcastItem& Ev = St.BroadcastFeed[I];
                const float V0 = (5.0f * S + I * RowH) / TotalFH;
                const float V1 = (5.0f * S + (I + 1) * RowH - 3.0f * S) / TotalFH;

                const FColor ActorCol = TeamColor8(Ev.ActorTeam, 250);
                const FColor TargetCol = Ev.TargetTeam != 0 ? TeamColor8(Ev.TargetTeam, 248) : C_IvorySoft;

                DrawPanelQuad(PFeed, 0.015f, V0, 0.985f, V1, Col8(14, 18, 20, 72), Col8(14, 18, 20, 42));
                DrawPanelQuad(PFeed, 0.015f, V0, 0.028f, V1, ActorCol, ActorCol);

                const FVector2f RowL = PFeed.Map(0.042f, V0 + 0.03f / FMath::Max(1.0f, float(FeedCount)));
                const FVector2f TimeR = PFeed.Map(0.968f, V0 + 0.03f / FMath::Max(1.0f, float(FeedCount)));
                const float TimeW = Ev.TimeStr.IsEmpty() ? 0.0f : (MeasureTextW(Ev.TimeStr, 7, false) + 18.0f * S);
                const float RightLimitX = TimeR.X - TimeW;

                float CurX = RowL.X;
                const FString ActorTag = FitText(FString::Printf(TEXT("[%s]"), *Ev.ActorVehicle), RightLimitX - CurX, 8, true);
                if (!ActorTag.IsEmpty())
                {
                    DrawTextEx(ActorTag, FVector2f(CurX, RowL.Y), 8, true, ActorCol);
                    CurX += MeasureTextW(ActorTag, 8, true) + 3.0f * S;
                }

                const FString ActStr = FitText(FString::Printf(TEXT("> %s"), *Ev.ActionText), RightLimitX - CurX, 8, true);
                if (!ActStr.IsEmpty())
                {
                    DrawTextEx(ActStr, FVector2f(CurX, RowL.Y), 8, true, C_GoldHi);
                    CurX += MeasureTextW(ActStr, 8, true) + 4.0f * S;
                }

                if (!Ev.TargetName.IsEmpty() && RightLimitX - CurX > 16.0f * S)
                {
                    const FString TgtStr = FitText(Ev.TargetName, RightLimitX - CurX, 8, true);
                    if (!TgtStr.IsEmpty())
                    {
                        DrawTextEx(TgtStr, FVector2f(CurX, RowL.Y), 8, true, TargetCol);
                    }
                }

                if (!Ev.TimeStr.IsEmpty())
                {
                    DrawTextEx(Ev.TimeStr, TimeR, 7, false, C_Sage, 1);
                }
            }
        }

        // Bottom-Center: Commander Hotkey Glass Bar OR Standard 4 Vehicle Buff Chips
        const float BChipW = 90.0f * S, BChipH = 44.0f * S, BGap = 8.0f * S;
        if (St.bCommanderMode)
        {
            const float BarW = St.bDartOnlyMode ? 540.0f * S : 716.0f * S, BarH = 34.0f * S;
            const FPanel3DTransform PBar = {
                CX + RigShiftX * 0.35f, H - 52.0f * S - BarH * 0.5f + RigShiftY * 0.25f,
                BarW, BarH, 0.0f, FMath::DegreesToRadians(-5.0f), BootZSlide * 0.6f, 1400.0f * S
            };
            DrawTiltedGlassPanel(7, PBar, 8.0f * S);
            if (PanelAlphaMul > 0.25f)
            {
                const FString Hint = St.bDartOnlyMode
                    ? TEXT("[K/Space] 开闸发射  [Shift+K] 切目标  [L] 托盘  [0] 俯视  [F8] 换边")
                    : TEXT("[0] 俯视  [1-3] 观战  [4] 雷达高台  [V] 双倍易伤  [J] 干扰/破译  [K/Space] 飞镖");
                DrawTextEx(Hint, PBar.Map(0.5f, 0.30f), 8, true, C_Ivory, 0);
            }
        }
        else
        {
        const TCHAR* BuffCodes[4] = { TEXT("回血"), TEXT("防御"), TEXT("冷却"), TEXT("机关") };
        const FString HealSub = St.BuffRecoveryPct > 0
            ? FString::Printf(TEXT("+%d%%/s"), St.BuffRecoveryPct) : FString(TEXT("回血待命"));
        const FString ArmorSub = St.BuffDefencePct > 0
            ? FString::Printf(TEXT("-%d%% 减伤"), St.BuffDefencePct) : FString(TEXT("防御待命"));
        const FString CoolSub = St.BuffCoolingMult > 1.05f
            ? FString::Printf(TEXT("%.1fx 冷却"), St.BuffCoolingMult)
            : (St.FortressCoolingBonus > 0 ? FString::Printf(TEXT("+%d 冷却"), St.FortressCoolingBonus) : FString(TEXT("冷却待命")));
        const FString PowerSub = St.bBuffPower ? TEXT("机关激活") : TEXT("能量增益");
        const FString BuffSubs[4] = { HealSub, ArmorSub, CoolSub, PowerSub };
        const bool BuffOn[4] = {
            St.bBuffHeal || Owner->bSimBuffBoost, St.bBuffArmor || Owner->bSimBuffBoost,
            St.bBuffCooling, St.bBuffPower || Owner->bSimBuffBoost
        };
        const float RackW = 4 * BChipW + 3 * BGap;
        if (BlurBounds && PanelAlphaMul > 0.25f)
        {
            (*BlurBounds)[7].MinPt = FVector2f(CX - RackW * 0.5f + RigShiftX * 0.4f, H - 54.0f * S - BChipH - 6.0f * S);
            (*BlurBounds)[7].MaxPt = FVector2f(CX + RackW * 0.5f + RigShiftX * 0.4f, H - 54.0f * S);
            (*BlurBounds)[7].bVisible = true;
        }
        for (int32 I = 0; I < 4; ++I)
        {
            const float BX = CX - RackW * 0.5f + I * (BChipW + BGap) + BChipW * 0.5f + RigShiftX * 0.4f;
            const float BY = H - 54.0f * S - BChipH * 0.5f - (BuffOn[I] ? 7.0f * S : 0.0f) + RigShiftY * 0.35f;
            const FPanel3DTransform PBuf = { BX, BY, BChipW, BChipH, 0.0f, FMath::DegreesToRadians(-6.0f), BootZSlide * 0.6f, 1400.0f * S };
            DrawTiltedGlassPanel(-1, PBuf, 7.0f * S, BuffOn[I] ? 1.0f : 0.52f);
            if (BuffOn[I] && PanelAlphaMul > 0.25f)
            {
                DrawLineSeg(PBuf.Map(0.0f, 0.0f), PBuf.Map(0.92f, 0.0f), LinCol(240, 210, 168, 245), 2.0f);
                const float Sw = FMath::Fmod(T * 0.55f + I * 0.18f, 1.4f) - 0.2f;
                if (Sw > 0.0f && Sw < 1.0f)
                {
                    const FVector2f Sh[4] = {
                        PBuf.Map(FMath::Clamp(Sw - 0.14f, 0.0f, 1.0f), 0.0f), PBuf.Map(FMath::Clamp(Sw + 0.04f, 0.0f, 1.0f), 0.0f),
                        PBuf.Map(FMath::Clamp(Sw - 0.06f, 0.0f, 1.0f), 1.0f), PBuf.Map(FMath::Clamp(Sw - 0.24f, 0.0f, 1.0f), 1.0f)
                    };
                    DrawSolidPoly(Sh, 4, Col8(240, 210, 168, 52));
                }
            }
            if (PanelAlphaMul > 0.25f)
            {
                DrawTextEx(BuffCodes[I], PBuf.Map(0.5f, 0.16f), 10, true, BuffOn[I] ? C_GoldHi : C_Sage, 0);
                DrawTextEx(BuffSubs[I],  PBuf.Map(0.5f, 0.54f), 8, false, BuffOn[I] ? C_IvorySoft : C_SageDark, 0);
            }
        }

        // Stacked Rhine Lab 3D Status Pills directly above the 4 Buff Chips (strictly hidden in Commander mode!)
        float PillStackY = H - 54.0f * S - BChipH - 22.0f * S + RigShiftY * 0.35f;
        auto DrawRhineStatusPill = [&](const FString& Label, const FLinearColor& AccentLin, const FColor& TextCol)
        {
            const float ZW = 408.0f * S, ZH = 24.0f * S;
            const FPanel3DTransform PZone = {
                CX + RigShiftX * 0.4f, PillStackY,
                ZW, ZH, 0.0f, FMath::DegreesToRadians(-5.0f), BootZSlide * 0.5f, 1400.0f * S
            };
            DrawTiltedGlassPanel(-1, PZone, 5.0f * S, 0.90f);
            DrawLineSeg(PZone.Map(0.0f, 0.0f), PZone.Map(0.0f, 1.0f), AccentLin, 2.5f * S);
            DrawLineSeg(PZone.Map(0.0f, 0.0f), PZone.Map(0.95f, 0.0f), AccentLin, 1.2f);
            DrawTextEx(Label, PZone.Map(0.5f, 0.24f), 8, true, TextCol, 0);
            PillStackY -= 28.0f * S;
        };

        if (PanelAlphaMul > 0.25f)
        {
            if (!St.ZoneStatusText.IsEmpty())
            {
                DrawRhineStatusPill(St.ZoneStatusText,
                    St.bZoneStatusLocked ? LinCol(238, 126, 62, 235) : LinCol(88, 184, 148, 240),
                    St.bZoneStatusLocked ? C_GoldHi : C_Mint);
            }
            if (!St.TraversalBuffText.IsEmpty())
            {
                DrawRhineStatusPill(St.TraversalBuffText,
                    St.bTraversalStacked ? LinCol(240, 210, 168, 248)
                        : (St.bTraversalCooling ? LinCol(94, 188, 200, 242) : LinCol(88, 184, 148, 240)),
                    St.bTraversalStacked ? C_GoldHi : (St.bTraversalCooling ? C_Teal : C_MintHi));
            }
            if (St.bRemoteHealPending)
            {
                DrawRhineStatusPill(
                    FString::Printf(TEXT("远程回血生效倒计时  //  剩余 %.1fs (+60%% 血量 · 战亡取消不退币)"), St.RemoteHealRemainS),
                    LinCol(138, 226, 192, 245), C_MintHi);
            }
            else if (St.bOwnAlive && St.OwnHp < St.OwnMaxHp)
            {
                DrawRhineStatusPill(
                    FString::Printf(TEXT("[H] 远程回血 (-%dG -> 6s后 +60%%)  //  %s"),
                        St.RemoteHealCost, St.bRemoteHealAvailable ? TEXT("脱战就绪") : TEXT("需脱战6秒/金币充足")),
                    St.bRemoteHealAvailable ? LinCol(88, 184, 148, 215) : LinCol(169, 184, 182, 140),
                    St.bRemoteHealAvailable ? C_Mint : C_Sage);
            }
            if (St.OwnRadarVulnPct > 0)
            {
                DrawRhineStatusPill(
                    FString::Printf(TEXT("敌方雷达锁定  //  承受 +%d%% 雷达易伤 (躲入高地/隧道盲区脱锁)"), St.OwnRadarVulnPct),
                    St.OwnRadarVulnPct >= 30 ? LinCol(232, 72, 68, 248) : LinCol(238, 126, 62, 240),
                    St.OwnRadarVulnPct >= 30 ? C_Crimson : C_GoldHi);
            }
            else if (St.OwnEnemyRadarMarkProgress >= 100.0f && St.bEnemyRadarSuppressed)
            {
                DrawRhineStatusPill(
                    TEXT("敌方雷达锁定  //  己方电磁干扰波压制中 (0% 易伤)"),
                    LinCol(88, 184, 148, 235), C_MintHi);
            }
            if (St.FriendlyRadarDoubleVulnActiveS > 0.0f)
            {
                DrawRhineStatusPill(
                    FString::Printf(TEXT("己方雷达双倍易伤生效中  //  剩余 %.1fs (已标记敌车易伤翻倍)"), St.FriendlyRadarDoubleVulnActiveS),
                    LinCol(240, 210, 168, 248), C_GoldHi);
            }
            else if (St.EnemyRadarDoubleVulnActiveS > 0.0f && !St.bEnemyRadarSuppressed)
            {
                DrawRhineStatusPill(
                    FString::Printf(TEXT("警告: 敌方双倍易伤激活  //  剩余 %.1fs"), St.EnemyRadarDoubleVulnActiveS),
                    LinCol(232, 72, 68, 245), C_Crimson);
            }
        }
        } // end !St.bCommanderMode (Buff Chips & Zone/Traversal/RemoteHeal Pills)

        // RMUC 2027 V1.0.0 Penalty & Respawn Overlays (Dart Blackout / Overheat FPV Video Cut / Overpower / Overspeed / Dynamic Respawn)
        if (PanelAlphaMul > 0.25f && St.bDartBlackoutActive)
        {
            const bool bOwnOutpostDown = St.bFriendlyRed ? (St.RedOutpost.Hp <= 0) : (St.BlueOutpost.Hp <= 0);
            if (St.bCommanderRadarStandView)
            {
                DrawTextEx(FString::Printf(TEXT("选手端图传受飞镖干扰 (%.1fs) · 战术沙盘/血量离线  //  场外雷达高台独立光学正常"), St.DartBlackoutRemainS),
                    FVector2f(CX, 150.0f * S), 8, true, C_GoldHi, 0);
            }
            else
            {
                const FPanel3DTransform PBlk = { CX, CY - 12.0f * S, 520.0f * S, 86.0f * S, 0.0f, 0.0f, 0.0f, 1400.0f * S };
                DrawTiltedGlassPanel(-1, PBlk, 10.0f * S, 1.0f);
                DrawPanelQuad(PBlk, 0.02f, 0.02f, 0.98f, 0.055f, C_Crimson, C_Gold);
                DrawTextEx(bOwnOutpostDown
                    ? (St.bCommanderMode ? TEXT("前哨站已被击毁  //  指挥手图传断联") : TEXT("前哨站已被击毁  //  操作手图传断联"))
                    : (St.bCommanderMode ? TEXT("己方遭飞镖命中  //  指挥手图传断联") : TEXT("己方遭飞镖命中  //  操作手图传断联")),
                    PBlk.Map(0.5f, 0.20f), 12, true, C_Crimson, 0);
                DrawTextEx(FString::Printf(TEXT("战术沙盘已离线 · 敌我车辆血量隐藏中 · 预计 %.1f 秒后恢复"), St.DartBlackoutRemainS),
                    PBlk.Map(0.5f, 0.58f), 9, false, C_IvorySoft, 0);
            }
        }

        if (PanelAlphaMul > 0.25f && !St.bCommanderMode)
        {
            // 1) Overheat FPV Video Feed Cut (§5.1.3) — matching Commander TV-snow + Rhine Lab card + offline map + masked HP
            const FColor C_AlertRed = Col8(245, 82, 72, 255);
            if (St.bFpvVideoCut && !St.bDartBlackoutActive)
            {
                const FPanel3DTransform PCut = { CX, CY - 12.0f * S, 520.0f * S, 86.0f * S, 0.0f, 0.0f, 0.0f, 1400.0f * S };
                DrawTiltedGlassPanel(-1, PCut, 10.0f * S, 1.0f);
                DrawPanelQuad(PCut, 0.02f, 0.02f, 0.98f, 0.055f, C_Crimson, C_Gold);
                DrawTextEx(TEXT("枪口热量超限  //  第一视角图传断联"), PCut.Map(0.5f, 0.20f), 12, true, C_Crimson, 0);
                DrawTextEx(St.bOverheatMatchLocked
                    ? TEXT("严重超热 (+100) · 本局永久锁定发射机构 · 战术沙盘已离线")
                    : FString::Printf(TEXT("战术沙盘已离线 · 敌我车辆血量隐藏中 · 冷却至 0 后恢复 (当前 %.0f%%)"), St.BarrelHeatPct * 100.0f),
                    PCut.Map(0.5f, 0.58f), 9, false, C_IvorySoft, 0);
            }

            // 2) Overpower 5s Chassis Cut (§5.1.4) or Overspeed Lock (Table 5-3)
            float AlertY = H - 54.0f * S - BChipH - 54.0f * S;
            if (St.ChassisPowerCutSeconds > 0.01f)
            {
                const FPanel3DTransform PPow = { CX + RigShiftX * 0.4f, AlertY, 390.0f * S, 26.0f * S, 0.0f, FMath::DegreesToRadians(-5.0f), 0.0f, 1400.0f * S };
                DrawTiltedGlassPanel(-1, PPow, 5.0f * S, 0.98f);
                DrawLineSeg(PPow.Map(0.0f, 0.0f), PPow.Map(0.0f, 1.0f), LinCol(245, 82, 72, 250), 3.0f * S);
                DrawTextEx(FString::Printf(TEXT("底盘已断电 // 超功率处罚  %.1fs"), St.ChassisPowerCutSeconds),
                    PPow.Map(0.5f, 0.24f), 9, true, C_AlertRed, 0);
                AlertY -= 30.0f * S;
            }
            if (St.bOverspeedMatchLocked || St.OverspeedLockSeconds > 0.01f)
            {
                const FPanel3DTransform PSpd = { CX + RigShiftX * 0.4f, AlertY, 390.0f * S, 26.0f * S, 0.0f, FMath::DegreesToRadians(-5.0f), 0.0f, 1400.0f * S };
                DrawTiltedGlassPanel(-1, PSpd, 5.0f * S, 0.98f);
                DrawLineSeg(PSpd.Map(0.0f, 0.0f), PSpd.Map(0.0f, 1.0f), LinCol(252, 128, 72, 250), 3.0f * S);
                DrawTextEx(St.bOverspeedMatchLocked
                    ? TEXT("超速处罚 // 本局锁定发射机构")
                    : FString::Printf(TEXT("超速处罚 // 发射机构锁定  %.1fs"), St.OverspeedLockSeconds),
                    PSpd.Map(0.5f, 0.24f), 9, true, C_Verm, 0);
                AlertY -= 30.0f * S;
            }
            if (St.bOwnAlive && (St.InvulnerableRemainSeconds > 0.01f || St.WeakRemainSeconds > 0.01f || St.bWeakUntilGainCard))
            {
                const FPanel3DTransform PInv = { CX + RigShiftX * 0.4f, AlertY, 390.0f * S, 24.0f * S, 0.0f, FMath::DegreesToRadians(-5.0f), 0.0f, 1400.0f * S };
                DrawTiltedGlassPanel(-1, PInv, 5.0f * S, 0.95f);
                FString StatusTag;
                if (St.InvulnerableRemainSeconds > 0.01f) StatusTag += FString::Printf(TEXT("临时无敌 %.1fs"), St.InvulnerableRemainSeconds);
                if (St.bWeakUntilGainCard || St.WeakRemainSeconds > 0.01f)
                {
                    if (!StatusTag.IsEmpty()) StatusTag += TEXT("  //  ");
                    StatusTag += St.bWeakUntilGainCard ? FString(TEXT("虚弱禁射（需读卡）"))
                        : FString::Printf(TEXT("虚弱禁射 %.1fs"), St.WeakRemainSeconds);
                }
                DrawTextEx(StatusTag, PInv.Map(0.5f, 0.24f), 8, true, C_GoldHi, 0);
            }

            // 3) Death & Dynamic Respawn / Instant Gold Buyback (§5.3.2)
            if (!St.bOwnAlive)
            {
                const FPanel3DTransform PRes = { CX, CY + 96.0f * S, 440.0f * S, 76.0f * S, 0.0f, FMath::DegreesToRadians(-4.0f), 0.0f, 1400.0f * S };
                DrawTiltedGlassPanel(-1, PRes, 8.0f * S, 0.98f);
                DrawLineSeg(PRes.Map(0.0f, 0.0f), PRes.Map(1.0f, 0.0f), LinCol(245, 82, 72, 245), 2.0f * S);
                DrawTextEx(FString::Printf(TEXT("机体已战亡  //  复活读条 %.1fs (恢复 10%% 血量)"), St.RespawnRemainSeconds),
                    PRes.Map(0.5f, 0.16f), 10, true, C_AlertRed, 0);
                DrawPanelQuad(PRes, 0.06f, 0.46f, 0.94f, 0.58f, Col8(244, 243, 235, 36), Col8(244, 243, 235, 36));
                if (St.RespawnProgress > 0.01f)
                {
                    DrawPanelQuad(PRes, 0.06f, 0.46f, 0.06f + 0.88f * St.RespawnProgress, 0.58f, C_Gold, C_GoldHi);
                }
                const bool bCanBuy = (St.RemainingGold >= St.BuybackGoldCost);
                DrawTextEx(FString::Printf(TEXT("按 [R] 立即买活 (消耗 %d 金币 -> 满血)   |   当前金币: %d"), St.BuybackGoldCost, St.RemainingGold),
                    PRes.Map(0.5f, 0.68f), 8, true, bCanBuy ? C_MintHi : C_Sage, 0);
            }
        }

        // =====================================================================
        // 06. BOTTOM BRAND STRIP & 1.6s OPTICAL BOOT SCAN CHOREOGRAPHY
        // =====================================================================
        const float FootY = H - 30.0f * S;
        DrawLineSeg(FVector2f(28 * S, FootY - 4 * S), FVector2f(W - 28 * S, FootY - 4 * S), LinCol(244, 243, 235, 88), 1.0f);
        DrawTextEx(TEXT("POWERED BY RHINE LAB"), FVector2f(36 * S, FootY), 9, true, Col8(252, 252, 248, 235));
        const FVector2f BarQ[4] = {
            FVector2f(206 * S, FootY + 4 * S), FVector2f(228 * S, FootY + 4 * S),
            FVector2f(228 * S, FootY + 9 * S), FVector2f(206 * S, FootY + 9 * S)
        };
        DrawSolidPoly(BarQ, 4, C_Ivory);
        if (FMath::Fmod(T, 1.0f) < 0.55f) DrawTextEx(TEXT("|"), FVector2f(235 * S, FootY - 1 * S), 10, true, C_GoldHi);

        DrawTextEx(FString::Printf(TEXT("帧率 %d  //  偏航 %+.1f°  //  俯仰 %+.1f°  //  [F11] 切换UI"),
            FMath::RoundToInt(Owner->FpsSmooth),
            FMath::RadiansToDegrees(St.GimbalYawRad),
            FMath::RadiansToDegrees(St.GimbalPitchRad)),
            FVector2f(W - 36 * S, FootY), 9, false, C_Sage, 1);

        if (Owner->bBootActive && BootT < 1.35f)
        {
            if (BootT < 0.80f)
            {
                const float ScanY = (BootT / 0.80f) * H;
                DrawLineSeg(FVector2f(0.0f, ScanY), FVector2f(W, ScanY), LinCol(240, 210, 168, 240), 2.5f);
                const FVector2f GlowQ[4] = {
                    FVector2f(0.0f, FMath::Max(0.0f, ScanY - 38 * S)), FVector2f(W, FMath::Max(0.0f, ScanY - 38 * S)),
                    FVector2f(W, ScanY), FVector2f(0.0f, ScanY)
                };
                const FColor GlowC[4] = { Col8(240, 210, 168, 0), Col8(240, 210, 168, 0), Col8(240, 210, 168, 52), Col8(240, 210, 168, 52) };
                DrawPoly(GlowQ, 4, GlowC);
            }
            const float CardA = BootT < 0.95f ? 1.0f : FMath::Clamp(1.0f - (BootT - 0.95f) / 0.40f, 0.0f, 1.0f);
            const FPanel3DTransform PBoot = { CX, CY, 440 * S, 44 * S, 0.0f, 0.0f, 0.0f, 1400.0f * S };
            DrawTiltedGlassPanel(9, PBoot, 6.0f * S, CardA);
            DrawTextEx(BootT < 0.78f ? TEXT("RHINE LAB // 光学 3D 战术界面初始化...") : TEXT("空间校准完成 // 战术链路已锁定"),
                FVector2f(CX, CY - 7 * S), 11, true, Col8(252, 252, 248, static_cast<uint8>(252 * CardA)), 0);
        }

        return LayerId + 3;
    }

private:
    FRhine3DHudController* Owner = nullptr;
    TArray<Rhine3DInternal::FPanel3DBounds>* BlurBounds = nullptr;
    mutable TArray<FSlateVertex> VertScratch;
    mutable TArray<SlateIndex> IdxScratch;
    mutable TArray<FVector2D> LineScratch;
    mutable FSlateBrush MinimapBrush;
};

// =============================================================================
// ROOT VIEWPORT WIDGET: GPU SBackgroundBlur + 3D CANVAS + COLLAPSIBLE TEST CONSOLE
// =============================================================================
class SRhine3DHudViewport : public SCompoundWidget
{
public:
    SLATE_BEGIN_ARGS(SRhine3DHudViewport) {}
    SLATE_END_ARGS()

    void Construct(const FArguments& InArgs, FRhine3DHudController* InOwner)
    {
        Owner = InOwner;
        BlurBounds.SetNum(Rhine3DInternal::NumBlurSlots);

        TSharedRef<SConstraintCanvas> BlurCanvas = SNew(SConstraintCanvas);
        BlurCanvas->SetVisibility(EVisibility::HitTestInvisible);

        BlurSlots.Reserve(Rhine3DInternal::NumBlurSlots);
        BlurWidgets.Reserve(Rhine3DInternal::NumBlurSlots);
        for (int32 I = 0; I < Rhine3DInternal::NumBlurSlots; ++I)
        {
            TSharedRef<SBackgroundBlur> Blur = SNew(SBackgroundBlur)
                .BlurStrength(14.0f)
                .BlurRadius(16)
                .bApplyAlphaToBlur(true)
                .Visibility(EVisibility::Collapsed);
            SConstraintCanvas::FSlot* SlotPtr = nullptr;
            BlurCanvas->AddSlot()
                .Anchors(FAnchors(0.0f, 0.0f, 0.0f, 0.0f))
                .Alignment(FVector2D(0.0f, 0.0f))
                .Offset(FMargin(0, 0, 0, 0))
                .Expose(SlotPtr)
                [ Blur ];
            BlurSlots.Add(SlotPtr);
            BlurWidgets.Add(Blur);
        }

        ChildSlot
        [
            SNew(SOverlay)
            + SOverlay::Slot() [ BlurCanvas ]
            + SOverlay::Slot() [ SNew(SRhine3DHudCanvasLayer, Owner, &BlurBounds) ]
        ];
    }

    void SyncBlurPanels()
    {
        // Deepened high-contrast smoked optical glass renders cleanly without 10x per-frame GPU SBackgroundBlur SceneColor copies.
        for (int32 I = 0; I < BlurWidgets.Num(); ++I)
        {
            if (BlurWidgets[I].IsValid())
            {
                BlurWidgets[I]->SetVisibility(EVisibility::Collapsed);
            }
        }
    }

private:
    FRhine3DHudController* Owner = nullptr;
    TArray<Rhine3DInternal::FPanel3DBounds> BlurBounds;
    TArray<SConstraintCanvas::FSlot*> BlurSlots;
    TArray<TSharedPtr<SBackgroundBlur>> BlurWidgets;
};

// =============================================================================
// FRhine3DHudController IMPLEMENTATION
// =============================================================================

FRhine3DHudController::FRhine3DHudController()
{
    EcgSamples.Init(0.0f, 96);
    PinPulses.Reserve(16);
}

FRhine3DHudController::~FRhine3DHudController()
{
    if (ViewportWidget.IsValid() && GEngine && GEngine->GameViewport)
        GEngine->GameViewport->RemoveViewportWidgetContent(ViewportWidget.ToSharedRef());
    ViewportWidget.Reset();
}

void FRhine3DHudController::LoadArenaHeightfieldOnce()
{
    if (bHeightfieldLoaded) return;
    bHeightfieldLoaded = true;
    const FString GridPath = FPaths::ConvertRelativePathToFull(
        FPaths::Combine(FPaths::ProjectDir(), TEXT("../../assets/ui/rhine_lab/rmuc2027_grid56x32.json")));
    FString JsonText;
    if (!FFileHelper::LoadFileToString(JsonText, *GridPath)) return;
    TSharedPtr<FJsonObject> Root;
    TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonText);
    if (!FJsonSerializer::Deserialize(Reader, Root) || !Root.IsValid()) return;
    const int32 NX = Root->GetIntegerField(TEXT("nx"));
    const int32 NY = Root->GetIntegerField(TEXT("ny"));
    const TArray<TSharedPtr<FJsonValue>>& HArr = Root->GetArrayField(TEXT("h"));
    const TArray<TSharedPtr<FJsonValue>>& TArr = Root->GetArrayField(TEXT("t"));
    ArenaCells.Reset();
    ArenaCells.Reserve(400);
    for (int32 Iy = 0; Iy < FMath::Min(NY, HArr.Num()); ++Iy)
    {
        const TArray<TSharedPtr<FJsonValue>>& HRow = HArr[Iy]->AsArray();
        const TArray<TSharedPtr<FJsonValue>>& TRow = TArr[Iy]->AsArray();
        for (int32 Ix = 0; Ix < FMath::Min(NX, HRow.Num()); ++Ix)
        {
            const float HVal = static_cast<float>(HRow[Ix]->AsNumber()) * 0.1f;
            if (HVal > 0.08f)
            {
                FRhine3DMapCell Cell;
                Cell.ArenaX = (float(Ix) / float(NX) - 0.5f) * 28.0f;
                Cell.ArenaY = (float(Iy) / float(NY) - 0.5f) * 16.0f;
                Cell.HeightM = HVal;
                Cell.CellType = static_cast<uint8>(TRow[Ix]->AsNumber());
                ArenaCells.Add(Cell);
            }
        }
    }
}

void FRhine3DHudController::EnsureMounted(UWorld* World)
{
    if (bMounted || !GEngine || !GEngine->GameViewport) return;
    LoadArenaHeightfieldOnce();
    ViewportWidget = SNew(SRhine3DHudViewport, this);
    GEngine->GameViewport->AddViewportWidgetContent(ViewportWidget.ToSharedRef(), 40);
    bMounted = true;
}

void FRhine3DHudController::SetEnabled(UWorld* World, bool bEnable)
{
    bEnabled = bEnable;
    if (bEnable)
    {
        EnsureMounted(World);
        if (ViewportWidget.IsValid()) ViewportWidget->SetVisibility(EVisibility::SelfHitTestInvisible);
    }
    else if (ViewportWidget.IsValid())
    {
        ViewportWidget->SetVisibility(EVisibility::Collapsed);
    }
}

void FRhine3DHudController::Destroy(UWorld* World)
{
    if (ViewportWidget.IsValid() && GEngine && GEngine->GameViewport)
        GEngine->GameViewport->RemoveViewportWidgetContent(ViewportWidget.ToSharedRef());
    ViewportWidget.Reset();
    bMounted = false;
    bEnabled = false;
}

void FRhine3DHudController::TriggerBootSequence() { BootProgress = 0.0f; bBootActive = true; }
void FRhine3DHudController::TriggerSimulatedHit()
{
    SimHitFlash = 1.0f;
    SimHitArmorId = static_cast<uint8>(FMath::RandRange(0, 3));
    ShakeX = FMath::FRandRange(-16.0f, 16.0f);
    ShakeY = FMath::FRandRange(-12.0f, 12.0f);
}
void FRhine3DHudController::ToggleSimulatedOverheat()     { bOverheatPreview = !bOverheatPreview; }
void FRhine3DHudController::ToggleAutoAimPreview()        { bAutoAimPreview = !bAutoAimPreview; }
void FRhine3DHudController::ToggleMinimap3D()             { bMinimap3D = !bMinimap3D; }
void FRhine3DHudController::ToggleTestConsoleExpanded()   { bConsoleExpanded = !bConsoleExpanded; }
void FRhine3DHudController::RequestSwitchUiMode()         { bSwitchUiRequested = true; }
void FRhine3DHudController::CycleSimulatedOutpostCapture()
{
    if (!Rhine3DInternal::IsOutpostPreviewEnabled()) return;
    SimOutpostMode = (SimOutpostMode + 1) % 3;
    if (SimOutpostMode == 1)
    {
        SimToastText = TEXT("BLUE #7 SENTRY CAPTURING RED OUTPOST (62%)");
        SimToastTimer = 2.6f; ToastWipeProgress = 0.0f;
    }
    else if (SimOutpostMode == 2)
    {
        SimToastText = TEXT("RED OUTPOST CAPTURED & REBUILT BY BLUE!");
        SimToastTimer = 3.2f; ToastWipeProgress = 0.0f;
    }
}
void FRhine3DHudController::TriggerSampleEventToast()
{
    bSimBuffBoost = !bSimBuffBoost;
    SimToastText = bSimBuffBoost ? TEXT("RED #7 SENTRY ACTIVATED ENERGY RUNE (+50%)") : TEXT("BLUE #7 SENTRY ELIMINATED RED #3 INFANTRY");
    SimToastTimer = 3.2f;
    ToastWipeProgress = 0.0f;
}
bool FRhine3DHudController::ConsumeUiSwitchRequest()
{
    const bool bRes = bSwitchUiRequested;
    bSwitchUiRequested = false;
    return bRes;
}

void FRhine3DHudController::UpdateFrame(UWorld* World, const FRhine3DHudState& InState, float DeltaSeconds)
{
    const float Dt = FMath::Clamp(DeltaSeconds, 0.001f, 0.05f);
    DisplayState = InState;
    if (!bEnabled) return;
    EnsureMounted(World);

    ElapsedSec += Dt;
    FpsSmooth += ((1.0f / Dt) - FpsSmooth) * 0.08f;

    if (APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr)
    {
        auto CheckEdge = [&](const FKey& Key, bool& bPrev) -> bool
        {
            const bool bNow = PC->IsInputKeyDown(Key);
            const bool bTrig = (bNow && !bPrev);
            bPrev = bNow;
            return bTrig;
        };
        // B (boot replay) and F10 (debug/test console) hotkeys are intentionally disabled.
        // X key is reserved for manual gyro faster (GyroFaster); do not trigger simulated hit on X.
        if (CheckEdge(EKeys::N, bPrevN)) ToggleSimulatedOverheat();
        if (CheckEdge(EKeys::M, bPrevM)) ToggleMinimap3D();
        if (CheckEdge(EKeys::O, bPrevO)) CycleSimulatedOutpostCapture();
        if (CheckEdge(EKeys::E, bPrevE)) TriggerSampleEventToast();
    }

    if (bBootActive)
    {
        BootProgress += Dt;
        if (BootProgress >= 1.65f) bBootActive = false;
    }

    if (InState.bCommanderMode)
    {
        ParX = 0.0f;
        ParY = 0.0f;
        ParXSpring.Reset();
        ParYSpring.Reset();
        Recoil = 0.0f;
        RecoilSpring.Reset();
        ShakeX = 0.0f;
        ShakeY = 0.0f;
        PrevGimbalYaw = InState.GimbalYawRad;
        PrevGimbalPitch = InState.GimbalPitchRad;
        PrevShotsFired = InState.TotalShotsFired;
    }
    else
    {
        const float GimYawVel = (InState.GimbalYawRad - PrevGimbalYaw) / Dt;
        const float GimPitchVel = (InState.GimbalPitchRad - PrevGimbalPitch) / Dt;
        PrevGimbalYaw = InState.GimbalYawRad;
        PrevGimbalPitch = InState.GimbalPitchRad;

        const float TargetParX = FMath::Clamp(FMath::Sin(InState.GimbalYawRad) * 0.55f + GimYawVel * 0.14f, -1.0f, 1.0f);
        const float TargetParY = FMath::Clamp(InState.GimbalPitchRad * 0.70f + GimPitchVel * 0.14f, -1.0f, 1.0f);
        ParX = UKismetMathLibrary::FloatSpringInterp(ParX, TargetParX, ParXSpring, 52.0f, 0.74f, Dt);
        ParY = UKismetMathLibrary::FloatSpringInterp(ParY, TargetParY, ParYSpring, 52.0f, 0.74f, Dt);

        if (InState.TotalShotsFired > PrevShotsFired)
        {
            RecoilSpring.Velocity += 9.5f;
            PrevShotsFired = InState.TotalShotsFired;
        }
        Recoil = FMath::Max(0.0f, UKismetMathLibrary::FloatSpringInterp(Recoil, 0.0f, RecoilSpring, 155.0f, 0.65f, Dt));

        if (InState.OwnHitFlash > 0.90f && FMath::Abs(ShakeX) < 1.0f)
        {
            ShakeX = FMath::FRandRange(-14.0f, 14.0f);
            ShakeY = FMath::FRandRange(-10.0f, 10.0f);
        }
        ShakeX *= FMath::Pow(0.0015f, Dt);
        ShakeY *= FMath::Pow(0.0015f, Dt);
    }

    const bool bLockedNow = InState.bAutoAimLocked || bAutoAimPreview;
    LockBlend += ((bLockedNow ? 1.0f : 0.0f) - LockBlend) * FMath::Min(1.0f, Dt * 10.0f);
    MapTiltRad = UKismetMathLibrary::FloatSpringInterp(MapTiltRad, bMinimap3D ? 0.56f : 0.001f, MapTiltSpring, 64.0f, 0.85f, Dt);
    SimHitFlash = FMath::Max(0.0f, SimHitFlash - Dt * 1.45f);

    const float OwnPct   = FMath::Clamp(float(InState.OwnHp) / float(FMath::Max(1, InState.OwnMaxHp)), 0.0f, 1.0f);
    const float RedPct   = FMath::Clamp(float(InState.RedBaseHp) / float(FMath::Max(1, InState.BaseMaxHp)), 0.0f, 1.0f);
    const float BluPct   = FMath::Clamp(float(InState.BlueBaseHp) / float(FMath::Max(1, InState.BaseMaxHp)), 0.0f, 1.0f);
    const float RedOpPct = FMath::Clamp(float(InState.RedOutpost.Hp) / float(FMath::Max(1, InState.RedOutpost.MaxHp)), 0.0f, 1.0f);
    const float BluOpPct = FMath::Clamp(float(InState.BlueOutpost.Hp) / float(FMath::Max(1, InState.BlueOutpost.MaxHp)), 0.0f, 1.0f);
    OwnHpGhostPct      = OwnPct   > OwnHpGhostPct      ? OwnPct   : FMath::FInterpTo(OwnHpGhostPct,      OwnPct,   Dt, 2.2f);
    RedBaseGhostPct    = RedPct   > RedBaseGhostPct    ? RedPct   : FMath::FInterpTo(RedBaseGhostPct,    RedPct,   Dt, 1.8f);
    BlueBaseGhostPct   = BluPct   > BlueBaseGhostPct   ? BluPct   : FMath::FInterpTo(BlueBaseGhostPct,   BluPct,   Dt, 1.8f);
    RedOutpostGhostPct = RedOpPct > RedOutpostGhostPct ? RedOpPct : FMath::FInterpTo(RedOutpostGhostPct, RedOpPct, Dt, 2.0f);
    BlueOutpostGhostPct= BluOpPct > BlueOutpostGhostPct? BluOpPct : FMath::FInterpTo(BlueOutpostGhostPct,BluOpPct, Dt, 2.0f);

    if (InState.MatchPhaseText != PrevPhaseText)
    {
        PrevPhaseText = InState.MatchPhaseText;
        PhaseSweepTimer = 0.75f;
    }
    PhaseSweepTimer = FMath::Max(0.0f, PhaseSweepTimer - Dt);

    if (SimToastTimer > 0.0f) SimToastTimer = FMath::Max(0.0f, SimToastTimer - Dt);
    const bool bAnyToast = (InState.BannerEventTimer > 0.0f && !InState.BannerEventText.IsEmpty()) || SimToastTimer > 0.0f;
    if (bAnyToast) ToastWipeProgress = FMath::Min(1.0f, ToastWipeProgress + Dt * 2.4f);
    else ToastWipeProgress = 0.0f;

    if (FMath::Abs(InState.GyroRadS) > 0.65f) ChassisYawRad += InState.GyroRadS * Dt;
    else ChassisYawRad = -InState.GimbalYawRad;

    RadarAngleRad = FMath::Fmod(RadarAngleRad + Dt * 1.45f, 2.0f * PI);
    if (PinPulses.Num() != InState.MapPins.Num()) PinPulses.Init(0.0f, InState.MapPins.Num());
    for (int32 I = 0; I < InState.MapPins.Num(); ++I)
    {
        const float UAng = FMath::Atan2(InState.MapPins[I].ArenaY / 8.0f, InState.MapPins[I].ArenaX / 14.0f);
        const float Diff = FMath::Fmod(FMath::Fmod(RadarAngleRad - UAng, 2.0f * PI) + 2.0f * PI, 2.0f * PI);
        if (Diff < 0.14f) PinPulses[I] = 1.0f;
        else PinPulses[I] = FMath::Max(0.0f, PinPulses[I] - Dt * 1.6f);
    }

    const float HitNow = FMath::Max(InState.OwnHitFlash, SimHitFlash);
    EcgPhase += Dt * (HitNow > 0.1f ? 14.0f : 6.5f);
    const float Beat = FMath::Fmod(EcgPhase, 2.0f * PI);
    float EVal = 0.0f;
    if (Beat < 0.25f) EVal = FMath::Sin(Beat / 0.25f * PI) * 0.22f;
    else if (Beat < 0.42f) EVal = -0.25f;
    else if (Beat < 0.58f) EVal = 0.92f;
    else if (Beat < 0.76f) EVal = -0.38f;
    else if (Beat < 1.15f) EVal = FMath::Sin((Beat - 0.76f) / 0.39f * PI) * 0.28f;
    if (HitNow > 0.1f) EVal += FMath::Sin(ElapsedSec * 58.0f) * 0.75f * HitNow;
    for (int32 I = 0; I < EcgSamples.Num() - 1; ++I) EcgSamples[I] = EcgSamples[I + 1];
    EcgSamples.Last() = EVal;

    if (ViewportWidget.IsValid()) ViewportWidget->SyncBlurPanels();
}
