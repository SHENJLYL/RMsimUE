#pragma once

#include <cstdint>

inline constexpr int32_t RmsimRuneAbiVersion = 3;

// RMSim camera replay ABI. All positions are in metres in the rune observation frame.
struct RmsimRuneFrame
{
    const uint8_t* rgb;
    int32_t width, height;
    int32_t mode, colour;
    double stamp, focal_px;
    double camera_position[3], camera_rotation_xyzw[4];
};

struct RmsimRuneObservation
{
    int32_t detections, selected, tracking_status;
    double current[3];
};

enum class RmsimRuneLoss : int32_t
{
    None, InvalidFrame, InferenceError, NoDetection, NoEligibleTarget, InvalidPose, Unavailable
};

struct RmsimRuneDiagnostics
{
    int32_t fit_inliers;
    RmsimRuneLoss loss;
};

using RmsimRuneCreate = void* (*)(const char* model, const char* tracker_config);
using RmsimRuneAbi = int32_t (*)();
using RmsimRuneDestroy = void (*)(void*);
using RmsimRuneReset = void (*)(void*);
using RmsimRuneObserve = int (*)(void*, const RmsimRuneFrame*, RmsimRuneObservation*);
using RmsimRunePredict = int (*)(void*, double stamp, double result[3]);
using RmsimRuneReadDiagnostics = void (*)(const void*, RmsimRuneDiagnostics*);
