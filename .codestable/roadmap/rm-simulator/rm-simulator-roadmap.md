---
doc_type: roadmap
slug: rm-simulator
status: active
created: 2026-11-13
last_reviewed: 2026-11-30
tags: [ue5, ros2, robomaster, rmuc2027, native, multiplayer]
related_requirements: [native-algorithm-testing, authoritative-match, realistic-sensors, extensible-worlds-vehicles]
related_architecture: [architecture]
user_review: requested_2026_11_29
---

# RoboMaster 原生跨平台仿真规划

## 1. 背景与授权

目标是在 Windows 和 Ubuntu 原生运行同一套 `sentry_ws` 源码，在具备可校准光影、物理和传感器属性的比赛环境中测试自瞄、小哨兵、雷达与对抗策略，并支持换地图和新增车辆。

2026-11-13 用户明确授权持续自主实现及长期记录。本文据此形成工程计划，未声称用户逐篇审阅过自动生成的细节。技术依赖决定以下先后顺序；范围变化和新的不可逆外部动作另行处理。

同日最新指示：先使用 `E:\WarThunderModding` 的现有 AIM 哨兵做手动控制样例，自动车辆后置。第一可运行验收改为 `manual-aim-sentry`；长期原生同源算法、真实物理/传感器与联机目标保留。

## 2. 范围与明确不做

本 roadmap 覆盖：UE5 场景/物理/渲染、ROS 2 数据交换、两端同源算法构建与验证、车辆与地图资源包、年度裁判规则、权威联机比赛及证据记录。

- 不用 WSL 满足 Windows 原生要求。
- 不以游戏 AI、直接真值定位或替换后的算法冒充原 `sentry_ws` 闭环。
- 不承诺任意 URDF/传动机构一键可用；导入器对支持范围显式报错。
- 不将首切片 manifest 校验、离线导出、工具探测称为 UE 运行成功。
- 不把现有简化 1v1 裁判称为完整 RMUL/RMUC；赛事/赛季/规则版本必须显式绑定。
- 不另造第二套权威物理来同步比赛；客户端仅显示权威状态或执行自身算法。

## 3. 模块拆分

| 模块 | 职责 | 首次对应 feature |
|---|---|---|
| 资源包工具 | 检查车辆/地图描述、引用与支持范围，输出导入数据 | `vehicle-package-v1` |
| 手动导入样例 | 从用户现有 Blender 模型导出分部资产，控制底盘/云台并显示相机 | `manual-aim-sentry` |
| 原生算法构建 | 固定同源 `sentry_ws` 与依赖，构建 Windows/Ubuntu 算法 | `native-sentry-profile` |
| UE 运行时 | 加载车辆/场地，拥有权威物理状态并生成传感器 | `ue-vehicle-runtime` |
| ROS 2 接入 | 转换数据与控制契约，维护时钟、TF、QoS 和机器人隔离 | `ros2-sensor-control-bridge` |
| 比赛服务 | 维护版本化规则、裁判状态、合法事件和比赛结束 | `rmul-referee-v1` |
| 联机会话 | 分配机器人、路由传感器/命令、处理断线并记录对抗 | `authoritative-multiplayer` |
| 校准与评测 | 比较仿真和实测、记录性能与可复现实验 | `sensor-physics-calibration` |

资源包不是执行代码的插件。需要新驱动机构或传感器模型时，扩展受版本控制的运行时能力，再由资源包声明使用。

## 4. 模块间接口契约

本节是当前规划约束，不表示对应运行时已实现。车辆包第一版字段已与实现责任人对齐；规范化导出完整字段以实现中的 schema/类型定义为唯一字段源，在接入 UE 前再次检查一致性。

### 4.1 车辆包 v1：资源提供者 → 校验器 → 导入器

入口为包目录中的 `vehicle.json`。字段约定：

```text
schema_version: 1
id: string
display_name: string
model: {format: "urdf", path: string}
control:
  type: "differential_drive" | "holonomic"
  base_link: string
  wheel_joints: string[]
  gimbal?: {yaw_joint: string, pitch_joint: string}
  limits: {linear_mps: number, angular_rps: number}
sensors:
  - id: string
    type: "camera" | "imu" | "lidar"
    parent_link: string
    origin: {xyz: number[3], rpy: number[3]}
    rate_hz: number
    parameters:
      camera: width, height, horizontal_fov_rad
      lidar: horizontal_samples, range_min_m, range_max_m
      imu: empty object
```

