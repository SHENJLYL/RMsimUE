#include "vision_api.h"

#include <cmath>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

#include "buff_algo/detector/detector_common.hpp"
#include "buff_algo/locate/buff_pnp_solver.hpp"
#include "buff_algo/predictor/buff_predictor.hpp"
#include "buff_algo/selector/buff_selector.hpp"
#include "buff_algo/tracker/buff_tracker.hpp"

#ifdef _WIN32
#define RMSIM_RUNE_EXPORT extern "C" __declspec(dllexport)
#else
#define RMSIM_RUNE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace
{
constexpr int Width = 640;
constexpr int Height = 384;
constexpr int Rows = 5040;
constexpr int Columns = 26;

struct Vision
{
    Vision(const char* model, const char* tracker_config)
        : net(cv::dnn::readNetFromONNX(model)),
          settings(tracker_config, cv::FileStorage::READ),
          tracker(settings["buff_tracker"]), predictor(cv::FileNode{})
    {
    }

    cv::dnn::Net net;
    cv::FileStorage settings;
    buff_algo::BuffTracker tracker;
    buff_algo::BuffPredictor predictor;
    buff_algo::BuffSelector selector{0};
    buff_algo::BuffPnPSolver solver;
    double stamp = -1.;
    bool can_predict = false;
    RmsimRuneDiagnostics diagnostics{0, RmsimRuneLoss::Unavailable};
};

void copy_position(double* destination, const Eigen::Vector3f& position)
{
    for (int axis = 0; axis != 3; ++axis) destination[axis] = position[axis];
}

}

RMSIM_RUNE_EXPORT int32_t rmsim_rune_abi()
{
    return RmsimRuneAbiVersion;
}

RMSIM_RUNE_EXPORT void* rmsim_rune_create(const char* model, const char* tracker_config)
{
    try { return new Vision(model, tracker_config); }
    catch (...) { return nullptr; }
}

RMSIM_RUNE_EXPORT void rmsim_rune_destroy(void* handle)
{
    delete static_cast<Vision*>(handle);
}

RMSIM_RUNE_EXPORT void rmsim_rune_reset(void* handle)
{
    auto& vision = *static_cast<Vision*>(handle);
    vision.tracker.reset();
    vision.solver = {};
    vision.stamp = -1.;
    vision.can_predict = false;
    vision.diagnostics = {0, RmsimRuneLoss::Unavailable};
}

