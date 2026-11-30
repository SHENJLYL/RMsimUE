#pragma once

#include "CoreMinimal.h"

// RMUC 2027 XD-1 Guided Glide Dart: 400 Hz Aerodynamic Ballistics,
// Variable Spring-Compression Speed Model, Rudder Servo Dynamics &
// Onboard 525 nm Green-Light Camera Proportional-Navigation Terminal Guidance.

struct FRMUCDartBallisticParams
{
    double MassKg = 0.285;
    double AirDensityKgM3 = 1.225;
    double DragAreaM2 = 0.00145;          // Cd * A (m^2)
    double GlideLiftCoeff = 0.00055;      // Gentle delta-wing vertical lift coeff (Cl * A)
    double GravityCmS2 = 981.0;
    double SubstepSeconds = 0.0025;       // 400 Hz fixed integration substep

    // Fixed-elevation (31.983 deg) variable spring-compression -> launch speed map (Hooke's law: v0 ~ pull)
    double MinPullFraction = 0.35;
    double MaxPullFraction = 1.00;
    double MinLaunchSpeedMps = 10.5;
    double MaxLaunchSpeedMps = 19.5;

    // Purely random small launch spread (indoor arena: precision dual-spring linear rail repeatability)
    double SpeedJitterStdMps = 0.08;
    double YawSpreadStdDeg = 0.42;
    double PitchSpreadStdDeg = 0.16;

    // Rudder & elevon servo + aerodynamic control-surface dynamics
    double RudderMaxDeg = 26.0;
    double ElevonMaxDeg = 20.0;
    double RudderServoTauS = 0.022;       // 22 ms fast digital micro-servo
    double RudderLateralAccelGain = 0.055;// Crisp lateral steering authority for moving targets
    double RudderPitchTrimGain = 0.044;   // Strong vertical elevon trim authority
    double RudderRollCoupling = -1.25;    // Visual aerodynamic bank angle per deg rudder

    // Onboard forward-looking 525 nm green-light camera terminal guidance
    double CameraFovHalfDeg = 42.0;
    double CameraMaxRangeCm = 2600.0;     // 26 m lock-on range (covers full arena Base)
    double CameraUpdateHz = 40.0;         // 40 Hz guidance loop
    double GuidanceNavGain = 4.2;         // Proportional Navigation gain N'
    double GuidanceLeadTimeS = 0.34;      // Look-ahead intercept lead
    double CameraBearingNoiseDeg = 0.14;  // Optical centroid jitter
    double GuidanceArmDelayS = 0.22;      // Arm terminal guidance after clearing rail/gate
};

struct FRMUCDartFlightState
{
    FVector PositionCm = FVector::ZeroVector;
    FVector VelocityCmS = FVector::ZeroVector;
    double FlightTimeS = 0.0;
    double NextGuidanceTickS = 0.0;
    double RudderAngleDeg = 0.0;
    double RudderCmdDeg = 0.0;
    double ElevonAngleDeg = 0.0;
    double ElevonCmdDeg = 0.0;
    double BankAngleDeg = 0.0;
    bool bGuidanceLocked = false;
    bool bExternalRudderActive = false;
    double LastBearingErrorDeg = 0.0;
    double LastTargetRangeCm = 0.0;
    double PrevLosYawRad = 0.0;
    double PrevLosPitchRad = 0.0;
    double FilteredLosRateYawRadS = 0.0;
    double FilteredLosRatePitchRadS = 0.0;
    double LastVisionStampS = -1.0;
    bool bHasPrevLos = false;
};

struct FRMUCDartVisionMeasurement
{
    bool bValid = false;          // True when real rendered 525nm camera pixels were processed
    bool bDetected = false;       // True when a 525nm green beacon blob was detected in frame
    double LosYawRad = 0.0;       // World-frame horizontal bearing of detected optical ray
    double LosPitchRad = 0.0;     // World-frame vertical elevation of detected optical ray
    double Confidence = 0.0;      // [0, 1] optical detection confidence
    double TimestampS = 0.0;      // Flight time when this camera frame was captured
};