上面的 `parameters` 按 sensor type 选择其键，不嵌套额外 `camera`/`lidar` 子对象。精确合法值、必填项和未知字段策略由 `schemas/vehicle-v1.schema.json` 与运行校验共同定义。

URDF 第一版支持固定、连续和转动关节、primitive 几何；mesh 仅保留通过路径检查的资产引用，不产生 UE 网格导入或材质兼容保证。校验检查引用、连通关系与惯量；导出包含 links/geometry/inertials/joints、sensors、control，保留 SI 单位和 ROS 右手坐标。

接口职责：`validate PACKAGE` 判断可导入范围，`inspect PACKAGE` 输出完整规范化 JSON，`export PACKAGE --output FILE` 生成规范化文件；PACKAGE 可为目录或 `vehicle.json`。成功返回 0；校验/文件错误返回 2 并写 stderr。任何非法输入不能以默认值静默修复成看似有效的车辆；export 不覆盖源 manifest、URDF 或引用资产。

已对齐的规范化输出根字段如下（代码入口 `load_vehicle`）：

```text
schema_version: 1
kind: "rm_vehicle_canonical"
id, display_name
units: {length: "m", angle: "rad", mass: "kg", inertia: "kg*m^2"}
coordinate_system: "ROS_RIGHT_HANDED_X_FORWARD_Y_LEFT_Z_UP"
root_link
links[]:
  name
  inertial: {mass, origin: {xyz, rpy}, inertia: {ixx, ixy, ixz, iyy, iyz, izz}}
  visuals[]: {origin, geometry, material?}
  collisions[]: {origin, geometry}
joints[]: {name, type, parent, child, origin, axis, limits?}
sensors, control
source:
  manifest_sha256, urdf_path, urdf_sha256
  assets[]: {path, sha256}
```

`geometry` 是带 `type` 的 box(size)、cylinder(radius,length)、sphere(radius) 或 mesh(path,scale)。`limits` 按关节包含 lower/upper/effort/velocity；material 支持 name/rgba。URDF 中的源名称、轴与 pose 保留，不在导出阶段转换 UE 坐标。资产哈希用于发现资源变更，不是物理真实性证明。消费端拒绝不支持的 schema_version/kind。

### 4.2 坐标与单位：资源包/ROS 2 ↔ UE

- 持久化描述统一米、千克、秒、弧度；ROS 右手坐标约定不变。
- UE 内部厘米/左手约定只由边界适配器转换；同一数据不能转换两次。
- 关节轴、姿态、惯量、线速度和角速度分别验证；不能只检查位置。
- 传感器的 `parent_link` 必须解析为机器人真实 link；相机 optical frame 的变换由接入层显式发布。

### 4.3 算法契约：机器人进程 ↔ ROS 2 接入层

按已检查的 `27UL_Sentry_ws` 固定源码复用以下类型；多机器人通过 remap 将硬编码绝对 topic 绑定到被授权的机器人，保留消息结构。

| 数据 | 类型/约定 | 所有者 |
|---|---|---|
| 仿真时钟 | `rosgraph_msgs/Clock`，所有仿真节点 `use_sim_time=true` | 比赛服务器唯一发布 |
| 底盘控制 | `cmd_vel`: `geometry_msgs/TwistStamped`，frame_id 明确 | 机器人算法输出 |
| 云台扫描 | `gimbal_scan_cmd`: `pb_rm_interfaces/GimbalCmd` | 行为树/控制仲裁输出 |
| 自瞄许可 | `auto_aim_switch`: `std_msgs/Int32` | 行为树输出 |
| 点云/IMU | `sensor_msgs/PointCloud2`、`sensor_msgs/Imu`；逐点时间及 ring 按 Point-LIO输入定义核验 | 传感器生成端 |
| 裁判 | `/referee/common/*` 与 `/referee/parsed/common/*` 的 `dji_referee_protocol` 类型 | 比赛服务 |
| 视觉目标 | `detector/armors`、`tracker/target` 的 `auto_aim_interfaces` 类型 | 真实视觉算法；仿真不伪造识别成功 |
| 导航 | `NavigateToPose`、`NavigateThroughPoses`、地图与代价地图 | 真实 Nav2 |

