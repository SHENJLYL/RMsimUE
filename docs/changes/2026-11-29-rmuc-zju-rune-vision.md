# RMUC 中央高台能量机关视觉接入

RMSim 的可选比赛入口固定使用浙江大学 Hello World 的 `HWauto_buff2026`。AIM S7 车辆包记录源码提交、原版 ONNX 权重摘要和原版跟踪配置。OpenCV DNN 在本机读取原版权重，上游解码、筛选、PnP、大小符跟踪和预测源码由本地检出直接编译。 [来源及许可](../../third_party/notices/hwauto_buff2026/SOURCE.md)

比赛的每个启用席位单独维护跟踪状态。原 RGB8 相机读回附带同一物理帧的相机位姿，异步检测只接收一帧在途数据。比赛阶段和己方中央高地实体读卡决定是否交给机关视觉。扇叶身份、亮靶选择和运动估计来自图像。虚拟命中继续由标准车辆炮口、虚拟弹丸和比赛裁判结算。断线、模式切换、制动和视野中断都会取消或过期该席位的连续控制。

## 本机准备和开启

在已安装 CMake、Ninja、OpenCV 和 Eigen 的 Windows x64 原生 SDK 下执行 `tools/integration/rmuc-rune-vision/Prepare.ps1 -NativePrefix <SDK 的 Library 目录>`。随后使用现有比赛名单和 ROS 席位启动 `tools/unreal/Start-Simulator.ps1`，额外传入 `-RuneVisionNativePrefix <同一 SDK 目录>`。驾驶到己方中央高台，将机关纳入车载相机视野，再按现有比赛操作请求开符。

相机沿用车辆包的 75° 水平视场。该选项默认以 30 Hz 请求完整场景图传。底盘到达站位仍使用现有比赛控制或导航入口。

## Windows 验收范围

原生视觉 DLL 与 UE 模块构建通过。导航控制台 12 项、比赛启动器 6 项和原有自瞄控制 4 项通过。默认和机关视觉可选入口的 `-DryRun` 均返回 0。高台用例由 `tests/referee/verify_zju_rune_match_windows.py` 启动，参数保存在各自回执。夹具只初始化车辆站位和大符开场时段，两轮使用同一真实相机、云台、场地碰撞及裁判。 [车辆站位依据](../../assets/maps/rmuc2027/FIELD-ZONES.md)

| 蓝方场内用例 | 实体站位 | 虚拟发射 / 裁判命中 | 整轮退出码 |
| --- | --- | --- | --- |
| 小符，较正向站位首次试验 | (-3.20, 1.50) m，己方高台 | 5 / 1 | 1 |
| 小符，同站位原版复测 | (-3.20, 1.50) m，己方高台 | 5 / 0 | 1 |
| 小符，近正面复测 | (-2.65, 2.65) m，己方高台 | 10 / 0 | 1 |
| 大符，近正面、960×540、请求 60 Hz | (-2.65, 2.65) m，己方高台 | 0 / 0，20 s 激活窗口内未收敛 | 1 |

最后两项原生回执的 UE 模块 SHA-256 为 `520721c00f48b9863e5edc34e2ce2049274ef193d09943d218a9545a3e06373a`，视觉 DLL 为 `02b3c6ec13f2d6236f25b035a6263a12b48a1805b8e2a1b9d4486fefaa2a27ad`。小符首次真实命中、最后一轮小符及大符的完整命令和状态分开保存。 [首次小符命中](../../artifacts/verification/rmuc-rune-integration-20261129/blue-small-highland-angled/receipt.json) · [近正面小符](../../artifacts/verification/rmuc-rune-integration-20261129/blue-small-facing/receipt.json) · [近正面大符](../../artifacts/verification/rmuc-rune-integration-20261129/blue-large-facing/receipt.json)

同一视觉 DLL 通过 `tests/referee/verify_zju_rune_replay.py` 的小符场地图像和大符原仓录像对照，两项退出码均为 0。原仓录像 695 帧均有选中目标，其中 393 帧为 `TRACKING`。回放只覆盖视觉层。 [小符回放](../../artifacts/verification/rmuc-rune-integration-20261129/stock-small-replay.json) · [原仓大符回放](../../artifacts/verification/rmuc-rune-integration-20261129/stock-upstream-large-replay.json)

0.84 深度修正、轴心几何注册和短时漏帧补偿在蓝方高台未通过整轮验收，已从候选移除，记录保留在同一验证目录。当前入口仍为实验选项。自动驶入高台、红方连续命中、双席整局和 Ubuntu 原生运行待验证。

## 新灯效后的 Windows 复测

复测采用 `0590747` 所含的新版红蓝灯效。运行 `python -B tests/referee/verify_zju_rune_match_windows.py --sdk <Windows SDK bin> --output <回执目录> --team <blue|red> --facing`，大符加入 `--large`。四组使用镜像己方高台固定站位、1280×720 图传和 30 Hz 请求率。裁判在每次试验独立生成亮靶顺序，四组均取得激活回执，激活中采样均确认己方高台实体读卡。

| 试验 | 稳定跟踪诊断采样 | 虚拟发射 | 单次试验裁判最高命中 | 退出码 |
| --- | --- | --- | --- | --- |
| 蓝方小符 | 75 / 78 | 0 | 0 | 1 |
| 红方小符 | 73 / 77 | 1 | 0 | 1 |
| 蓝方大符 | 0 / 77 | 0 | 0 | 1 |
| 红方大符 | 0 / 77 | 0 | 0 | 1 |

诊断在云台跟随预测时约每 0.25 仿真秒记录一次，稳定跟踪按上游 `TRACKING` 状态计数。小符稳定跟踪期间，云台与预测方向的夹角中位数为蓝方 1.59°、红方 1.34°。两组大符均选中过亮靶，并在窗口内持续输出过云台跟随指令，跟踪状态保持收敛中。旧灯效同一蓝方近正面站位留下 59 / 77 条小符稳定跟踪诊断，两轮裁判命中均为 0。这些数据来自独立单轮试验。

另外复跑两个旧记录工况。蓝方小符在 `(-3.20, 1.50) m` 的旧命中站位有 73 / 77 条稳定跟踪诊断，发射 3 次，裁判命中 0。蓝方大符在近正面站位复用 960×540、请求 60 Hz 的配置，在 20 秒激活窗口内有 77 条收敛中诊断，发射和命中均为 0。补测均退出 1。六组均未完成整轮。

六组所用 UE 模块 SHA-256 为 `8075655b552e100ee6a3a0b91ee2857c8b8562d6874ebc849d81514dd20b7ae6`，原版 ONNX 为 `c14620fd33fda26379ea655c49145522eeb891f6a9548c0c445f1b1f05199515`。各组命令、视图库及跟踪配置哈希和退出码存于同批回执。覆盖范围为 Windows 原生 1v1 固定站位。 [复测汇总](../../artifacts/verification/rmuc-rune-new-lamps-20261129/summary.json) · [红方大符车载画面](../../artifacts/verification/rmuc-rune-new-lamps-20261129/red-large/fpv-8.2.jpg)
