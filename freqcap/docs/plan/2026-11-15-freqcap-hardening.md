# 规划：freqcap App 状态可信度与写入确认加固

> 日期：2026-11-15
> 适用工程：`/root/freqcap`（`com.ktwo.freqcap`，Compose + powerd_freqcap 模块）
> 方法：按 `to-spec` / `to-tickets` 的本地模式写规格与票；执行时用 `implement` + `tdd`，收尾用 `code-review` 自查。
> 说明：本工程不是 git 仓库，也没有配置 issue tracker，因此票以本地 Markdown 记录，不发布到远端。

---

## 1. Problem Statement

用户在使用 App 时会遇到三类「看起来正常、其实不可信」的状态：

1. **状态过期仍被当成实时**：`refreshStatusOnce()` 失败时静默保留上一次 `Status`，界面继续显示“限频中”，没有任何时间或过期标记。
2. **写入只判 `ERR:`，不回读**：`conf_set` 返回成功就认为生效，但后端会对 `AUX_UP/AUX_DOWN` 做交叉校验、对范围做钳制；前端随后乐观更新 `_conf`，显示值可能与实际配置不一致。
3. **切换引擎超时后没有回滚**：`engine_set` 失败或 20 秒内没等到 `running == target` 时，只提示“请稍后刷新”，用户可能停留在“引擎未起、节点未恢复”的中间态。

另外，首页每次刷新用两条 `su -c`（`status` + `log`），启动阶段容易和配置/名单请求互相挤占 root 通道。

## 2. Solution

在不改动模块（`powerd_freqcap`）和现有 API 协议的前提下，只改 App 侧：

- 给状态加**新鲜度**：记录最近一次成功时间，12 秒内算新鲜；失败但未超窗保持“新鲜”，超窗标“已过期”，从未成功标“未知”。UI 在状态标签和页脚显示。
- 给写入加**回读**：整批写完后重新 `conf_get`，以后端返回值为准更新界面；后端调整过的键明确提示。
- 给引擎切换加**回滚**：记录切换前引擎，超时或失败时尝试切回，并区分“已回滚/回滚失败”。
- 合并 `status` + `log` 为**一次 su 调用**，保留单条调用的降级路径。
- 把若晴 V11.14 的可参考参数整理成文档，作为后续模块侧调参依据（不改代码）。

## 3. User Stories

1. 作为用户，我希望状态标签能区分“实时 / 已过期 / 未知”，这样我不会把旧状态当成当前状态。
2. 作为用户，我希望断连超过 12 秒后界面明确提示“数据已过期”，而不是继续显示“限频中”。
3. 作为用户，我希望保存配置后看到的是后端实际保存的值，而不是我刚才输入的理想值。
4. 作为用户，当后端调整了我填的值（例如 `AUX_DOWN` 被压低），我希望看到具体哪个键被改成了什么。
5. 作为用户，当回读失败时，我希望提示“已写入但未确认”，而不是直接说“保存成功”。
6. 作为用户，我希望切换引擎超时后能自动回到原来的引擎，而不是停在一个不可用的状态。
7. 作为用户，我希望回滚失败时看到明确提示，并知道需要手动再选一次。
8. 作为用户，我希望首页刷新更快、更少占用 root 通道，尤其是在启动阶段。
9. 作为用户，我希望日志和状态来自同一次采样，避免“状态是新的、日志是旧的”这类错位。
10. 作为维护者，我希望这些行为有 JVM 单测覆盖，不依赖真机即可验证新鲜度边界。
11. 作为维护者，我希望规划文档记录“哪些参数参考了若晴、为什么”，避免以后重复调研。
12. 作为维护者，我希望本次改动不触碰模块脚本和二进制引擎，降低回归风险。

## 4. Implementation Decisions

- **新鲜度是 App 侧概念**：不假设后端一定提供 `seq/ts`；成功时记录 `SystemClock.elapsedRealtime()`，12 秒窗口可配置为常量。若后端将来提供 `seq/stseq` 或 `ts`，解析后仅用于展示/诊断，不作为唯一判据。
- **新鲜度三态**：`Unknown`（从未成功）、`Fresh`（最近成功 ≤12 s）、`Stale`（>12 s 未成功）。`alive=false` 仍是 `Fresh` 数据，只是引擎未运行，二者不能混为一谈。
- **写入回读以整批为准**：单键回读无法覆盖 `AUX_UP/AUX_DOWN` 的交叉校验，因此 `conf_set` 批量写完后统一 `conf_get`。
- **回读失败不算保存成功**：保留编辑态（`_orig` 不更新），提示“已写入但回读失败”，让用户可重试或刷新。
- **后端钳制要可见**：回读后对比写入前后的值，列出被调整的键；界面以后端值为准。
- **引擎回滚只做一次**：避免在坏引擎上反复切换；回滚后再 `engine_get` 一次确认，失败则提示手动处理。
- **批量读取用现有 `moduleShell`**：一次 `su -c` 内顺序执行 `api.sh status` 与 `api.sh log N`，用固定分隔符切分；解析失败自动降级为两次单独调用。
- **不改 API 协议**：不新增 `api.sh` 子命令，不要求模块升级；`conf_get`、`engine_get`、`engine_set` 保持原语义。
- **测试只覆盖纯逻辑**：`Status` 解析与新鲜度判定放在无 Android 依赖的对象里，用 JUnit 跑 JVM 单测；`AppVm`/Compose 不做单测，靠编译与手工路径验证。