现有视觉是否直接订阅图像、底层控制器需要哪些虚拟硬件数据，见来源审查；上述表格不是对现有程序零修改即可运行的承诺。

### 4.4 权威状态与联机：会话 → 比赛服务 → 机器人

拟实现的跨模块信封字段固定为 `protocol_version`、`match_id`、`epoch`、`tick`、`sim_time_ns`、`robot_instance_id`、`sequence` 和业务 `payload`。这是服务边界的计划数据契约，传输编码在对应 feature 设计中确定。

- 服务器生成 `match_id`；重置比赛增加 `epoch`；旧 epoch 的命令必须拒绝。
- `tick` 与 `sim_time_ns` 由服务器单调推进；暂停时不推进仿真状态，网络会话心跳可继续使用独立墙钟。
- 命令通过绑定身份确定 `robot_instance_id`，客户端不能声明控制其他机器人。
- 控制命令带 sequence 和有效期；重复/过期命令不重新施加。断线按已配置失效策略归零控制，不自动续用无限期旧指令。
- 命中、血量、弹量、热量、规则区域事件由服务器产生，客户端不能写入比赛结果。
- 错误类别至少区分 `version_mismatch`、`unknown_robot`、`stale_epoch`、`expired_command`、`invalid_payload`；日志包含信封身份和原因。
- 传感器流只发给对应机器人及显式授权观察者。真值记录流不混入比赛传感器流。

### 4.5 地图包：场景提供者 → 运行时/导航/裁判

下一版地图资源需同时包含版本标识、场景资产入口、单位/坐标声明、碰撞入口、导航地图入口、出生点和语义区域。区域由唯一 ID、用途、所属阵营与闭合几何范围组成；出生点由机器人实例 ID 与 pose 组成。首切片不建立地图 schema，禁止用车辆 schema 代替地图结构；`map-package-v1` 启动前需独立定义并校验其文件协议。

### 4.6 验收记录

每个 feature 的验收文件记录：源码版本、命令、平台与工具版本、输入场景、实际输出、退出状态、证据路径和未验证范围。没有命令输出/测量记录的环节不标通过。各端通过各自验收；Windows 通过不推定 Ubuntu 通过。

### 4.7 RMUC 2027 经济、科技核心与地形跨越契约（V1.0.0 §§5.3–5.6）

- **金币与发弹账本**：
  - 定时发薪：初始 `800`，倒计时 `05:59–01:59` 每分钟 `+100`，`00:59` `+300`（表 5-6）。
  - 科技核心四级装配持续收益（表 5-12，每 `10 s` 叠加发放）：一级首成 `+40`（复成 `+4`，重装升 5 级）；二级首成 `+20`（复成 `+8`，重装升 7 级，全队等级上限 `5→7`）；三级首成 `+20`（复成 `+12`，重装升 10 级，全队/前哨站/基地永久 `25%` 防御，解锁重装 42mm 发射机构，全队等级上限 `7→10`）；四级（双核心 45 s 限时，仅一次）`+40` + 永久 `50%` 防御。在重装实车接入前，裁判侧须暴露完整状态机、每 10 s 结算循环及测试/指令触发接口。
  - 兑换消耗（表 5-7）：17mm 本地 `10 金币/10 发`、远程 `150 金币/100 发`（全队上限 `1000`）；42mm 本地 `10 金币/1 发`、远程 `150 金币/10 发`（全队上限 `100`）；远程回血 `50 + ceil((420 - remain)/60 * 20)` 金币，脱战确认 `6 s` 后恢复当前上限血量 `60%`（期间战亡失效不退费）；立即复活 `ceil((420 - remain)/60)*80 + Level*20` 金币。
  - 42mm 伤害屏蔽规则（§5.4.2 & §5.1.1）：重装战亡/离线 3 s 后、超发、战亡后第 3 发、或连续 4 s 未发射 42mm 时屏蔽 42mm 伤害。
