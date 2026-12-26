# KTU 1.5.1 / 1501 性能预览 · 独立应用档

本预览是模块核心与原生接口的同版本差分，`module.prop` 和已签名 `com.ktwo.freqcap` 保持原样。旧 App 中“场景倍率叠加全局”的文案不适用于已迁移配置。

## 策略优先级

1. 关闭模式停止守护；游戏或黑名单只撤销自己的上限。系统更低的外部限制、温控、最低频与读回保护优先。不开启新的硬件控制开关。
2. 启用场景并确认应用分类时，取对应 `APP_CAP_*`，不用全局 CPU 或 GPU 百分比再乘一次或取更低值。应用目标既可以低于也可以高于全局。原来的应用页仍然用于**逐包选择类别**，不是每个包独立编辑五个数字。
3. `APP_CAP_MEDIA/SOCIAL/READING/MUSIC/NAV/CAMERA` 为五列逗号分隔的 1–100 整数，顺序 `BIG,MID2,MID,LITTLE,GPU`。CPU 用分类行 × 该分类滑条，100% 表示该分类原档；GPU 用分类行最后一列，仍由 `GPU_CAP_ENABLED` 总开关控制。CPU 按各簇频表最高值百分比向下取可用档，GPU 同样按可用表择档。百分比不是 MHz，也不是保证的实际运行频率。
4. 智能模式在独立档运行时不叠加普通全局动态限频或 EM 试降，仍保留持续高温保护。无分类、关闭场景或新格式行损坏回到全局；息屏沿用全局与息屏倍率。全局智能模式仍能按负载下调。未迁移的旧配置保留旧语义。

## 参数与升级

参考 `Mess1on/Soc-Freqcap@0d99abb78435d07b299b23caecefc2f517092162` 的 `adapt/*.conf`：27 款 SoC、28 个具体档（含 SM8750 七核）加通用档。全局用 `preset_bal_*`，视频、社交、阅读用 `cat_*` 的省电档。音乐复用阅读、导航用省电通用行、相机用所选全局档的初始快照，不随之后全局调节而变化。缺少的中间簇列仅为非典型拓扑插值补齐；双簇用 LITTLE/BIG，三簇使用 MID，四簇额外使用 MID2。安装时选择并展开一份配置，运行时不遍历芯片参数文件。

首次升级识别原 1501 全局默认值，按键更新至本芯片均衡档；非默认手调值、模式、间隔、GPU 开关、息屏、应用列表、学习记录保留。不能区分手动选回原默认值与从未修改。旧六类倍率基准不同，首次迁移统一置为 100%，原文件存为 `powerd.conf.prev`，`powerd.conf.bak` 为新适配默认值。再次刷入有 `KTU_PROFILE` 的配置不重复迁移。操作恢复或手动切档前先另存 `.prev`，因为后续覆盖可能替换备份。

```sh
cd /data/adb/modules/powerd_freqcap
sh app/api.sh soc_profile balanced  # 只查询：ID 大 次大 中 小 GPU；缺失列为0
sh app/api.sh status               # 看 cap_scope、gpu_target_pct、cpu[].target_khz
```

手动调用 `sh app/api.sh soc_apply save` 或 `sh app/api.sh soc_apply balanced` 会重设全局和分类模板、六类倍率，并备份当前配置；不是只读查询。正常使用无需调用。若回退原核心，先保存迁移前 `.prev`，刷回原包后用原配置恢复，否则同名字段会被旧核心按旧倍率解释。不要同时启用多个写频守护。

## 构建验证

`make test` 包含应用优先级、智能温控和默认表烟测。提供匹配版本的参考目录后，可分别运行 `python3 tests/test_soc_profile.py /path/to/adapt` 和 `python3 tests/test_app_profiles.py /path/to/adapt`。跨芯片核对的是匹配和表值，不代表每种手机都完成实机测试。