### 4.1 涉及模块

| 模块 | 改动 |
|---|---|
| `data/Models.kt` | `Status` 增加可选 `seq/ts`；新增 `Freshness` 与 `StatusFreshness` 纯函数 |
| `data/Api.kt` | 新增 `statusAndLog()`；保留原有单条方法 |
| `ui/AppVm.kt` | 状态新鲜度流；写入回读；引擎回滚；首页/自动刷新改用合并读取 |
| `ui/screens/HomeScreen.kt` | 状态标签/页脚显示新鲜度 |
| `util/Fmt.kt` | 状态文案支持“已过期/未知” |
| `app/build.gradle.kts` | 增加 JUnit 测试依赖 |
| `docs/reference/` | 若晴参数参考（仅文档） |

## 5. 任务分解（tracer bullets）

### T1 状态新鲜度 — ✅ 已完成

**交付**：状态标签能显示“实时/已过期/未知”，页脚显示“上次刷新 + 数据年龄”；断连 12 秒后自动转“已过期”。

**Blocked by**：无。

**验收**

- [ ] 首次进入、尚未成功读取时显示“未知”。
- [ ] 成功读取后 12 秒内显示“实时”，`alive=false` 仍算实时。
- [ ] 连续失败超过 12 秒显示“已过期”，并保留最后一次状态内容。
- [ ] 单测覆盖 0/11.9/12/12.1 秒边界与“从未成功”。

### T2 写入回读 — ✅ 已完成

**交付**：保存配置、切换限频模式后，界面以后端 `conf_get` 的值为准；被后端调整的键有明确提示；回读失败不冒充成功。

**Blocked by**：无（可与 T1 并行）。

**验收**

- [ ] `saveConf()` 写完一批后执行一次 `conf_get`，`_conf/_orig` 更新为回读值。
- [ ] 回读值与提交值不同的键被列出（最多显示 3 个，其余省略）。
- [ ] 回读失败时提示“已写入但回读失败”，且 `_orig` 不更新（保留脏标记）。
- [ ] `applyLimitMode()` 同样回读，并确认 `LIMIT_MODE` 已生效。

### T3 引擎切换回滚 — ✅ 已完成

**交付**：`engine_set` 失败或 20 秒未就绪时自动切回原引擎，并提示结果。

**Blocked by**：T2（复用回读/错误提示风格，非硬依赖，可并行）。

**验收**

- [ ] 记录切换前 `running`（为空则用 `engine`）。
- [ ] 失败/超时后调用一次 `engine_set(previous)`。
- [ ] 回滚成功提示“已回滚到 X 引擎”；失败提示“回滚失败，请手动选择”。
- [ ] 回滚后刷新 `engine_get`，`_engineBusy` 必然复位。

### T4 状态 + 日志合并读取 — ✅ 已完成

**交付**：首页刷新和自动刷新用一次 `su` 同时取 `status` 与 `log`，失败自动降级。

**Blocked by**：T1（需要 `markStatus` 统一入口）。

**验收**

- [ ] `Api.statusAndLog()` 在单次 `moduleShell` 内执行两条 `api.sh`。
- [ ] 分隔符缺失/任一段 `ERR:` 时抛错，调用方降级为两次单独调用。
- [ ] 首页“刷新”、3 秒自动刷新、5 秒自动刷新都走合并路径。
- [ ] 日志行数逻辑（≥500 行时隔次读取）保持不变。

### T5 若晴参数参考文档 — ✅ 已完成

**交付**：`docs/reference/ruoqing-tuning-notes.md`，记录可参考的阈值/时间常数/名单特征与不可直接照搬的原因。

**Blocked by**：无。

**验收**

- [ ] 参数表带来源（help/changelog/asset）。
- [ ] 明确标注“绝对 MHz 不可 1:1 映射到百分比模型”。
- [ ] 不复制若晴的帮助文案原文，只保留事实性参数与结论。

### T6 单测与构建 — ✅ 已完成

**交付**：JUnit 单测 + `:app:compileDebugKotlin` 通过；必要时 `assembleDebug`。

**Blocked by**：T1、T2、T3、T4。

**验收**

- [ ] 新增测试可在 JVM 运行，不依赖 Android 设备。
- [ ] 编译无新增 warning/error（既有 warning 不计）。
- [ ] 构建日志与改动摘要写入交付说明。

## 6. Testing Decisions

- 好测试只验证外部行为：给定输入 JSON/时间，输出 `Status`/`Freshness`；不断言私有实现。
- 覆盖：缺字段、空 JSON、异常 JSON、`seq/stseq` 兼容、`ts` 兼容、12 秒边界。
- 不测：`Shell` 的进程行为（需要 root）、`AppVm`（依赖 Android/Compose）、`api.sh`（不在本仓库）。
- 手工验证路径：首页冷启动 → 断网/停守护 → 观察 12 秒后标签；保存一个会被后端钳制的配置（如 `AUX_DOWN` 接近 `AUX_UP`）→ 观察提示。