namespace RMUCDartBallistics
{
    inline double PullToLaunchSpeedMps(double PullFraction, const FRMUCDartBallisticParams& P)
    {
        const double Clamped = FMath::Clamp(PullFraction, P.MinPullFraction, P.MaxPullFraction);
        const double Span = FMath::Max(0.05, P.MaxPullFraction - P.MinPullFraction);
        const double Alpha = (Clamped - P.MinPullFraction) / Span;
        return FMath::Lerp(P.MinLaunchSpeedMps, P.MaxLaunchSpeedMps, Alpha);
    }

    inline double RandGaussian()
    {
        // Box-Muller normal sample clamped to +-2.6 sigma for realistic physical spread
        const double U1 = FMath::Max(1.e-6, double(FMath::FRand()));
        const double U2 = double(FMath::FRand());
        const double Z = FMath::Sqrt(-2.0 * FMath::Loge(U1)) * FMath::Cos(2.0 * PI * U2);
        return FMath::Clamp(Z, -2.6, 2.6);
    }

    inline FVector ComputeAeroAccelerationCmS2(
        const FVector& VelCmS, double RudderDeg, double ElevonDeg, const FRMUCDartBallisticParams& P)
    {
        const double SpeedCmS = VelCmS.Size();
        if (SpeedCmS < 1.0)
        {
            return FVector(0., 0., -P.GravityCmS2);
        }
        const double SpeedMps = SpeedCmS * 0.01;
        const FVector VelDir = VelCmS / SpeedCmS;

        // Quadratic aerodynamic drag: a_d = -(0.5 * rho * CdA / m) * v^2 * v_hat
        const double DragDecelMps2 = (0.5 * P.AirDensityKgM3 * P.DragAreaM2 / FMath::Max(0.05, P.MassKg)) * SpeedMps * SpeedMps;
        FVector AccelCmS2 = -VelDir * (DragDecelMps2 * 100.0);

        // Gentle delta-wing vertical glide lift perpendicular to velocity
        const FVector HorizontalRight = FVector::CrossProduct(FVector::UpVector, VelDir).GetSafeNormal();
        const FVector WingUp = HorizontalRight.IsNearlyZero()
            ? FVector::UpVector
            : FVector::CrossProduct(VelDir, HorizontalRight).GetSafeNormal();
        const double LiftAccelMps2 = (0.5 * P.AirDensityKgM3 * P.GlideLiftCoeff / FMath::Max(0.05, P.MassKg)) * SpeedMps * SpeedMps;
        AccelCmS2 += WingUp * (LiftAccelMps2 * 100.0);

        // Lateral rudder aerodynamic steering force: F_rud = q * S_rud * CL_delta * delta
        if (!HorizontalRight.IsNearlyZero())
        {
            const double RudderRad = FMath::DegreesToRadians(RudderDeg);
            const double LatAccelMps2 = P.RudderLateralAccelGain * SpeedMps * SpeedMps * RudderRad;
            AccelCmS2 += HorizontalRight * (LatAccelMps2 * 100.0);
        }

        // Gentle vertical elevon pitch trim authority
        if (FMath::Abs(ElevonDeg) > 1.e-4)
        {
            const double ElevonRad = FMath::DegreesToRadians(ElevonDeg);
            const double PitchAccelMps2 = P.RudderPitchTrimGain * SpeedMps * SpeedMps * ElevonRad;
            AccelCmS2 += WingUp * (PitchAccelMps2 * 100.0);
        }

        AccelCmS2.Z -= P.GravityCmS2;
        return AccelCmS2;
    }