- **地形跨越增益状态机（§5.6.4.5）**：
  - 原始读卡流（无 2 s 保持延迟），中途读到其他卡立即打断；
  - 高地（`X=5 s`，低→高）：`25% 防御 / 30 s`；
  - 公路（`X=3 s`，低→高）：`25% 防御 / 5 s`，`15 s` 冷却不可重复触发；
  - 跨越隧道（跳过洞，`X=3 s`，一端→另一端且不经过内部）：`25% 防御 / 30 s`；
  - 穿越隧道（过洞，`X=3 s`，一端→内部→另一端）：`1.5× 热量冷却 / 120 s`；
  - 异类叠加升级：持有任意地形跨越增益期间再获另一种地形跨越增益 → 防御直接升至 `50%`，剩余时长更新为 `max(当前剩余, 新增益初始时长)`；战亡清除；
  - 首次经验奖励（表 5-14）：步兵首次获得公路/高地/隧道/制高点增益各 `+300 XP`。

### 4.8 RMUC 2027 雷达系统契约（V1.0.0 §5.7.4；当前采用游戏化逻辑，§5.2 自适应装甲暂缓）

- **当前工程瓶颈记录（2026-11-30）**：
  - 仓库目前缺少独立雷达站实体模型，且单机仿真端已并行承载 UE5 渲染 + MuJoCo 物理 + 6 车对抗 + 双哨兵 Point-LIO/Nav2/视觉自瞄；实赛常见的高算力多卡视觉雷达算法与雷达-机器人独立通信链在当前阶段属于**算力与资产瓶颈**。
  - 长期仍希望支持真实雷达基座传感器与外部雷达算法接入；但现阶段明确优先以**游戏化雷达逻辑**完整落地 RMUC 2027 §5.7.4 赛制体验，不再折腾重型雷达视觉算法与雷达-车通信链。
- **游戏化雷达扫描与视线遮挡**：以红/蓝官方雷达基座高台机位（战场端头外侧中心轴线，台面高 `2.4 m`、探测参考点高 `3.8 m`）对场地机器人做轻量物理射线遮挡检测（Line-of-Sight）与距离/姿态衰减，模拟真实雷达视野与“卡高地/隧道/掩体盲区”博弈；指挥手可切换至高台俯瞰视角观战（复用主相机，零额外渲染开销）。
- **雷达标记进度与易伤（表 5-29 & 5-30）**：
  - 逐车独立进度 `P ∈ [0, 150]`、斜率 `x`；按视线质量与距离分档推进（清晰近距准确 `x = max(0,x)+1.0`、远距/高速半准确 `x = max(0,x)+0.5`、被遮挡/中断每累计 `0.5 s` 错误 `x = min(0,x)-0.8`）；战亡复活保留 `P`、`x` 归 0。
  - 敌车 `P ∈ [100,120)` → 全队小地图显露真实定位 + `15%` 易伤；`P ∈ [120,150]` → 真实定位 + `20%` 易伤；未达标记阈值的敌车在人控步兵/哨兵小地图中继续隐藏（战争迷雾）；己车 `P ≥ 50` → 小地图显示雷达定位标识。
  - 双倍易伤：累计使敌方易伤满 `60 s`（多车同时不累加）获 1 次机会（最多 2 次），主动触发后 `30 s` 内雷达易伤翻倍（`30%/40%`）。
  - 电磁信息波与 3 级干扰波密钥博弈：对方干扰波等级高于己方时，己方雷达标记不产生易伤且不累加双倍易伤进度。
  - 指挥手莱茵 Lab 3D 雷达战术面板 + 无人指挥阵营内置轻量 AI 雷达指挥自动博弈。
- **§5.2 自适应装甲（明确先不做，延后记录）**：原计划的自适应装甲加固区（按命中率 `η` 与散布中位数半径 `σ` 计算面积 `A = S * ρ² / (2 + ρ²)` 及 `×0.5 / ×1.5` 判伤）经 2026-11-30 用户确认**先不做**，保留需求说明待后续需要时再独立补齐。

