# RM Simulator (RMSim) — RMUC 2027 高保真 3v3 机甲对抗仿真器

> **UE 5.8 + MuJoCo 4.0.1 + 原生 ROS 2 Humble** · 面向 RoboMaster 机甲大师赛的 **Sim2Real 零作弊** 全栈仿真与算法验证平台

[![Platform](https://img.shields.io/badge/Platform-Windows%2010%2F11%20x64-0078D6)](#)
[![Engine](https://img.shields.io/badge/Engine-Unreal%20Engine%205.8-0E1128)](#)
[![Physics](https://img.shields.io/badge/Physics-MuJoCo%204.0.1%20(400Hz)-FF6F00)](#)
[![ROS2](https://img.shields.io/badge/ROS%202-Humble%20(Native%20Win64)-22314E)](#)
[![Rules](https://img.shields.io/badge/Rules-RMUC%202027%20V1.0.0-1F8A70)](#)

---

## 🎯 项目目标

打造一套**开箱即玩、算法同源、零真值泄露**的 RoboMaster RMUC 2027 3v3 仿真环境，既能用于**全自动哨兵算法（SLAM / 导航 / 自瞄 / 决策）的闭环迭代与对抗回归**，也能让操作手与指挥手直接下场体验完整赛制：

- **真物理（MuJoCo 400 Hz）**：独立后台物理线程解算 6 辆地面车（红蓝 `#7` 哨兵 + `#3`/`#4` 步兵）的刚体动力学、四舵轮悬挂接触、摩擦、小陀螺、车端超级电容 100 W 功率闭环限幅与车车碰撞。
- **真传感器（0 真值作弊）**：
  - **Mid-360 激光雷达**：基于 UE5 **Compute Shader 两级 BVH** 实现 GPU 加速射线求交，支持双哨兵满血 **200,000 点/秒 × 2（40 万射线/秒）**，保留 5 µs 发射节拍、运动畸变、`offset_time`、自车雷达罩玻璃穿透与测距/测角噪声。
  - **双路自瞄相机**：红蓝哨兵各自输出真实渲染的 **`1280×720 @ 15 Hz` 无损 RGB8** 图像，直连 `sp_vision_25` C++17 神经网络识别与弹道解算；手操步兵采用解耦 FPV 视角与独立工业相机通道。
  - **共装 IMU**：由 MuJoCo 连续子步状态生成带噪原始线加速度与角速度。
- **真赛制（RMUC 2027 V1.0.0 单机完整闭环）**：
  - 完整血量/热量/功率缓冲/动态复活/买活、定时发薪、17mm/42mm 兑换与屏蔽、远程回血（`H`）、科技核心 1–4 级持续金币与等级上限裁判接口、全套地形跨越增益（高地/公路/跨越隧道/穿越隧道/双跨越 50% 防御/首次跨越 `+300 XP`）；
  - 大小能量机关视觉打击、前哨站与基地机制、飞镖系统（弹簧弹道 + 525 nm 绿灯 PN 制导 + 闸门/托盘 + 黑屏雪花干扰）；
  - 游戏化 §5.7.4 雷达系统（红蓝高台多点视线遮挡扫描、逐车 `P∈[0,150]`、15%/20% 易伤、2 次双倍易伤、3 级电磁干扰波与 3 阶段 × 3 模式莱茵 Lab 解谜反制、小地图战争迷雾解封）；
  - 中央机库平台（45° 精确贴合官方 CAD 停机坪）+ 每方 4 架全自动微型空中机器人（6-DOF 四旋翼、4 Wh 电池自动返航换电、前哨站中部装甲/基地装甲 200 伤害、单次撞击成功率 ≤ 25%、R47/R48/R49 判罚）；
  - 统一 **Rhine Lab 3D 光学玻璃 HUD**（支持红蓝手操席位与独立红蓝 `C0 指挥手` 席位）。
- **车图解耦 & 开放接入**：地面车辆载具、地图包、物理合成器与外部 ROS 2 算法栈完全解耦，无封闭格式锁定，详见 [开放式新车辆接入指南](docs/guides/open-vehicle-integration.md)。

---

## 📌 当前项目状态总览（2026-11-30）

| 阶段 / 模块 | 状态 | 说明与验收依据 |
| :--- | :---: | :--- |
| **物理与传感器闭环**<br>（MuJoCo 400 Hz、GPU Mid-360、IMU、无损相机、车端超电限幅） | ✅ 已完成 | 6 车对抗 0 断连、7 分钟实测超功率扣血 0 次 |
| **原生同源哨兵算法闭环 (Win64)**<br>（Point-LIO + Nav2/MPC + 行为树 + `sp_vision_25` + 大小能量机关） | ✅ 已完成 | 双哨兵同场对抗、红蓝大小符 4/4、手操步兵解耦自瞄验收通过 |
| **RMUC 2027 经济、科技核心裁判与地形跨越 (`rmuc2027-economy-and-traversal`)** | ✅ 已完成 | 覆盖 §§5.3–5.6 全规则与莱茵 Lab 3D UI |
| **RMUC 2027 雷达系统 (`rmuc2027-radar-and-adaptive-armor`，游戏化版)** | ✅ 已完成（妥协方案） | 完整落地 §5.7.4 扫描/易伤/双倍易伤/3 级干扰波/3×3 解谜反制与高台观战；**§5.2 自适应装甲明确暂缓不做** |
| **RMUC 2027 空中机器人系统 (`rmuc2027-aerial-system`)** | ✅ 已完成（妥协方案） | 45° 精确对齐 CAD 停机坪 + 4 架全封闭护罩微型四旋翼全自动巡飞/撞击（≤25% 成功率）/4 Wh 返航换电/R47-R49；`RMUC_ECONOMY_TRAVERSAL_PROOF` **145/145 全过**且退出零崩溃 |
| **开放式新车辆接入与车-场解耦 (`ue-vehicle-runtime`)** | ✅ 已完成 | 移除比赛编队 `aim_sentry` 字面量锁；提供 [开放接入契约文档](docs/guides/open-vehicle-integration.md) 与 [最小模板](assets/vehicles/templates/minimal_open_vehicle/README.md)，`sentry_omni` / `training_diff` 双异构车校验通过 |
| **RMUC 2027 重装机器人实体 (`rmuc2027-heavy-robot`)** | ⏳ 待实体模型 | 科技核心 1–4 级与 42mm 裁判账本底座已就绪，待重装机械/抓取模型就绪后接入 |
| **跨电脑权威联机 (`authoritative-multiplayer`)** | ⏳ 后置计划 | 当前为单机多端口本地权威闭环，跨主机信封协议已冻结，待单机定型后实施 |
| **实车标定 (`sensor-physics-calibration`) & Ubuntu 原生验收 (`native-sentry-profile`)** | ⏳ 后置计划 | 当前参数显式标记 `calibrated: false`；Windows 全栈已跑通，Ubuntu 同源回归后置 |
| **战雷弗兰德斯支线地图 (`wt-existing-map`)** | 🚧 支线进行中 | 独立大场景支线，不阻塞 RMUC 2027 主线 |

> **关于当前工程妥协与预留接口**：为在单机硬件算力下率先完成 RMUC 2027 完整赛制闭环，当前**雷达站**（游戏化物理视线扫描替代多卡视觉算法与雷达-车通信）、**空中机器人**（程序化 3D 模型 + 内置自主飞控替代外部 ROS 2 飞控）、**飞镖站**（暂与 `rmuc2027` 裁判/视觉耦合）均保留了清晰的模块边界与替换钩子；地面车辆与场地则已保持完全解耦。完整接口位置详见 [docs/guides/open-vehicle-integration.md](docs/guides/open-vehicle-integration.md)。

---

## 📦 下载全离线安装包（解压即玩）

不想折腾环境？直接下载已验证的 **Windows 64 位全离线一体包**（内置独立 `RMSim.exe` + MuJoCo + 全套离线 ROS 2 Humble + 红蓝双自动哨兵算法栈）：

| 版本 | 体积 | 环境要求 | 下载链接 |
| :--- | :--- | :--- | :--- |
| **RMUC 2027 全离线一体包 (Win64)** | 约 2.29 GB（解压后 ~5.08 GB） | Windows 10/11 + DX12 (SM6) 独显<br>**无需安装 UE5 / Python / Pixi / ROS 2** | **[夸克网盘直达下载](https://pan.quark.cn/s/0ffc010ac494)** |

### 🚀 3 步快速开玩
1. **解压**：将压缩包解压到**不含中文和空格**的路径（例如 `D:\RMSim\`）。
2. **首次运行库检查**（仅极纯净 Windows 需要）：若首次启动提示缺少 VC++ / DirectX 运行库，运行一次包内 `unreal\Engine\Extras\Redist\en-us\UEPrereqSetup_x64.exe`。
3. **启动**：双击根目录的 **`Play-Simulator.cmd`** 打开桌面启动器，直接点击 **启动仿真** 即可进入 6 车 RMUC 2027 3v3 实战！

---

## 🏗️ 系统架构

```mermaid
flowchart LR
    Launcher["Play-Simulator.cmd\n桌面统一启动器 (rmsim_launcher.py)"] --> UE

    subgraph UE["UE 5.8 仿真器进程 (RMSim.exe)"]
        direction TB
        MJ["MuJoCo 4.0.1 独立物理线程\n6车动力学 · 400 Hz · 超电功率限制"]
        GPU["GPU Compute 两级 BVH\n双路 Mid-360 满血 200k×2 点/秒"]
        CAM["双路轻量 RosCamera\n1280×720@15Hz 无损 RGB8"]
        REF["RMUC 2027 裁判 + 4台步兵 AI + 莱茵 Lab 3D HUD\n经济/跨越/飞镖/游戏化雷达/自主微型无人机"]
        MJ --> GPU
        MJ --> CAM
        MJ --> REF
    end

    UE <-->|"TCP 127.0.0.1:9451\n(无损 RGB8 + 点云 + IMU + 控制)"| BR_R["rmsim_bridge (红方)\nROS_DOMAIN_ID = 71"]
    UE <-->|"TCP 127.0.0.1:9452\n(无损 RGB8 + 点云 + IMU + 控制)"| BR_B["rmsim_bridge (蓝方)\nROS_DOMAIN_ID = 72"]

    subgraph RED["红方 #7 全自动哨兵 (Domain 71)"]
        R_LIO["Point-LIO 定位建图"]
        R_NAV["Nav2 + AMCL 路径规划"]
        R_BT["RMUC 2027 C++ 行为树"]
        R_VIS["sp_vision_25 C++17 自瞄"]
    end

    subgraph BLUE["蓝方 #7 全自动哨兵 (Domain 72)"]
        B_LIO["Point-LIO 定位建图"]
        B_NAV["Nav2 + AMCL 路径规划"]
        B_BT["RMUC 2027 C++ 行为树"]
        B_VIS["sp_vision_25 C++17 自瞄"]
    end

    BR_R <--> RED
    BR_B <--> BLUE
```

---

## 🎮 使用方式与操作键位

打开 `Play-Simulator.cmd` 后，启动器支持多种运行模式：
- **🏆 RMUC 2027 比赛模式（默认）**：6 车完整 3v3 + 红蓝独立 `C0 指挥手` 席位，可自由指定地面车为「全自动 `sentry_ws`」「内置步兵 AI」或「本机手操」，或以红/蓝指挥手身份参战；默认开启 **100% 渲染比例 + TSR + 关闭主视角 Lumen + GPU 满血雷达（200k×2）**。
- **纯仿真 + 标准 ROS 2 桥**：仅启动仿真器与标准 ROS 2 桥，方便接入你自己的外部算法工作区。
- **手动试驾 / 静态靶射击训练 / 飞镖专项测试**：无 ROS 2 依赖，轻量练车、调参与测试飞镖。

### 地面车手操快捷键
| 按键 | 功能 |
| :--- | :--- |
| `W` / `S` / `A` / `D` | 以云台水平朝向为基准前后/横向平移 |
| `Q` / `E`、`G`、`Z` / `X` | 普通旋转 / 切换小陀螺 / 调节小陀螺转速 |
| `鼠标移动` / `左键` / `右键` | 云台瞄准 / 发射弹丸 / 开镜放大或自瞄锁定 |
| `C` / `Shift` / `滚轮` | 按住自由环视 / 切换瞄准视角 / 镜头缩放 |
| `F` / `H` | 补给区领免费弹丸与买弹 / 脱战远程回血（6s 后 +60% 血量） |
| `P` / `R` | 赛前准备阶段快捷跳过 / 战亡买活或试驾复位 |
| `Space` / `Ctrl` / `M` / `F11` | 加强制动 / 精准慢行 / 切换小地图 3D-2D / 切换 UI 风格 |

### 指挥手席位快捷键（红/蓝 `C0 指挥手`）
| 按键 | 功能 |
| :--- | :--- |
| `0` / `1` `2` `3` / `4`（含小键盘） | 棚内全局俯视 / 观战己方 `#7` 哨兵、`#3`/`#4` 步兵 / 场外雷达高台视角 |
| `WASD` + `右键拖动` + `滚轮` | 俯视平移旋转缩放 / 观战自由环视与缩放 / 雷达高台摇镜变焦 |
| `K` / `Space` / `Shift+K` / `L` | 飞镖开闸与发射 / 切换飞镖打击目标 / 开关飞镖托盘 |
| `V` / `J` | 激活雷达双倍易伤（全场限 2 次） / 升级己方干扰波或开启敌方干扰破译终端 |
| `方向键` + `Space/Enter` / `Esc` | 电磁破译解谜操作（破译期间锁定其余指令） / 中止破译 |

> 空中微型无人机由中央机库在开赛后**全自动自主起飞、巡飞、打击与低电返航换电**，无操作手开关；`F10` 与 `B` 键开机动效重放已关闭。

---

## 🔌 接入你自己的新车辆与 ROS 2 算法

仿真器与外部车辆/算法端通过标准 ROS 2 话题完全解耦（默认 `robot_id=aim_sentry`，红方 `ROS_DOMAIN_ID=71`，蓝方 `ROS_DOMAIN_ID=72`），详见 **[开放式新车辆接入指南](docs/guides/open-vehicle-integration.md)** 与 **[最小参考模板](assets/vehicles/templates/minimal_open_vehicle/README.md)**：

| 方向 | 话题 | 消息类型 | 说明 |
| :--- | :--- | :--- | :--- |
| 仿真 → 算法 | `/clock` | `rosgraph_msgs/Clock` | MuJoCo 物理时钟（需 `use_sim_time:=true`） |
| 仿真 → 算法 | `/tf` | `tf2_msgs/TFMessage` | `base_link` → `yaw_link` / 雷达 / 相机 / IMU 外参 |
| 仿真 → 算法 | `/<robot_id>/lidar/livox` | `livox_ros_driver2/CustomMsg` | Mid-360 原始点云（200k 点/秒，含 `offset_time`） |
| 仿真 → 算法 | `/<robot_id>/lidar/points` | `sensor_msgs/PointCloud2` | 标准点云格式 |
| 仿真 → 算法 | `/<robot_id>/imu/data_raw` | `sensor_msgs/Imu` | 共装 IMU 原始角速度与比力 |
| 仿真 → 算法 | `/<robot_id>/camera/image_raw` | `sensor_msgs/Image` | `1280×720 @ 15 Hz` 原始 RGB8 图像 |
| 仿真 → 算法 | `/<robot_id>/gimbal/joint_states` | `sensor_msgs/JointState` | 云台实时关节角 |
| 算法 → 仿真 | `/<robot_id>/cmd_vel` | `geometry_msgs/TwistStamped` | 底盘速度控制指令 |

---

## 🛠️ 调试与排错指南

### 1. 日志位置（排错第一时间看这里）
- **UE5 仿真器日志**：`artifacts/unreal/pure-simulator/<session_id>/ue.log`
  - 核对 GPU 雷达生效：搜索 `RMSIM_GPU_LIDAR_READY`（应显示 `rays_s=200000`）
  - 核对相机外围场馆剔除：搜索 `ROS_CAMERA_VENUE_CULL`
  - 核对 ROS 桥就绪：搜索 `ROS_BRIDGE_READY`
- **ROS 2 桥日志**：`artifacts/ros2/simulator-bridge-<pid>-<team>/stderr.log`
- **双哨兵算法日志**（Point-LIO / Nav2 / 行为树 / 自瞄）：`artifacts/navigation/external-<timestamp>/` 下的 `pointlio.log`、`navigation.log`、`behavior_server.log`、`vision_autoaim.log`

### 2. 常用命令行调试开关（`tools/unreal/Start-Simulator.ps1`）
```powershell
# 预览最终生成的 UE5 启动命令而不实际运行
.\tools\unreal\Start-Simulator.ps1 -NoLumen -GpuLidar -DryRun

# 性能优先：75% 渲染比例 + TSR（画质接近原生，GPU 压力减半）
.\tools\unreal\Start-Simulator.ps1 -NoLumen -GpuLidar -RenderScale 75

# 运行 RMUC 2027 全量规则自动化回归验证（145 项检查）
& "E:\simulator-tools\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "unreal\RMSim\RMSim.uproject" -game -NullRHI -Unattended -NoSound -NoSplash -MapFile="assets\maps\rmuc2027\map.json" -MeshRigFile="assets\vehicles\aim_sentry\ue_mesh_rig.json" -SpawnId=red -RefereeEconomyTraversalProof

# 对比 GPU BVH 雷达与 CPU Chaos 雷达的逐射线几何精度（< 1e-3 cm 误差对拍）
.\tools\unreal\Start-Simulator.ps1 -NoLumen -GpuLidar -VerifyLidarQueries -ProfileSensorTiming
```

### 3. 常见问题
- **帧率偏低 / 想冲 100 FPS**：在启动器中确保勾选 **「关闭主视角 Lumen」** 和 **「GPU 满血雷达」**，或将渲染比例从 `100%` 调为 `75%`（TSR 升采样几乎无损清晰度）。
- **进程残留**：点击启动器底部的 **「停止全部进程」** 即可一键清理 `RMSim.exe` / `UnrealEditor.exe` 与全部 ROS 2 子进程。

---

## 💻 开发者：从 GitHub 源码下载、放置资产与本地调试

> 仅需二次开发或修改 C++/Shader 源码时才需要本节；直接试玩请直接使用上方全离线安装包。详细图文与排错见 **[从 GitHub 源码克隆与本地调试指南](docs/guides/github-source-setup.md)**。

仓库采用 **「轻量化源码仓 (`git clone`) + GitHub Releases 调试资产包 (`RMSim-RMUC2027-DevAssets.zip`)」** 拆分结构，避免超过 GitHub 100 MB 单文件限制与 LFS 流量配额，且所有脚本均已去除本机绝对路径硬编码（自动探测 `UE_ROOT` / `pixi`）。

### 1. 基础环境（Windows 10/11 x64）
- **Visual Studio 2022**（「使用 C++ 的桌面开发」+ Windows 10/11 SDK）
- **Unreal Engine 5.8**（建议配置 `$env:UE_ROOT`，未配置时自动扫描 Epic Games 常见安装路径与注册表）
- **Pixi**（如需编译/运行原生 ROS 2 哨兵算法栈）

### 2. 下载资产并放到正确位置（把哪些内容放在哪）
从 GitHub Releases 下载 **`RMSim-RMUC2027-DevAssets.zip`** 后直接解压到克隆后的仓库根目录（或执行一键安装核验脚本）：
```powershell
git clone https://github.com/SHENJLYL/RMsimUE.git
cd RMsimUE

# 一键解压并逐项校验全部模型、地图、车辆与 SDK 是否就位
.\tools\release\Install-DevAssets.ps1 -ZipPath "..\RMSim-RMUC2027-DevAssets.zip"
```

如需手动放置，各必需资产相对仓库根目录的精确位置如下：

| 相对仓库根目录路径 | 内容说明 |
| :--- | :--- |
| `unreal/RMSim/Content/RMSim/Maps/rmuc2027/` | RMUC 2027 赛场与场馆 UE5 地图/静态网格/贴图资产 |
| `unreal/RMSim/Content/RMSim/Collision/` | 车辆与赛场 UE 碰撞体资产 |
| `unreal/RMSim/Content/RMSim/Imported/` | AIM 哨兵 UE 网格与材质资产 |
| `assets/vehicles/aim_sentry/ue_mesh_rig.json`、`model/`、`textures/` | AIM 哨兵分件配置、原始 FBX 模型与源贴图 |
| `assets/vehicles/aim_sentry/mujoco/rmuc2027/` | RMUC 2027 MuJoCo 物理场景（`model.xml`、`manifest.json`、`raw_geometry/`） |
| `assets/maps/rmuc2027/navigation-console-platform-support-v2/` | Nav2 导航栅格（`map.pgm`）与地形支撑文件（`terrain-support.bin`） |
| `third_party/mujoco-sdk/` | MuJoCo 4.0.1 C-API SDK（头文件 + `mujoco.lib` + `mujoco.dll`） |
| `third_party/hwauto_buff2026/buff.onnx` | 大小能量机关视觉推理模型 |

### 3. 编译、运行与打包
1. **编译 UE5 编辑器模块**（自动探测 UE 5.8，也可传 `-EngineRoot`）：
   ```powershell
   .\tools\unreal\Build-ImportLab.ps1
   ```
2. **启动调试**：双击 `Play-Simulator.cmd`，或用 UE 5.8 打开 `unreal/RMSim/RMSim.uproject` 调试 C++ / 场景。
3. **编译 C++17 视觉自瞄节点（`sp_vision_25`）**：
   ```powershell
   .\tools\environment\Build-Vision.ps1
   ```
4. **维护者一键生成 GitHub Release 调试资产包**（自动清理绝对路径并输出 `.sha256`）：
   ```powershell
   .\tools\release\Package-DevAssets.ps1
   ```
5. **一键打玩家全离线可分发 `.zip` 包**（含独立 `RMSim.exe` + 离线 ROS 2 + 双自动哨兵）：
   ```powershell
   .\tools\unreal\Package-Standalone.ps1 -OfflineAllInOne -OutputDir artifacts/release/RMSim-RMUC2027-AllInOne-Win64 -Zip
   ```

---

## 📁 仓库结构

| 目录 | 说明 |
| :--- | :--- |
| `Play-Simulator.cmd` | 根目录唯一桌面启动入口 |
| `unreal/RMSim/Source`、`Shaders`、`Config` | UE5 运行时 C++ 源码、Mid-360 GPU Compute Shader 与渲染配置 |
| `ros2_ws/src` | 原生 ROS 2 功能包（`rmsim_bridge`、`sp_vision_25`、`behavior`、导航配置等） |
| `assets/` | 车辆包描述、开放参考模板（`assets/vehicles/templates/`）、传感器物理配置、RMUC 2027 赛场规则/区域/HUD 贴图 |
| `tools/` | 桌面启动器、MuJoCo 车-场合成器、编译/一键独立打包脚本、ROS 2 集成脚本 |
| `tests/`、`docs/` | 物理/裁判/传感器回归测试、[开放式车辆接入指南](docs/guides/open-vehicle-integration.md)与各阶段验收文档 |

---

## 🙏 致谢与许可说明

本项目基于并集成多项优秀开源生态：[MuJoCo](https://mujoco.org/) (Apache-2.0)、[ROS 2 Humble](https://docs.ros.org/en/humble/)、[Nav2](https://navigation.ros.org/)、[Point-LIO](https://github.com/hku-mars/Point-LIO)、[sp_vision_25](https://github.com/chenjunnn) 等；赛场与场馆原始建模源文件不随分发包单独再分发，相关来源与许可记录见 `assets/` 与 `third_party/notices/`。
