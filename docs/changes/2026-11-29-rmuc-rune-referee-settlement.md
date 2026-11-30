# RMUC 大小能量机关裁判结算复查

复查上轮 Windows 原生高台回执。红方大符在 20.410 仿真秒达到 1 组 2 次命中，22.415 秒采样到 `failed` 且组数和命中清零。之后重开同一尝试，再次达到 1 组 2 次命中。蓝方大符补测一度达到 2 组 2 次命中。双方最终在本轮尝试的 20 秒窗口结束后回到 `idle`。旧回执按约一秒采样，记录了失败与重开，缺少区分错靶和首靶超时的逐事件数据。 [上轮红方](../../artifacts/verification/rmuc-rune-diagnostics-20261129/fixed-red-large/receipt.json) · [上轮蓝方补测](../../artifacts/verification/rmuc-rune-diagnostics-20261129/fixed-blue-large-facing60/receipt.json)

现有 RMSim 小符每次有效命中推进一组，五组结算。大符每组同时点亮两块，首靶有效后保留另一块供补打。第二靶有效时推进下一组，等待期结束也可推进下一组。五组完成即结算，五组都补打才满 10 次命中。增加双队的规则回归，验证每组只发生一次有效命中时，两队都可在五组后结算，期间首靶命中保留余靶。

## Windows 复测方法

运行 `python -B tests/referee/verify_rune_lifecycle_windows.py --team red --central-highland`，蓝方用 `--team blue`。新增参数复用已有红蓝镜像高台出生测试位，命中由 RMSim 开发生命周期探针提供，裁判、场内灯效和 MQTT 裁判状态参与验收。该测试覆盖结算和增益到期熄灯。自动视觉、云台锁定和发射链路的最近实测仍为[上轮高台回执](2026-11-29-rmuc-rune-vision-observation-timing.md)。

独立规则检查用 MSVC x64 编译 `cl.exe /nologo /std:c++17 /EHsc /utf-8 /I unreal/RMSim/Source/RMSim tests/referee/rmuc_rune_rules_test.cpp`，编译及执行退出码为 0。首次受限环境因 `tasklist.exe` 返回 1 在 UE 启动前中止。 [规则编译记录](../../artifacts/verification/rmuc-rune-referee-20261129/rules-final.log) · [启动失败记录](../../artifacts/verification/rmuc-rune-referee-20261129/sandbox-startup.txt)

| 高台出生测试位 | 小符裁判结算 | 大符裁判结算 | 原生回执 |
| --- | --- | --- | --- |
| 红方 | 5 组、5 次命中 | 5 组、10 次命中 | [红方](../../artifacts/unreal/rmuc-rune-lifecycle-20261129T084851Z/receipt.json) |
| 蓝方 | 5 组、5 次命中 | 5 组、10 次命中 | [蓝方](../../artifacts/unreal/rmuc-rune-lifecycle-20261129T085120Z/receipt.json) |

两侧原生探针均退出 0。两种模式在增益期结束后均回到未激活，客户端计数归零。 [退出码记录](../../artifacts/verification/rmuc-rune-referee-20261129/native-exits.json)

本轮仅修改测试。两侧使用的 `UnrealEditor-RMSim.dll` SHA-256 为 `3f4a5bff0465e4cd74ba8912c5c989917494c75618bb803039a0d75b98a84317`。规则头文件 SHA-256 为 `4f5f6656815c9b62d14d6203a7c1f6cf26fbafabb46212da3cdc7ab739e474eb`。