### 4.9 RMUC 2027 空中系统契约（V1.0.0 §§3.2.1, 4.3.2.2, 5.1.1, 7.2.2.3）

- **结构与边界**：红/蓝机库固定安装在中央高地旁**机库平台**，每方最多搭载 `4` 架全自动微型空中机器人（不允许装弹/发射机构，单机电池 `4 Wh` 模拟续航，顶部带航行灯组，仅允许经机库间接通信）。
- **物理与规则裁决**：每架无人机使用独立 6-DOF 四旋翼动力学（推力/姿态角速度控制 + 气动阻尼 + 4 Wh 电量耗尽降落），受 R48（飞出赛场罚下）与 R49（失控坠毁停飞）约束。
- **冲击伤害契约（表 5-1 & 5-2）**：仅当空中机器人撞击敌方**基地装甲模块**或**前哨站中部装甲模块**并满足接触时间与面累积冲量阈值时，触发 `200` 点原始伤害（受攻防增益影响）；禁止击打地面机器人与能量机关。
- **开放 ROS 2 接入**：按 `/<team>_aerial_<1..4>/*` 与 `/<team>_hangar/*` 暴露机载相机、IMU/里程计、电量、放飞控制与全自动飞控输入，并附带内置参考自主冲击/侦察策略。

### 4.10 新车辆开放接入兼容契约（替代封闭校验限制）

- 仿真器不以封闭车辆包格式阻拦外部机器人接入；只要外部车满足标准 ROS 2 话题/TF/时钟契约并参照 `aim_sentry`（全自主）或手操步兵（独立工业相机 + FPV 视角）的挂点模板声明模型与传感器，即可通过独立端口与命名空间同场接入。

## 5. 子 feature 清单（2026-11-29 对齐 RMUC 2027 V1.0.0 更新）

