# RMUC 2027 单发装填表现

红蓝发射站继续使用原比例的光辉 2.0 外观网格、托盘挂载和 STEP 材质。待发与飞行使用同一份 XD-1 网格及阵营鼻锥材质。开闸准备或开放时，每侧只创建一个待发显示实例。剩余预算还有飞镖时，展示下一发装填。关闸、托盘离位、比赛结束、预算用尽及重置均清理待发显示。

既有裁判仍在接受发射时扣除预算。飞行、检测窗口和命中奖励沿用原虚拟比赛逻辑。装填位姿和时值是画面参数。活动流程由现有比赛更新驱动，无额外 Actor Tick 或运行时相机。开闸以外的常规对局不会创建待发镖体。缺少发射架展示资源时，保留原来的单镖飞行展示入口。

本次用于赛训的显示过渡覆盖路线图 1.3 的虚拟装填部分。真实发射架零件拆解、关节配合、储能元件和控制接口尚未交付。验收截图使用现有离屏画面捕获。近景取景只显示架体、托盘与对应镖体，以便检查原本被站体外壳遮挡的画面。出站探针同时检查交接前后组件身份及位姿相同。

## 验证

构建命令为 `& 'D:\simulator\tools\unreal\Build-ImportLab.ps1' -EngineRoot 'E:\simulator-tools\UE_5.8'`。当前六套裁判测试包含飞镖发射站、场地、能量机关、供弹、高地跨越及战术规则，通过率 6/6。具体运行证据集中在 `artifacts/verification/rmuc-dart-articulated-assets/`。

首次回归中，红蓝托盘均完成伸出和收回，红蓝飞行均通过原有靶头移动、曳光、命中、落地与护甲展开探针。首批近景受到站体遮挡，保留图像作为取景修正前的记录。 [四场回执](../../artifacts/verification/rmuc-dart-articulated-assets/20261127T101621Z/summary.json)

同一模块在无飞镖活动期间，以 2560×1440、100% 渲染比例、TSR、NoLumen、双 ROS 与 GPU 雷达进行两次 19 秒短测。使用开发探针 `-RefereeSkipDartStaging` 在对照组关闭待发展示。关闭时 77.53 Draw FPS、实时倍率 0.993，开启时 79.37 Draw FPS、实时倍率 1.000。两次桥接和双方 sentry_ws 都就绪，退出码均为 0，日志中均无飞镖发射。小样本帧率差带有运行间波动。随后调整的待发画面位姿只在开闸时计算。 [关闭展示](../../artifacts/verification/rmuc-dart-articulated-assets/runs/mixed-20261127T102054441800Z/summary.json) · [开启展示](../../artifacts/verification/rmuc-dart-articulated-assets/runs/mixed-20261127T102152994866Z/summary.json)

最终构建成功。红蓝各复核四张 1920×1280 的隔离特写，覆盖下一枚装填中、待发、出站交接和下一枚待发。两方鼻锥配色正确，交接探针取得相同显示组件并且前后变换在检查公差内一致。两场也都通过已有飞行和原生裁判探针。待发画面使用外观定位，截图中的翼面和支架有投影重叠，机械实体净空没有完成验收。 [最终回执](../../artifacts/verification/rmuc-dart-articulated-assets/20261127T102302Z/summary.json) · [红方交接](../../artifacts/verification/rmuc-dart-articulated-assets/20261127T102302Z/red-flight/06-firing-handoff.png) · [蓝方装填](../../artifacts/verification/rmuc-dart-articulated-assets/20261127T102302Z/blue-flight/01-chambering-reload.png)

## 放大装填和回弹动作

新版将首次装填放到闸门开启的最后一段，避免整段动作发生在闸门大部分闭合时。约 0.90 秒内依次播放镖体下落、前推和弹簧形变，约 0.20 秒完成待发镖到同一飞行镖体的过渡，弹簧释放后短暂回弹。下一枚镖重复装填。发射架保留整装网格。两根黄色弹簧继续用导入材质的配色，由 UE 顶点位移表现形变。材质在发射架注册前绑定，静止时参数归零。缺少派生材质时仍使用原材质。

派生材质由 `tools/unreal/author_rmuc_dart_coil_display.py` 从本地导入材质生成，保存到 `/Game/RMSim/Maps/rmuc2027/Dart/UserAssets/Presentation/`。开发探针 `-RefereeDartMotionProof` 复用离屏取景，连续保存装填、释放及下一发装填的画面。探针只在显式指定比赛画面验收目录时录制。MP4 保留实际渲染画面，裁掉等待并放慢释放和装填便于检查。

UE 5.8 构建成功。最终红蓝各通过八张 1920×1280 特写和飞行、单镖交接检查。两方黄色像素在待发态明显换位，释放态与自然态的黄色像素重叠率分别为 99.8% 和 99.9%。红方录得 42 帧连续画面，导出为 936×764 的 H.264 MP4。六套裁判规则测试和两方托盘均通过。首次装填触发点微调前，双哨兵 2560×1440 无飞镖活动短测为 81.22 Draw FPS，双方 sentry_ws 就绪并正常退出。 [近景视频](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/20261127T145023Z/RMUC2027-dart-motion.mp4) · [最终红蓝回执](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/20261127T145023Z/summary.json) · [裁判测试](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/referee-latest.log) · [托盘回执](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/20261127T144555Z/summary.json) · [双哨兵回执](../../artifacts/verification/rmuc-dart-articulated-assets/runs/mixed-20261127T144847525131Z/summary.json)

## 锁定外观与双弹簧时序

锁定区先出现下扣的外观动作，黄、黑弹簧保持自然态，镖体隐藏。接着黄色弹簧收短、黑色弹簧拉长，镖体随后进入展示待发位。释放时先抬起锁定区外观，再让两组弹簧回到初始状态，同一镖体交给游戏内飞行表现。回弹结束后才开始下一发。锁定外观和两种弹簧采用独立的材质控制值，碰撞与飞行沿用原对局逻辑。三个派生材质由同一编辑器脚本生成。展示网格保持整装。丝杆转动和两个扣件共同下移的实体动画尚未实现。

Windows UE 5.8 构建成功。红蓝各通过 8 张 1920×1280 特写与原飞行探针。两方都记录了第一发和下一发的镖体在弹簧初始态尚未显示，以及待发和释放。六套独立裁判规则检查通过。红方 46 张原生连续帧编码为并排近景视频，右侧为同一帧裁剪放大。视频剪掉等待并慢放释放段。 [近景视频](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/20261127T152143Z/RMUC2027-dart-sequence.mp4) · [红蓝回执](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/20261127T152143Z/summary.json) · [构建日志](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/sequence-visual/build-final.log) · [裁判测试](../../artifacts/verification/rmuc-dart-articulated-assets/coil-display/sequence-visual/referee-tests.log)
