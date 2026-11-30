# 开放式新车辆接入兼容契约与车-场解耦架构指南 (`ue-vehicle-runtime`)

> 本文档定义 **RM Simulator (RMSim)** 的开放式新车辆接入规范、车辆载具与比赛场地的解耦边界、最小参考模板，以及当前版本中已明确妥协或尚未完成的子系统及其预留扩展接口。

---

## 1. 车-场解耦架构总览

RMSim 将**地面机器人载具**、**场地地图包**、**物理求解器**与**外部 ROS 2 算法栈**沿清晰的数据契约解耦，`AVehicleRig`、`URosBridgeComponent`、`URosLidarComponent`、`URosImuComponent` 内部均**不硬编码特定车型（如 `aim_sentry`）或特定地图（如 `rmuc2027`）**：

```mermaid
flowchart LR
    subgraph VEH["车辆资产层（与场地完全解耦）"]
        V1["路径 A: vehicle.json + URDF\n(sentry_omni / training_diff)"]
        V2["路径 B: ue_mesh_rig.json\n+ drive-profile.json\n+ sensors/*.json"]
    end

    subgraph MAP["场地地图层（与车型完全解耦）"]
        M1["map.json（网格/出生点/边界）"]
        M2["field-zones.json（赛制区域坐标）"]
    end

    subgraph RT["UE 5.8 + MuJoCo 运行时边界"]
        RIG["AVehicleRig\n(LoadCanonical / LoadMeshRig)"]
        STAGE["FMapStage\n(SpawnGeometry / Spawns)"]
        COMP["tools/mujoco/compose_scene.py\n任意车辆 × 任意地图自动合成"]
        REF["ARMUCGameReferee\n(仅按 Slot/Team/Number 裁决)"]
        BR["URosBridgeComponent\n(独立端口 + 独立 robot_id/Domain)"]
    end

    V1 --> COMP
    V2 --> RIG
    M1 --> STAGE
    M1 --> COMP
    M2 --> REF
    RIG <--> BR
    RIG <--> REF
    BR <--> EXT["外部 ROS 2 算法栈\n(sentry_ws / 自定义节点)"]
```

### 核心解耦边界

| 模块 | 职责 | 源码入口 | 解耦约束 |
| :--- | :--- | :--- | :--- |
| **车辆载具运行时** | 加载分件模型、悬挂/舵轮或差速/全向动力学、云台与传感器挂点 | `unreal/RMSim/Source/RMSim/VehicleRig.h` | 不依赖 `rmuc2027` 地图结构与赛制逻辑；支持 `LoadCanonical` 与 `LoadMeshRig` |
| **场地舞台运行时** | 加载视觉/碰撞网格、出生点（`spawns`）与场地包围盒 | `unreal/RMSim/Source/RMSim/MapStage.h` | 不依赖具体车型，仅提供统一 ROS 右手米制出生点与地形碰撞 |
| **物理场景合成器** | 将任意 `vehicle.canonical.json` 与任意 `map.json` 动态组合为 MuJoCo 场景 | `tools/mujoco/compose_scene.py` | 零硬编码，通过命令行 `--vehicle` / `--map` / `--spawn` 任意正交组合 |
| **多车席位编排** | 解析 `match_roster.json`，按 `vehicle_id` / 可选 `mesh_rig_file` 与 `control` 生成对局车辆 | `ImportLabGameMode.cpp` (`ConfigureMatchSeats`) | 已移除 `aim_sentry` 字面量锁；任意满足 MuJoCo Mesh-Rig 契约的车辆均可进场 |
| **标准 ROS 2 桥** | 发布 `/clock`、`/tf`、点云、IMU、无损相机图、云台关节与只读裁判状态，接收速度/云台控制 | `RosBridgeComponent.cpp` / `ros2_ws/src/rmsim_bridge/` | 通过 `-RosPort`、`-RosRobotId`、`ROS_DOMAIN_ID` 实现多车严格隔离 |

---

## 2. 两类开放式接入路径与最小参考模板

RMSim **不以封闭的专有车辆格式阻拦外部机器人接入**。团队可根据开发阶段选择以下两条路径：

### 路径 A：轻量 URDF / 规范化车辆包（适合快速验证新底盘构型与自定义场地）

- 仓库内置两套开箱即用的异构参考车辆：
  - **全向轮 + 双轴云台参考车**：`assets/vehicles/sentry_omni/`（`control.type = "holonomic"`，4 轮 + 相机/IMU/雷达）
  - **差速底盘参考车**：`assets/vehicles/training_diff/`（`control.type = "differential_drive"`，2 轮 + 相机/IMU/雷达）