| 顺序 | slug / 描述 | 依赖 | 当前状态 | 退出信号与证据入口 |
|---|---|---|---|---|
| 1 | `vehicle-package-v1`：manifest、受限 URDF、规范化导出、两示例和预检 | 无 | done | Windows 26项测试24通过2权限跳过，两包导出通过 |
| 1a | `manual-aim-sentry`：用户现有模型、手动底盘/云台、相机 | 1 | done | Windows UE5.8.4运行，18操控+9碰撞检查通过 |
| 1b | `contact-vehicle` / `swerve-gyro-control` / `training-combat` / `sentry-lk-motor-loop` | 1a | done | Windows 原生接触、舵轮小陀螺、训练射击、原LK闭环已验收 |
| 2 | `map-package-v1` & `source-mesh-maps`：地图包与 RMUC 2027 场地/坡地/围墙 | 1a | done | RMUC 2027 官方 V1.0.0 几何、MuJoCo 碰撞、长玻璃墙与波浪路通过 |
| 3 | `native-imu` / `lidar-pointlio` / `ros-aim-fire` / `ros2-sensor-control-bridge` / `native-navigation` | 1b, 2 | done | Windows 端多车独立端口/命名空间外部解耦、Point-LIO、Nav2 MPC（含贴墙脱困）已跑通 |
| 4 | `single-sentry-closed-loop` & `rmul-referee-v1`：Windows 单机 6 车对抗闭环（双哨兵自主 + 大小能量机关 + 步兵解耦手操 + 基础 RMUC 2027 裁判与飞镖） | 3 | done | 6 车满编对局 0 断连、大小符 4/4 全过、手操步兵席位切换 38/38、飞镖/前哨站/基地/基础经济已跑通 |
| **5** | **`rmuc2027-economy-and-traversal`**：补齐 RMUC 2027 完整经济/资源/经验与地形跨越增益裁判闭环（远程回血、42mm 账本/屏蔽、科技核心 1–4 级持续金币与等级上限接口、公路/跨越隧道/穿越隧道/双跨越 50% 防御/首次跨越 +300 XP、手操经济交互、车端超电闭环功率限制） | 4 | **done** | RMUC_ECONOMY_TRAVERSAL_PROOF 80/80 全过，飞镖 525nm 隔离与莱茵 Lab 3D UI 统一完成 |
| **6** | **`rmuc2027-radar-and-adaptive-armor`（游戏化雷达版）**：红蓝高台物理视线遮挡扫描（替代重型多卡视觉/车端通信瓶颈）+ §5.7.4 `P∈[0,150]`/三档斜率/15%–20% 易伤/双倍易伤/3 级电磁干扰波/小地图迷雾解封 + 莱茵 Lab 指挥手雷达面板与高台视角 + 轻量 AI 雷达指挥（**§5.2 自适应装甲明确先不做，后续独立补齐**） | 5 | **done** | RMUC_ECONOMY_TRAVERSAL_PROOF 105/105 全过（含 25 项雷达标记/易伤/双倍易伤/干扰波/裁判判伤闭环检查） |
| **7** | **`rmuc2027-aerial-system`**：中央机库平台（45° 边对边角对角严格贴合官方 CAD 停机坪投影）+ 4 架全自动微型空中机器人（轮廓严格位于停机坪投影内、全封闭护罩四旋翼、6-DOF 动力学、4 Wh 电池自动返航换电、前哨站中部装甲/基地装甲 200 冲击伤害、单次撞击触发率 ≤25%、R47/R48/R49 判罚、无操作手出击/返航开关） | 6 | **done** | RMUC_ECONOMY_TRAVERSAL_PROOF 145/145 全过（含 45° 停机坪投影几何校验、≤25% 命中率统计检验、红方指挥手 3 车观战校验及退出零崩溃验证） |
| **8** | **`ue-vehicle-runtime`**：新车辆开放接入兼容契约、车-场解耦审计与最小参考模板（移除比赛编队 `aim_sentry` 字面量锁，提供 `docs/guides/open-vehicle-integration.md` 与 `assets/vehicles/templates/minimal_open_vehicle/`，并显式标注当前妥协项与预留接口） | 4 | **done** | `sentry_omni` / `training_diff` 双异构参考包校验通过 + `minimal_open_vehicle` 模板 + `docs/guides/open-vehicle-integration.md` 落地 |
| 9 | `rmuc2027-heavy-robot`（条件后置，待重装实车/模型就绪）：重装机器人实体抓取能量单元、科技核心 6-DOF 1–4 级装配、工作台安装模块化 42mm 发射机构 | 5, 8 | planned | 实车完成 1–3 级装配、解锁 42mm 发射并触发科技核心金币与防御收益 |
| 10 | `authoritative-multiplayer`（后置于单机全功能完成后）：跨电脑权威联机会话、信封协议、身份隔离、断线归零与战报归档 | 5, 6, 7 | planned | 跨机双端各自运行算法同场对抗，身份隔离/断线/epoch 重置验收通过 |
| 11 | `sensor-physics-calibration`（后置）：光影成像、LiDAR/IMU 噪声与底盘/弹道实车标定与量化评测 | 4 | planned | 实测对照误差曲线与性能预算报告 |
| 12 | `native-sentry-profile`（后置，当前不算）：原生 Ubuntu 同源源码构建与回放验收 | 4 | planned | Ubuntu 原生构建与同段回放验收日志 |
| - | `wt-existing-map`（支线）：战雷弗兰德斯原场景完整导入与运行时验收 | 2 | in-progress | 独立地图支线，不阻塞 RMUC 2027 主线 |
| - | `rmuc-roles-and-radar`（已拆分归档） | - | dropped | 已按 RMUC 2027 V1.0.0 拆分为第 5/6/7/9 四条精确子 feature |

首 feature 目录为 `.codestable/features/2026-11-13-vehicle-package-v1/`。后续条目启动时才创建对应 feature 目录，不能预填验收结论。

**用户当前要求的第一可运行样例**是第 1a 项。第 5 项保留为后续自主算法闭环。第 1 项是可独立运行的资源处理切片，提供必要的输入边界，但不宣称比赛或机器人闭环已打通。

## 6. 排期思路

先证明资源描述并实现用户指定的手动车辆样例，再验证现有算法接入与自主单车闭环；随后加入裁判和联机。光影/传感器校准、地图扩展在已有闭环上验证。以退出证据推动，不给未实测的工作虚构耗时或性能保证。