    // Fast deterministic unguided ballistic range test for a candidate launch speed at fixed elevation.
    // Returns horizontal distance reached when descending through TargetZCm (or max range if never reaches TargetZCm).
    inline double SimulateUnguidedHorizontalRangeCm(
        double StartZCm, double TargetZCm, double LaunchSpeedMps, double ElevationDeg,
        const FRMUCDartBallisticParams& P, double* OutFlightTimeS = nullptr)
    {
        const double ElevRad = FMath::DegreesToRadians(ElevationDeg);
        FVector Pos(0., 0., StartZCm);
        FVector Vel(LaunchSpeedMps * 100.0 * FMath::Cos(ElevRad), 0., LaunchSpeedMps * 100.0 * FMath::Sin(ElevRad));
        const double Dt = 0.005; // 200 Hz fast solver step
        double T = 0.0;
        FVector PrevPos = Pos;
        for (int32 Step = 0; Step < 900; ++Step)
        {
            PrevPos = Pos;
            const FVector A1 = ComputeAeroAccelerationCmS2(Vel, 0.0, 0.0, P);
            const FVector VelMid = Vel + A1 * (0.5 * Dt);
            const FVector A2 = ComputeAeroAccelerationCmS2(VelMid, 0.0, 0.0, P);
            Pos += VelMid * Dt;
            Vel += A2 * Dt;
            T += Dt;
            if (Vel.Z < 0.0 && Pos.Z <= TargetZCm)
            {
                const double Denom = PrevPos.Z - Pos.Z;
                const double Alpha = Denom > 1.e-5 ? FMath::Clamp((PrevPos.Z - TargetZCm) / Denom, 0.0, 1.0) : 1.0;
                if (OutFlightTimeS) *OutFlightTimeS = T - Dt * (1.0 - Alpha);
                return FMath::Lerp(PrevPos.X, Pos.X, Alpha);
            }
            if (Pos.Z < -100.0) break;
        }
        if (OutFlightTimeS) *OutFlightTimeS = T;
        return Pos.X;
    }

    // Solve horizontal Yaw + spring compression PullFraction [MinPull, MaxPull] for fixed rail elevation.
    inline bool SolveLaunchForTarget(
        const FVector& ExitWorldCm,
        const FVector& TargetWorldCm,
        double FixedElevationDeg,
        const FRMUCDartBallisticParams& P,
        double& OutWorldYawDeg,
        double& OutPullFraction,
        double& OutLaunchSpeedMps,
        double* OutExpectedFlightSeconds = nullptr)
    {
        const FVector Delta = TargetWorldCm - ExitWorldCm;
        const double HorizDistCm = FVector2D(Delta.X, Delta.Y).Size();
        if (HorizDistCm < 50.0) return false;

        OutWorldYawDeg = FMath::RadiansToDegrees(FMath::Atan2(Delta.Y, Delta.X));

        // Binary search PullFraction in [MinPullFraction, MaxPullFraction] to match HorizDistCm
        double Lo = P.MinPullFraction;
        double Hi = P.MaxPullFraction;
        double BestPull = Hi;
        double BestFlightS = 2.0;
        for (int32 Iter = 0; Iter < 14; ++Iter)
        {
            const double Mid = 0.5 * (Lo + Hi);
            const double Speed = PullToLaunchSpeedMps(Mid, P);
            double FlightS = 2.0;
            const double RangeCm = SimulateUnguidedHorizontalRangeCm(ExitWorldCm.Z, TargetWorldCm.Z, Speed, FixedElevationDeg, P, &FlightS);
            BestPull = Mid;
            BestFlightS = FlightS;
            if (RangeCm < HorizDistCm) Lo = Mid;
            else Hi = Mid;
        }
        OutPullFraction = FMath::Clamp(BestPull, P.MinPullFraction, P.MaxPullFraction);
        OutLaunchSpeedMps = PullToLaunchSpeedMps(OutPullFraction, P);
        if (OutExpectedFlightSeconds) *OutExpectedFlightSeconds = BestFlightS;
        return true;
    }