- 校验、导出与运行命令：
  ```powershell
  # 1. 离线校验与规范化导出（保留 SI 单位与 ROS 右手坐标）
  $env:PYTHONPATH = "src"
  python -m rm_vehicle_tools validate assets/vehicles/sentry_omni
  python -m rm_vehicle_tools export assets/vehicles/sentry_omni --output artifacts/vehicles/canonical/sentry_omni/vehicle.canonical.json

  # 2. 直接在任意地图（如 rmuc2027 或 flat_arena）上自动合成 MuJoCo 场景并启动
  .\tools\unreal\Start-Simulator.ps1 -Vehicle assets/vehicles/sentry_omni -Map assets/maps/rmuc2027/map.json -SpawnId default -PhysicsBackend mujoco
  ```

### 路径 B：高保真分件 Mesh-Rig + ROS 2 实战接入（适合 3v3 赛场对抗与同源算法验证）

- 参照 `assets/vehicles/aim_sentry/` 与最小参考模板目录 **`assets/vehicles/templates/minimal_open_vehicle/`**：
  - `vehicle.template.json`：声明底盘/云台运动学类型、传感器挂载 `parent_link` 与采样频率；
  - `drive-profile.template.json`：声明底盘速度/加速度/小陀螺/悬挂物理参数；
  - `match-roster.template.json`：展示如何在 3v3 编队中指定自定义 `vehicle_id`、可选每席位 `mesh_rig_file` 与 `control` 模式（`sentry_ws` 全自主 / `manual` 手操步兵 / `ai` 裁判内置 AI）。
- 两种典型地面车角色对接模式：
  1. **全自动哨兵模板（`control: "sentry_ws"`）**：
     - 独立绑定 TCP 端口（默认红方 `9451` / `ROS_DOMAIN_ID=71`，蓝方 `9452` / `ROS_DOMAIN_ID=72`）；
     - 启用 `-RosBridge -RosControl -RosAimControl -RosImu -RosLidar -GpuLidar`；
     - 外部算法栈（Point-LIO / Nav2 / 行为树 / `sp_vision_25`）通过标准 ROS 2 话题全权闭环控制，裁判系统仅输出官方允许的只读状态。
  2. **手操步兵模板（`control: "manual"`）**：
     - 键鼠直接控制底盘平移/小陀螺/云台瞄准，主视角与工业自瞄相机解耦（FPV 视角平滑跟随，视觉识别走独立 `ManualAimPort` 渲染通道，零真值泄露）；
     - 完整接入血量/热量/100W 功率缓冲/超电保护、补给区回血买弹（`F`）、远程回血（`H`）与地形跨越增益。

---

## 3. 标准 ROS 2 开放契约（零真值作弊原则）

任何外部算法节点只需遵循下述标准接口即可接入，默认坐标约定为 **ROS 右手坐标系（X 前、Y 左、Z 上，SI 单位 m / rad / kg / s）**：

| 方向 | 话题 / 接口 | 消息类型 | 约定说明 |
| :--- | :--- | :--- | :--- |
| 仿真 → 算法 | `/clock` | `rosgraph_msgs/Clock` | MuJoCo 权威物理时钟（外部节点须启用 `use_sim_time:=true`） |
| 仿真 → 算法 | `/tf` | `tf2_msgs/TFMessage` | `base_link` → `yaw_link` / `pitch_link` / 相机 optical frame / LiDAR / IMU |
| 仿真 → 算法 | `/<robot_id>/lidar/livox` | `livox_ros_driver2/CustomMsg` | GPU Compute BVH 生成的滚动扫描点云（保留 5 µs 节拍与 `offset_time`） |
| 仿真 → 算法 | `/<robot_id>/lidar/points` | `sensor_msgs/PointCloud2` | 标准点云兼容格式 |
| 仿真 → 算法 | `/<robot_id>/imu/data_raw` | `sensor_msgs/Imu` | 底盘/云台共装 IMU 带噪比力与角速度（200 Hz） |
| 仿真 → 算法 | `/<robot_id>/camera/image_raw` | `sensor_msgs/Image` | 真实渲染的无损 RGB8 图像（无真值标注、无透视作弊） |
| 仿真 → 算法 | `/<robot_id>/gimbal/joint_states` | `sensor_msgs/JointState` | 云台实时关节角反馈 |
| 仿真 → 算法 | `/referee/*` | 裁判状态 JSON / `dji_referee_protocol` | 严格遵守官方赛制边界（**不向哨兵泄露未公开的敌车精确真值坐标**） |
| 算法 → 仿真 | `/<robot_id>/cmd_vel` | `geometry_msgs/TwistStamped` | 底盘平面速度与角速度目标 |
| 算法 → 仿真 | `gimbal_scan_cmd` / `auto_aim_switch` | `pb_rm_interfaces/GimbalCmd` / `std_msgs/Int32` | 云台扫描/自瞄仲裁控制 |

> **零真值泄露红线**：比赛与训练模式下严禁将敌车真值位姿注入视觉识别或哨兵决策；雷达标记达标（`P ≥ 100`）仅在操作手/指挥手小地图解封敌车定位，不绕过官方规则向哨兵裁判协议直接下发敌车坐标。

---