UE 安装/授权状态和双平台依赖是当前外部前置条件。无法运行 UE 时继续资源校验、同源依赖审计和可离线验证的契约工作，并保留对应运行门槛未通过。

## 7. 观察项

- 公开 `sentry_ws` 的部分依赖 URL 与固定 SHA 所在 fork 不一致，复现前必须锁定来源。
- 原版与定制导航的 Twist/TwistStamped、namespace、gimbal frame 不一致；不能仅改 topic 名。
- 实车固定地图目标不能直接用于换地图；后续由地图包命名目标提供。
- 旧 Gazebo 可继续作为对照基线；本 roadmap 主运行时为 UE5，不承诺同时实现两套引擎。
- 当前规划接口比首切片更广。只有第一版车辆契约进入当前实现，其他计划不会提前作为“已支持”写入公开接口。

## 8. 变更日志

- 2026-11-13：依据用户持续实现授权建立 roadmap；车辆包第一版开始实现，其余条目保持 planned；未声称用户逐篇审阅。
- 2026-11-13：用户将第一样例收敛为现有 AIM 哨兵手动控制；增加 manual-aim-sentry，自动算法闭环后置。原生 ROS2基础通信已通过但不是完整 native-sentry-profile。

- 2026-11-15：Windows手动AIM样例运行验收完成；战雷式控制与准星视差反馈已实现/回归。原生Ubuntu、完整算法、裁判和联机不受此done状态覆盖。


## 2026-11-15 地图接口落地补充

地图包v1先实现平地box geometry、出生、区域语义和占用栅格；不依赖先完成裁判。技术依赖改为manual-aim-sentry，裁判以后消费region数据。没有减少原生双平台、真实物理或完整赛事目标。

map.json精确结构见schemas/map-v1.schema.json和map-package-v1 design：floor(size_m/surface_z_m/thickness_m/color_rgb)、boundary(height_m/thickness_m)、obstacles(id/center_m/size_m/yaw_rad/color_rgb)、spawns(id/team/position_m/yaw_rad)、regions(id/kind/team/center_m/size_m)。inspection_obstacle_id是可选测试地标，正常地图可以无障碍。

C++ MapStage与Python rm_map_tools使用同一米/ROS右手坐标约定。runtime按车体完整collision proxy校验出生，等physics bodies真正创建后才开放输入。地图视觉标记不自动产生加血、占点得分或裁判事件。

## 2026-11-15 最新优先级

按用户最新指令先Windows，Ubuntu只预先离线适配；不以缺少Ubuntu机器/SSH阻塞当前工作。RMUC2027已成为第一地图，几何来自官方V1.0.0；WT已运行的是官方CDK高度场裁剪，完整游戏小地图仍未提取。两者静态场景不替代裁判/联机/传感器与真实物理目标。

mesh地图新增kind=rm_mesh_map，描述显示/碰撞虚拟资产路径、源哈希、bounds和出生。当前regions为空；有界地形跟随只服务手动样例。Ubuntu同源脚本会调用与Windows相同的地图导入Python。原生Ubuntu验收和完整sentry_ws保持未完成。

2026-11-15后续：新增并完成contact-vehicle最小切片，默认AIM改真实接触/悬挂/轮电机。红蓝波浪路两档速度往返与物理操控/射击/墙阻挡已通过，碰撞离线重建流程Win/Linux共用。通用ue-vehicle-runtime及实车校准不随此子集标done。原战雷弗兰德斯已提取/准备，但完整场景导入与实际驾驶仍待验收。

2026-11-16：swerve-gyro-control最小切片已实现并通过45项原生检查，输入/控制参数移入车辆包，独立舵轮、小陀螺及坡上保持生效。本地LK核心数学与配置预备件为后续同源节点接入提供入口；完整电机消息/功率标定、ROS感知、比赛和网络仍是后续目标。

2026-11-16后续：在AIM接触样例上先完成原生ROS桥的速度/相机/时钟切片，未等待完整sentry依赖闭包。11项真实ROS、19项TCP、只读/停顿/复位与19项手动回归通过，证据artifacts/ros2/native-release-summary.json。该切片不改变原长期双平台同源、完整感知/电机控制和联网目标，也不将native-sentry-profile标完成。

