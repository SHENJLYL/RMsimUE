# Minimal Open Vehicle Reference Template

本目录是 **RM Simulator (`ue-vehicle-runtime`)** 的最小新车辆接入参考模板。复制本目录到 `assets/vehicles/<your_vehicle_id>/` 并按需修改即可接入仿真器，无需修改 UE5 C++ 源码。

完整架构边界、ROS 2 开放契约以及当前妥协项/预留接口说明见：[open-vehicle-integration.md](../../../../docs/guides/open-vehicle-integration.md)。

## 文件清单

1. `vehicle.template.json`：轻量 URDF / 规范化车辆包最小声明（底盘类型、关节名、相机/IMU/LiDAR 挂载点）。
2. `drive-profile.template.json`：底盘运动学与悬挂物理配置模板（SI 单位，显式标注 `calibrated: false`）。
3. `match-roster.template.json`：3v3 对抗编队模板，演示如何在 `match_roster.json` 中使用自定义 `vehicle_id` 与可选 `mesh_rig_file` 接入任意满足 MuJoCo Mesh-Rig 契约的新车型。

## 快速上手

- **快速验证新底盘（URDF 路径）**：可先直接参照 `assets/vehicles/sentry_omni/` 或 `assets/vehicles/training_diff/`，通过 `python -m rm_vehicle_tools validate <pkg>` 检查后，用 `Start-Simulator.ps1 -Vehicle <pkg> -Map assets/maps/rmuc2027/map.json` 自动合成 MuJoCo 场景运行。
- **高保真分件接入（Mesh-Rig 路径）**：参照 `assets/vehicles/aim_sentry/ue_mesh_rig.json`、`drive-profile.json`、`sensors/*.json` 准备分件网格与 MuJoCo 模型，并在 `match_roster.json` 中指定 `vehicle_id`（及可选 `mesh_rig_file`）。