## 4. 当前妥协项、未完成模块与预留扩展接口

为了在单机硬件算力下率先跑通完整的 **RMUC 2027 3v3 赛制体验**，以下子系统目前采用明确记录的工程妥协或处于待接入状态；所有模块均已保留清晰的代码边界与扩展挂钩，后续替换时无需重构地面车与场地核心：

| 子系统 | 当前状态（妥协 / 未完成说明） | 预留扩展位置与接口契约 |
| :--- | :--- | :--- |
| **雷达系统 (§5.7.4)** | **工程妥协（游戏化视线扫描）**：仓库缺少独立雷达站实体模型，且单机难以同时承载 6 车对抗 + 双哨兵算法 + 高算力多卡雷达视觉与雷达-车通信链；当前以红/蓝雷达高台物理多点射线遮挡 + 距离/速度/小陀螺衰减模拟扫描，完整落地 `P∈[0,150]`、15%/20% 易伤、2 次双倍易伤、3 级电磁干扰波与 3×3 解谜反制 | `unreal/RMSim/Source/RMSim/RMUCRadarRules.h` (`FRMUCRadarRules::StepTeamMark`) 与 `ARMUCGameReferee::GetRadarStandLocationCm`。<br>后续接入真实雷达站或外部 ROS 2 雷达节点时，只需将射线检测产生的 `ERMUCRadarSightQuality` 替换为外部坐标定位检测输入，复用全部赛制裁决 |
| **空中机器人与机库 (§§3.2.1 / 5.1.1)** | **工程妥协（程序化 3D 模型 + 内置 6-DOF 自主飞控）**：当前机库与 4 架全封闭护罩微型四旋翼以程序化网格精确对齐 CAD 机库平台（45° 边对边、角对角且全轮廓位于停机坪投影内），由内置自主巡飞/俯冲/低电返航换电状态机驱动（单次撞击触发成功率 ≤ 25%，200 伤害），未接入外部 ROS 2 飞控 | `unreal/RMSim/Source/RMSim/RMUCAerialRules.h` (`FRMUCAerialSystemRules`) 与 `RMUCAerialVisual.h/.cpp` (`FRMUCAerialVisualSystem`)。<br>预留 `/<team>_aerial_<1..4>/*` 与 `/<team>_hangar/*` ROS 2 接口边界；后续可替换 `BuildHangar` / `BuildDrone` 为导入 FBX 模型，并将 `GoalCm`/`VelMps` 接管给外部飞控 |
| **飞镖系统** | **当前与 `rmuc2027` 场地及裁判耦合**：闸门、托盘、弹簧弹道与 525 nm 绿灯 PN 制导目前挂接在 `ARMUCGameReferee` 与 `RMUCFieldVisuals` 上 | `RMUCDartGameplay.cpp` 已预留 `ApplyExternalDartCommand(bool bRed, Json)` 与 `GetDartTelemetryJson(bool bRed)` 外部控制/遥测接口，后续可拆为独立 `RMUCDartStationActor` 并暴露 ROS 2 飞镖站话题 |
| **自适应装甲 (§5.2)** | **明确暂缓（当前不做）**：按命中率 `η` 与散布中位数半径 `σ` 动态计算加固区面积及 `×0.5 / ×1.5` 判伤的规则经确认本阶段不实现 | 预留于 `ARMUCGameReferee` 装甲板判伤管线与 `RMUCFieldRules.h`，后续如需补齐可无侵入叠加倍率因子 |
| **重装机器人实体 (`rmuc2027-heavy-robot`)** | **未完成（待实车/机械臂模型就绪）**：尚未导入重装实车与能量单元抓取/6-DOF 科技核心装配机械动作 | 裁判侧底座已全部就绪并验收：`RMUCTechCoreRules.h`（1–4 级科技核心持续金币、等级上限 `5→7→10`、永久 25%/50% 防御）与 `RMUCEconomyRules.h`（42mm 本地/远程兑换账本与 42mm 伤害屏蔽规则），实车就绪后直接消费即可 |
| **跨电脑权威联机 (`authoritative-multiplayer`)** | **后置计划**：当前为单机多端口本地权威闭环，跨主机网络信封、身份鉴权与断线重连暂未实现 | 已在 `.codestable/roadmap/rm-simulator/rm-simulator-roadmap.md` §4.4 冻结信封契约（`match_id` / `epoch` / `tick` / `sim_time_ns` / `robot_instance_id` / `sequence`） |
| **传感器与物理实车标定 (`sensor-physics-calibration`) & Ubuntu 原生验收 (`native-sentry-profile`)** | **后置计划**：所有 `drive-profile.json` / 车辆模板均显式标记 `calibrated: false`；当前已完成 Windows 原生全栈验收，Ubuntu 原生同源构建回归后置 | 沿用现有 `tests/` 与 `docs/verification/` 证据结构，后续补齐实车对拍曲线与 Ubuntu 验收记录 |