    // Advance dart flight by one 400 Hz substep with onboard camera guidance & rudder servo dynamics.
    inline void StepBallisticSubstep(
        FRMUCDartFlightState& State,
        double Dt,
        const FRMUCDartBallisticParams& P,
        const FVector& TargetWorldCm,
        bool bEnableOnboardGuidance,
        TOptional<double> ExternalRudderDeg = TOptional<double>())
    {
        State.FlightTimeS += Dt;

        // 1. Update guidance command (external ROS/Commander rudder command OR onboard 30 Hz green-light PN seeker)
        if (ExternalRudderDeg.IsSet())
        {
            State.bExternalRudderActive = true;
            State.bGuidanceLocked = true;
            State.RudderCmdDeg = FMath::Clamp(*ExternalRudderDeg, -P.RudderMaxDeg, P.RudderMaxDeg);
            State.ElevonCmdDeg = 0.0;
        }
        else
        {
            State.bExternalRudderActive = false;
            if (bEnableOnboardGuidance && State.FlightTimeS >= P.GuidanceArmDelayS &&
                State.FlightTimeS >= State.NextGuidanceTickS)
            {
                State.NextGuidanceTickS = State.FlightTimeS + (1.0 / FMath::Max(1.0, P.CameraUpdateHz));
                const FVector ToTarget = TargetWorldCm - State.PositionCm;
                const double RangeCm = ToTarget.Size();
                State.LastTargetRangeCm = RangeCm;
                const FVector VelDir = State.VelocityCmS.GetSafeNormal();
                if (RangeCm > 15.0 && RangeCm <= P.CameraMaxRangeCm && !VelDir.IsNearlyZero())
                {
                    const FVector LosDir = ToTarget / RangeCm;
                    const double CosAngle = FMath::Clamp(FVector::DotProduct(VelDir, LosDir), -1.0, 1.0);
                    const double OffBoresightDeg = FMath::RadiansToDegrees(FMath::Acos(CosAngle));
                    if (OffBoresightDeg <= P.CameraFovHalfDeg)
                    {
                        State.bGuidanceLocked = true;
                        // Horizontal bearing error & line-of-sight angular rate (Proportional Navigation)
                        const double VelYawRad = FMath::Atan2(State.VelocityCmS.Y, State.VelocityCmS.X);
                        const double LosYawRad = FMath::Atan2(ToTarget.Y, ToTarget.X);
                        const double NoiseRad = FMath::DegreesToRadians(RandGaussian() * P.CameraBearingNoiseDeg);
                        const double BearingErrRad = FMath::UnwindRadians(LosYawRad - VelYawRad) + NoiseRad;
                        State.LastBearingErrorDeg = FMath::RadiansToDegrees(BearingErrRad);

                        double LosRateRadS = 0.0;
                        const double CamDt = 1.0 / FMath::Max(1.0, P.CameraUpdateHz);
                        if (State.bHasPrevLos)
                        {
                            LosRateRadS = FMath::UnwindRadians(LosYawRad - State.PrevLosYawRad) / CamDt;
                        }
                        State.PrevLosYawRad = LosYawRad;
                        State.bHasPrevLos = true;

                        // Combined 3D PN + bearing pursuit law -> lateral rudder deflection command
                        const double DesiredCmdDeg =
                            FMath::RadiansToDegrees(P.GuidanceNavGain * LosRateRadS * P.GuidanceLeadTimeS) +
                            FMath::RadiansToDegrees(BearingErrRad) * 3.1;
                        State.RudderCmdDeg = FMath::Clamp(DesiredCmdDeg, -P.RudderMaxDeg, P.RudderMaxDeg);

                        // Active vertical elevon trim (armed after apex/0.30s so longitudinal & vertical spread is corrected)
                        if (State.FlightTimeS >= 0.30 && RangeCm < 2200.0)
                        {
                            const double HorizSpeed = FMath::Max(100.0, FVector2D(State.VelocityCmS.X, State.VelocityCmS.Y).Size());
                            const double HorizRange = FVector2D(ToTarget.X, ToTarget.Y).Size();
                            const double Tgo = FMath::Clamp(HorizRange / HorizSpeed, 0.05, 1.8);
                            // Predicted vertical height at target arrival under gravity
                            const double PredZ = State.PositionCm.Z + State.VelocityCmS.Z * Tgo - 0.5 * P.GravityCmS2 * Tgo * Tgo;
                            const double ZErrCm = TargetWorldCm.Z - PredZ;
                            const double DesiredElevon = (ZErrCm / FMath::Max(60.0, HorizRange)) * 180.0;
                            State.ElevonCmdDeg = FMath::Clamp(DesiredElevon, -P.ElevonMaxDeg, P.ElevonMaxDeg);
                        }
                        else
                        {
                            State.ElevonCmdDeg = 0.0;
                        }
                    }
                    else
                    {
                        State.bGuidanceLocked = false;
                        State.RudderCmdDeg = 0.0;
                        State.ElevonCmdDeg = 0.0;
                        State.bHasPrevLos = false;
                    }
                }
                else
                {
                    State.bGuidanceLocked = false;
                    State.RudderCmdDeg = 0.0;
                    State.ElevonCmdDeg = 0.0;
                }
            }
        }

        // 2. First-order rudder & elevon servo dynamics
        const double ServoAlpha = 1.0 - FMath::Exp(-Dt / FMath::Max(0.005, P.RudderServoTauS));
        State.RudderAngleDeg = FMath::Clamp(
            FMath::Lerp(State.RudderAngleDeg, State.RudderCmdDeg, ServoAlpha),
            -P.RudderMaxDeg, P.RudderMaxDeg);
        State.ElevonAngleDeg = FMath::Clamp(
            FMath::Lerp(State.ElevonAngleDeg, State.ElevonCmdDeg, ServoAlpha),
            -P.ElevonMaxDeg, P.ElevonMaxDeg);
        const double TargetBankDeg = FMath::Clamp(State.RudderAngleDeg * P.RudderRollCoupling, -28.0, 28.0);
        State.BankAngleDeg = FMath::Lerp(State.BankAngleDeg, TargetBankDeg, FMath::Clamp(Dt * 12.0, 0.0, 1.0));

        // 3. RK2 midpoint aerodynamic integration
        const FVector A1 = ComputeAeroAccelerationCmS2(State.VelocityCmS, State.RudderAngleDeg, State.ElevonAngleDeg, P);
        const FVector VelMid = State.VelocityCmS + A1 * (0.5 * Dt);
        const FVector A2 = ComputeAeroAccelerationCmS2(VelMid, State.RudderAngleDeg, State.ElevonAngleDeg, P);
        State.PositionCm += VelMid * Dt;
        State.VelocityCmS += A2 * Dt;
    }

