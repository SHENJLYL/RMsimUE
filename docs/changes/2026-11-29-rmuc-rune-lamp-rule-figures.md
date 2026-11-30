# RMUC 2027 红蓝能量机关灯效

按 RMUC 2027 规则 V1.0.0 印刷页 99–101、图 5-18 至图 5-22 修订。核对的本地规则 PDF SHA-256 为 `9e2eed9295536c6fd547b62d634df1d5e70a2e1e2250e5dff3521d557e5d54be`。待击灯采用 Ø70、Ø150、Ø270 mm 三环，灯带宽 20 mm。四条径向标记按 Ø300 mm 靶面、35 mm 外缘宽度、100 mm 向内长度和 7° 收窄构造。红蓝共用图形。 [规则发布页](https://bbs.robomaster.com/wiki/20204847/1969149?source=7)

| 阶段 | 可见灯效 |
| --- | --- |
| 未激活及到期 | 灯臂与靶面熄灭，轴心标志回到中性色 |
| 小符待击 | 单靶三环和四条标记常亮，中轴箭头由内向外流动 |
| 小符命中后 | 已命中灯臂的两条外沿和中轴全亮，已命中靶面亮外圈，新待击靶显示流动箭头 |
| 大符待击及首靶命中 | 两块待击靶各显示三环和箭头，首靶命中后撤去其待击图案，剩余一块待击靶保留提示 |
| 大符下一组 | 新一组两靶显示提示，进度灯从轴心一侧随完成组数延伸，保留待击靶的独立箭头 |
| 组间及失败重置 | 靶面和灯臂熄灭，继续使用现有裁判的下一组与重置时序 |
| 激活成功 | 五条完整灯臂和面板护框发光，五个靶面各亮小中心环 |

已命中小符的两条灯臂导轨沿源转子 CAD 的正面截面布置，成功态沿用 CAD 发光轮廓。待击图案去除整面呼吸，保留箭头沿中轴流动。蓝方使用明亮青蓝，红方使用同形红灯。官方图未给画面 RGB 值或箭头流动速度，配光以本场实拍可辨性核对，箭头沿用 0.68 s 周期。

## Windows 原生对照

`python -B tests/referee/verify_rune_lamps_windows.py <输出目录> --team <blue|red>` 分两面运行。蓝方 33 张、红方 31 张实拍均通过区域检查，各含 14 张阶段画面与 17 帧箭头周期，蓝方另有 2 张同机位配光 A/B。箭头亮度的径向加权位置在选定运动区间由 0.32 移向 0.63。实拍模块 SHA-256 为 `82e009ced32f5ea89c31cd0d8033173e42d8cbe5738a851a37dc990616a06163`，两个原生拍摄进程均退出 0。 [实拍图集与动图](../../artifacts/verification/rmuc-rune-lamp-ab-20261129/index.html) · [蓝方回执](../../artifacts/verification/rmuc-rune-lamp-ab-20261129/blue-final/receipt.json) · [红方回执](../../artifacts/verification/rmuc-rune-lamp-ab-20261129/red-final/receipt.json)

配光 A/B 共用机位、角度、曝光和图案。旧配光取呼吸低谷，两个待击靶面的 8 位亮度 P95 分别为 14.5 和 13.6，新配光均为 103.1。取样位置和系数见回执。 [像素亮度](../../artifacts/verification/rmuc-rune-lamp-ab-20261129/brightness.json)

`python -B tests/referee/verify_rune_lifecycle_windows.py` 退出 0。蓝方小符、大符各完成五组，组间灯臂和靶面熄灭实测最大均为 100 ms。成功灯效与 45 s、60 s 到期熄灯均核对。首轮回执保留了裁判结算当帧读取到更新前视觉的失败，重跑在渲染更新后检查成功区域。重跑模块 SHA-256 为 `8075655b552e100ee6a3a0b91ee2857c8b8562d6874ebc849d81514dd20b7ae6`，两版的生产灯效相同。验收覆盖 Windows 渲染及蓝方完整生命周期。 [首次失败](../../artifacts/unreal/rmuc-rune-lifecycle-20261129T062654Z/receipt.json) · [完整生命周期](../../artifacts/unreal/rmuc-rune-lifecycle-20261129T063514Z/receipt.json)