## 2026-11-17 可视化导航切片

Windows RViz单点/双航点/取消、原sentry导航偏航跟随、实际yaw_link位置Mid-360及共装IMU已分项验收；84原生、13GUI和120离线通过/2权限跳过。用户入口Play-Navigation.cmd/Stop-Navigation.cmd，当前限定场地与边界见sentry-navigation-console接受记录。长期同源Ubuntu、通用车辆、完整自主/裁判和权威联机目标保持，下一步扩展新组合恢复/场地覆盖。

## 2026-11-29 路线图全面更新（对齐 RMUC 2027 V1.0.0 规则手册）

- **现状回写**：Windows 端已完成 MuJoCo 完整场地物理、多车独立端口/命名空间外部解耦、6 车对抗（双哨兵自主 + 大小能量机关视觉打符与自旋防打 + 步兵解耦手操与装甲板锁定 HUD + 飞镖系统 + RMUC 2027 基础裁判/功率/热量/复活/买活/17mm 买弹/前哨站与基地攻防），并修复了高地掉台阶与贴墙双重死锁。
- **范围与优先级重排（经用户 2026-11-29 明确指示）**：
  1. **Ubuntu 原生验收后置**（`native-sentry-profile` 保留在远期清单，当前不算在近期交付内）；
  2. **新车辆改为开放接入兼容**（`ue-vehicle-runtime` 不设封闭格式硬限制，以清晰接口契约 + 参考模板供第三方参照接入）；
  3. **跨机权威联机（`authoritative-multiplayer`）明确后置**至所有单机核心功能完成后统一收口；
  4. **近期主线按官方 RMUC 2027 V1.0.0 规则手册拆分为 4 条精确子 feature**：
     - 首要推进 `rmuc2027-economy-and-traversal`（补齐远程回血、42mm 账本/屏蔽、科技核心 1–4 级持续金币与等级上限裁判状态机、公路/跨越隧道/穿越隧道/双跨越 50% 防御/首次跨越 +300 XP、手操经济交互）；
     - 其次推进 `rmuc2027-radar-and-adaptive-armor`（红蓝雷达基座固定相机 + 识别节点 + §5.7.4 `P∈[0,150]`/易伤/双倍易伤/电磁干扰波 + §5.2 自适应装甲 + 指挥手雷达视角）；
     - 再次推进 `rmuc2027-aerial-system`（中央机库平台 + 4 架全自动微型无人机 6-DOF/4 Wh/200 冲击伤害/R48/R49）；
     - `rmuc2027-heavy-robot` 视重装实体模型与机械机构就绪后接入，直接消费已建好的科技核心与 42mm 裁判接口。
- **观察项（req/arch 同步提示）**：`.codestable/requirements/VISION.md` 与 `native-algorithm-testing.md` / `extensible-worlds-vehicles.md` 仍为 2026-11-13 初版草稿（未反映 RMUC 2027 重装/空中系统/开放车辆兼容与 Windows 优先节奏），后续可在 `cs-req update` 单独同步，本次按 `cs-roadmap` 边界不顺手改动 `requirements/` 与 `architecture/`。

## 2026-11-30 雷达范围与当前瓶颈记录

- **瓶颈说明**：目前缺少独立雷达站模型，且单机仿真端并行运行 UE5 + MuJoCo + 6 车对抗与双哨兵全套 ROS 2 算法，再叠加实赛级多卡雷达视觉推理与雷达-机器人通信在当前属于明显资产/算力瓶颈。长期仍希望具备完整真实雷达闭环，但当前阶段优先采用**游戏化雷达逻辑**（高台物理射线视线遮挡扫描 + 完整 RMUC 2027 §5.7.4 标记/易伤/双倍易伤/3 级干扰波 + 小地图迷雾解封 + 莱茵 Lab 指挥手雷达 UI 与高台视角 + 轻量 AI 雷达指挥）。
- **明确延后项**：**§5.2 自适应装甲**经用户确认**先不做**，保持记录以便后续独立开启。