    // Pure vision-driven 400 Hz aerodynamic substep (ZERO ground-truth target position used!).
    // Steering commands are derived exclusively from the onboard 525 nm camera's optical line-of-sight angles.
    inline void StepBallisticSubstepVision(
        FRMUCDartFlightState& State,
        double Dt,
        const FRMUCDartBallisticParams& P,
        const FRMUCDartVisionMeasurement& Vision,
        bool bEnableOnboardGuidance,
        TOptional<double> ExternalRudderDeg = TOptional<double>())
    {
        State.FlightTimeS += Dt;

        if (ExternalRudderDeg.IsSet())
        {
            State.bExternalRudderActive = true;
            State.bGuidanceLocked = true;
            State.RudderCmdDeg = FMath::Clamp(*ExternalRudderDeg, -P.RudderMaxDeg, P.RudderMaxDeg);
            State.ElevonCmdDeg = 0.0;
        }
        else
        {
            State.bExternalRudderActive = false;
            if (bEnableOnboardGuidance && State.FlightTimeS >= P.GuidanceArmDelayS && Vision.bValid)
            {
                if (Vision.bDetected)
                {
                    State.bGuidanceLocked = true;
                    const FVector Vel = State.VelocityCmS;
                    const double HorizSpeed = FMath::Max(1.0, FVector2D(Vel.X, Vel.Y).Size());
                    const double VelYawRad = FMath::Atan2(Vel.Y, Vel.X);
                    const double BearingErrRad = FMath::UnwindRadians(Vision.LosYawRad - VelYawRad);
                    State.LastBearingErrorDeg = FMath::RadiansToDegrees(BearingErrRad);

                    // Only differentiate LOS angles when a fresh vision frame arrives so finite-diff rate is clean.
                    const bool bFreshFrame = (Vision.TimestampS > State.LastVisionStampS + 1.e-5);
                    if (bFreshFrame)
                    {
                        const double FrameDt = (State.bHasPrevLos && State.LastVisionStampS >= 0.0)
                            ? FMath::Clamp(Vision.TimestampS - State.LastVisionStampS, 0.015, 0.15)
                            : (1.0 / FMath::Max(1.0, P.CameraUpdateHz));
                        double LosRateYawRadS = 0.0;
                        double LosRatePitchRadS = 0.0;
                        if (State.bHasPrevLos)
                        {
                            LosRateYawRadS = FMath::Clamp(
                                FMath::UnwindRadians(Vision.LosYawRad - State.PrevLosYawRad) / FrameDt,
                                -1.8, 1.8);
                            LosRatePitchRadS = FMath::Clamp(
                                (Vision.LosPitchRad - State.PrevLosPitchRad) / FrameDt,
                                -1.5, 1.5);
                            State.FilteredLosRateYawRadS = FMath::Lerp(
                                State.FilteredLosRateYawRadS, LosRateYawRadS, 0.40);
                            State.FilteredLosRatePitchRadS = FMath::Lerp(
                                State.FilteredLosRatePitchRadS, LosRatePitchRadS, 0.35);
                        }
                        else
                        {
                            State.FilteredLosRateYawRadS = 0.0;
                            State.FilteredLosRatePitchRadS = 0.0;
                        }
                        State.PrevLosYawRad = Vision.LosYawRad;
                        State.PrevLosPitchRad = Vision.LosPitchRad;
                        State.LastVisionStampS = Vision.TimestampS;
                        State.bHasPrevLos = true;

                        // Horizontal proportional navigation + bearing pursuit from pure optical yaw ray.
                        // Real RMUC XD-1 guided glide darts actuate a vertical rudder only (no active elevator):
                        // longitudinal range/height is set by the launcher laser rangefinder + spring compression,
                        // while 30 Hz onboard 525 nm vision PN eliminates yaw spread and tracks moving targets.
                        const double BearingDeg = FMath::RadiansToDegrees(BearingErrRad);
                        const double DesiredRudderDeg =
                            FMath::RadiansToDegrees(P.GuidanceNavGain * State.FilteredLosRateYawRadS * P.GuidanceLeadTimeS) +
                            BearingDeg * 2.8;
                        State.RudderCmdDeg = FMath::Clamp(DesiredRudderDeg, -P.RudderMaxDeg, P.RudderMaxDeg);
                        State.ElevonCmdDeg = 0.0;
                    }
                }
                else
                {
                    State.bGuidanceLocked = false;
                    State.RudderCmdDeg = 0.0;
                    State.ElevonCmdDeg = 0.0;
                    State.bHasPrevLos = false;
                    State.FilteredLosRateYawRadS = 0.0;
                    State.FilteredLosRatePitchRadS = 0.0;
                }
            }
            else if (!bEnableOnboardGuidance || State.FlightTimeS < P.GuidanceArmDelayS)
            {
                State.bGuidanceLocked = false;
                State.RudderCmdDeg = 0.0;
                State.ElevonCmdDeg = 0.0;
            }
        }

        // First-order rudder & elevon servo dynamics
        const double ServoAlpha = 1.0 - FMath::Exp(-Dt / FMath::Max(0.005, P.RudderServoTauS));
        State.RudderAngleDeg = FMath::Clamp(
            FMath::Lerp(State.RudderAngleDeg, State.RudderCmdDeg, ServoAlpha),
            -P.RudderMaxDeg, P.RudderMaxDeg);
        State.ElevonAngleDeg = FMath::Clamp(
            FMath::Lerp(State.ElevonAngleDeg, State.ElevonCmdDeg, ServoAlpha),
            -P.ElevonMaxDeg, P.ElevonMaxDeg);
        const double TargetBankDeg = FMath::Clamp(State.RudderAngleDeg * P.RudderRollCoupling, -28.0, 28.0);
        State.BankAngleDeg = FMath::Lerp(State.BankAngleDeg, TargetBankDeg, FMath::Clamp(Dt * 12.0, 0.0, 1.0));

        // RK2 midpoint aerodynamic integration
        const FVector A1 = ComputeAeroAccelerationCmS2(State.VelocityCmS, State.RudderAngleDeg, State.ElevonAngleDeg, P);
        const FVector VelMid = State.VelocityCmS + A1 * (0.5 * Dt);
        const FVector A2 = ComputeAeroAccelerationCmS2(VelMid, State.RudderAngleDeg, State.ElevonAngleDeg, P);
        State.PositionCm += VelMid * Dt;
        State.VelocityCmS += A2 * Dt;
    }
}