## 7. Out of Scope

- 模块侧 `powerd`/`api.sh` 的冷启动、排除 CPU0、核数上限、线程亲和等改动。
- 316 条游戏名单的自动导入/合并（本次只做参考文档，不做写名单）。
- 每应用 4 档模式、cpuset/uclamp/刷新率/唤醒锁等新功能。
- UI 视觉改版；只加必要的状态文案。

## 8. Risks & Rollback

| 风险 | 处理 |
|---|---|
| 后端 `conf_get` 较慢，保存后多一次 root 往返 | 只在批量保存/模式切换后调用；失败不阻塞界面 |
| `statusAndLog` 分隔符与日志内容冲突 | 使用带随机后缀的分隔符；解析失败自动降级 |
| 回滚时旧引擎也不可用 | 只回滚一次，失败明确提示手动选择 |
| 新鲜度窗口与模块实际停写策略不一致 | 12 秒常量集中在 `StatusFreshness`，后续可调 |

回滚方式：本次改动集中在 App 层 4 个文件 + 1 个构建文件；如出现问题，按本文档“涉及模块”表逐文件还原即可，不影响模块与配置。

## 9. 参考

- 若晴 V11.14 逆向材料：`/root/rq_src/docs/07-源码精读与复核.md`
- 本次参数摘录：`docs/reference/ruoqing-tuning-notes.md`（T5 产出）
- 现有工程约定：`Shell.api()` 的 `ERR:` 前缀、`AppVm` 的 `StateFlow` + `runCatching` 风格、Compose 页面只读 `StateFlow`。


---

## 10. 执行记录（2026-11-15）

| 票 | 结果 | 落地位置 |
|---|---|---|
| T1 | 完成 | `data/Models.kt`（`Freshness` / `StatusFreshness` / `Status.seq,ts`）；`ui/AppVm.kt`（`statusFreshness`、`statusAgeSec`、`markStatus*`、`startPolling` 回前台判龄）；`ui/screens/HomeScreen.kt`（标签与页脚） |
| T2 | 完成 | `ui/AppVm.kt`（`reconcileConf`、`saveConf`、`applyLimitMode`） |
| T3 | 完成 | `ui/AppVm.kt`（`setEngine` 记录 previous、`rollbackEngine`、超时/失败提示） |
| T4 | 完成 | `data/Api.kt`（`statusAndLog`）；`ui/AppVm.kt`（`refreshHome`、`setAutoRefresh` 走合并读取，失败降级） |
| T5 | 完成 | `docs/reference/ruoqing-tuning-notes.md` |
| T6 | 完成 | `app/build.gradle.kts` 测试依赖；`app/src/test/.../StatusFreshnessTest.kt`、`StatusParseTest.kt` |

### 验证结果

- `:app:testDebugUnitTest`：**12 个测试全部通过**（Freshness 7 + Parse 5），0 失败。
- `:app:assembleDebug`：成功；产物 `app/build/outputs/apk/debug/app-debug.apk`，29,548,493 B，sha256 `6401d6e6…031a9`。
- `:app:compileReleaseKotlin`：成功；仅保留原有 warning，无新增 error。
- 未做真机验证（沙箱无设备）：标签配色、断连 12 秒转“过期”、保存后被钳制的提示，需要在真机上按第 6 节“手工验证路径”走一遍。

### 偏差与备注

- 工程不是 git 仓库、未配置 issue tracker：票只落在本文档，未发布远端；`code-review` 改为人工两轴自查（标准/规格）+ 编译与单测验证，未使用并行子代理。
- 模块侧（`powerd_freqcap` / `api.sh`）不在本仓库，冷启动、排除 CPU0、核数上限等未执行，保持 Out of Scope。
- 执行过程中文件编辑工具两次产生“重复尾段”，已按字节截断修复；最终以 Kotlin 编译、Release 编译、单测三项作为完整性校验。


---

## 11. 后续（需要 `powerd_freqcap` 模块仓库，本次未执行）

| 项 | 目标 | 若晴参考值 |
|---|---|---|
| 冷启动窗口 | 应用启动后 ≤3 s 限上限，结束自动退出 | 80%/70% 起，+5%/400–700 ms |
| 负载口径 | AUX/FAS 的最忙核判断排除 CPU0 | 三风格、冷启动、上限均排除 |
| 需求模型 | 由“固定阈值步进”升级为“当前频率 × 负载 + 余量” | 余量 200/170/130/100/80 MHz，500 ms 降档确认 |
| 核数上限（可选） | 低载收 4/5 核，滑动/饱和放 6 | 35%/50%/60%/80% 阈值，core_ctl 上限 |
| 上限合成 | 明确“多层取 min”并在 `status` 暴露是哪一层在压 | 不相乘 |

这些都需要改模块脚本/二进制，建议单独开一份 spec；参数细节见 `docs/reference/ruoqing-tuning-notes.md`。