RMSIM_RUNE_EXPORT int rmsim_rune_observe(void* handle, const RmsimRuneFrame* frame, RmsimRuneObservation* out)
{
    auto& vision = *static_cast<Vision*>(handle);
    vision.can_predict = false;
    vision.diagnostics = {vision.tracker.rmsim_fit_inliers(), RmsimRuneLoss::InvalidFrame};
    *out = {};
    if (!frame->rgb || !std::isfinite(frame->stamp) || frame->stamp <= vision.stamp ||
        frame->width <= 0 || frame->height <= 0 || !std::isfinite(frame->focal_px) ||
        frame->focal_px <= 0. || (frame->mode != 1 && frame->mode != 2)) return 0;
    try
    {
        vision.diagnostics.loss = RmsimRuneLoss::InferenceError;
        vision.stamp = frame->stamp;
        vision.tracker.set_mode(static_cast<buff_algo::BuffMode>(frame->mode));
        cv::Mat rgb(frame->height, frame->width, CV_8UC3, const_cast<uint8_t*>(frame->rgb));
        buff_algo::LetterboxInfo letterbox;
        const cv::Size size(Width, Height);
        const auto image = buff_algo::letterbox_image(rgb, letterbox, size);
        vision.net.setInput(cv::dnn::blobFromImage(image, 1. / 255., size, {}, false));
        const auto scores = vision.net.forward();
        if (scores.dims != 3 || scores.size[0] != 1 || scores.size[1] != Rows || scores.size[2] != Columns)
            return 0;
        const auto detected = buff_algo::decode_detections(scores.ptr<float>(), Rows, Columns, letterbox, {.5f, .4f});
        std::vector<buff_algo::BuffDetection> candidates;
        for (const auto& item : detected) candidates.push_back(item.detection);
        out->detections = static_cast<int32_t>(candidates.size());

        const double focal = frame->focal_px;
        const cv::Mat intrinsic = (cv::Mat_<double>(3, 3) << focal, 0., (frame->width - 1) * .5,
            0., focal, (frame->height - 1) * .5, 0., 0., 1.);
        const cv::Mat distortion = cv::Mat::zeros(1, 5, CV_64F);
        vision.selector.set_camera_matrix(intrinsic, distortion);
        vision.solver.set_camera_matrix(intrinsic, distortion);
        vision.selector.update_color(frame->colour);
        std::vector<buff_algo::BuffDetection> selected;
        vision.selector.select_buffs(candidates, selected);
        vision.diagnostics.loss = candidates.empty() ? RmsimRuneLoss::NoDetection :
            (selected.empty() ? RmsimRuneLoss::NoEligibleTarget : RmsimRuneLoss::InvalidPose);
        auto poses = vision.solver.solve_pnp(selected);
        if (!poses.empty())
        {
            auto pose = poses.front();
            const auto* p = frame->camera_position;
            const auto* q = frame->camera_rotation_xyzw;
            const Eigen::Quaternionf rotation{float(q[3]), float(q[0]), float(q[1]), float(q[2])};
            const Eigen::Vector3f camera{float(p[0]), float(p[1]), float(p[2])};
            pose.translation = rotation * pose.translation + camera;
            pose.rotation = rotation * pose.rotation;

            // Monocular two-ray plane registration using the detector's target center and R-hub
            // keypoint (keypoints[8]) with the RMUC 0.70 m arm radius. This removes IPPE planar
            // tilt ambiguity and target-ring width mismatch without using any simulator truth.
            const auto& chosen = selected.front();
            for (const auto& item : detected)
            {
                if (item.detection.color == chosen.color &&
                    item.detection.label == chosen.label &&
                    (item.detection.t - chosen.t).squaredNorm() < 1e-4f &&
                    (item.detection.b - chosen.b).squaredNorm() < 1e-4f)
                {
                    const Eigen::Vector2f tc = 0.25f * (chosen.t + chosen.l + chosen.b + chosen.r);
                    const Eigen::Vector2f& kp8 = item.keypoints[8];
                    const float cx = static_cast<float>((frame->width - 1) * 0.5);
                    const float cy = static_cast<float>((frame->height - 1) * 0.5);
                    const float f = static_cast<float>(focal);
                    const Eigen::Vector3f u_blade(1.f, -(tc.x() - cx) / f, -(tc.y() - cy) / f);
                    const Eigen::Vector3f u_hub(1.f, -(kp8.x() - cx) / f, -(kp8.y() - cy) / f);
                    Eigen::Vector3f d_blade = rotation * u_blade;
                    Eigen::Vector3f d_hub = rotation * u_hub;
                    if (d_blade.x() > 0.25f && d_hub.x() > 0.25f)
                    {
                        d_blade /= d_blade.x();
                        d_hub /= d_hub.x();
                        const float sep = (d_blade - d_hub).norm();
                        if (sep > 0.04f)
                        {
                            const float dx = buff_algo::consts::BUFF_RADIUS / sep;
                            const float dx_pnp = pose.translation.x() - camera.x();
                            const bool consistent = dx_pnp <= 0.5f || (dx >= 0.45f * dx_pnp && dx <= 1.35f * dx_pnp);
                            if (std::isfinite(dx) && dx >= 1.0f && dx <= 12.0f && consistent)
                            {
                                const Eigen::Vector3f p_blade = camera + dx * d_blade;
                                const Eigen::Vector3f p_hub = camera + dx * d_hub;
                                const float roll = std::atan2(p_blade.z() - p_hub.z(), p_hub.y() - p_blade.y());
                                pose.translation = p_blade;
                                pose.rotation = Eigen::Quaternionf(
                                    Eigen::AngleAxisf(static_cast<float>(M_PI * 0.5) - roll, Eigen::Vector3f::UnitX()));
                            }
                        }
                    }
                    break;
                }
            }

            if (pose.translation.allFinite() && pose.rotation.coeffs().allFinite())
            {
                vision.tracker.push(buff_algo::Buff(pose));
                out->selected = 1;
                vision.diagnostics.loss = RmsimRuneLoss::None;
                copy_position(out->current, pose.translation);
            }
        }
        vision.tracker.update(frame->stamp);
        vision.diagnostics.fit_inliers = vision.tracker.rmsim_fit_inliers();
        out->tracking_status = static_cast<int32_t>(vision.tracker.status());
        vision.can_predict = out->selected != 0 || vision.tracker.status() == buff_algo::StatusType::TEMP_LOST;
        vision.predictor.set_state(vision.tracker.get_state(), frame->stamp, frame->stamp);
        return 1;
    }
    catch (...) { vision.diagnostics.loss = RmsimRuneLoss::InferenceError; return 0; }
}

RMSIM_RUNE_EXPORT void rmsim_rune_read_diagnostics(const void* handle, RmsimRuneDiagnostics* out)
{
    *out = static_cast<const Vision*>(handle)->diagnostics;
}

RMSIM_RUNE_EXPORT int rmsim_rune_predict(void* handle, double stamp, double result[3])
{
    auto& vision = *static_cast<Vision*>(handle);
    if (!vision.can_predict || stamp < vision.stamp || stamp - vision.stamp > 1.) return 0;
    const auto position = vision.predictor.predict_position(float(stamp - vision.stamp));
    if (!position.allFinite()) return 0;
    copy_position(result, position);
    return 1;
}
