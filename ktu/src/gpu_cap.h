#ifndef GPU_CAP_H
#define GPU_CAP_H

#include <stddef.h>

#define GPU_CAP_MAX_FREQS 128
#define GPU_CAP_PATH_SIZE 4096
#define GPU_CAP_CONTEXT_SIZE 256

/* backend 为 "devfreq"、"kgsl" 或 "none"；所有公开频率均为 Hz。 */
struct gpu_cap {
    const char *backend;
    unsigned long max_hz; /* 探测时的实读上限（不是频率表顶档） */
    unsigned long frequencies_hz[GPU_CAP_MAX_FREQS]; /* 升序，无重复 */
    size_t frequency_count;

    /* 以下为内部状态。调用顺序：probe -> init -> update/read。 */
    char max_path[GPU_CAP_PATH_SIZE], min_path[GPU_CAP_PATH_SIZE];
    char current_path[GPU_CAP_PATH_SIZE], thermal_path[GPU_CAP_PATH_SIZE];
    char ledger_path[GPU_CAP_PATH_SIZE], boot_id[37];
    char context[GPU_CAP_CONTEXT_SIZE];
    unsigned long baseline_hz, owned_hz, proposed_hz;
    const char *state;
    /* Diagnostics never confer ownership or change the restore baseline. */
    const char *reason;
    unsigned long target_hz;
    int io_error;
    int initialized, phase, yielded, context_set;
    /* Selected only on validated KGSL/GMU devices. One writer, two observations. */
    int clock_axis;
    char peer_path[GPU_CAP_PATH_SIZE];
};

struct gpu_cap_reading {
    /* floor: 触及最低频且未持有 KTU 上限；active: 持有满足目标且生效的上限
     * （可等于最低档）；pending: 保留但尚不能确认目标已生效，或写入待确认。 */
    const char *state;
    unsigned long current_hz; /* 0: 无 cur 节点或读不到 */
    unsigned long cap_hz; /* GMU 综合上限，不可用时回退节点上限；0 表示未知 */
    unsigned long node_hz, min_hz, thermal_hz, gmu_hz;
    unsigned long peer_hz; /* KGSL independent performance cap in clock mode */
    const char *reason;
    int io_error;
};

/* Zero when the percent has no reachable OPP. */
unsigned long gpu_cap_pct_opp(const struct gpu_cap *gpu, int pct);

/* 返回 0: 支持并填充表，-1: 无可用后端。只读，不触碰账本。 */
int gpu_cap_probe(struct gpu_cap *gpu);
/* 只读账本，不重置探测；0: 初始化成功，-1: 拒绝写入或暂不可用。 */
int gpu_cap_init(struct gpu_cap *gpu, const char *ledger_path, const char *boot_id);
/* After init, opt into a verified GMU-backed KGSL Max. 1=selected,
 * 0=keep the independent axis, -1=journal/identity failure, don't write. */
int gpu_cap_select_visible(struct gpu_cap *gpu);
/* 仅单个 daemon 所有者串行调用。enable=0 请求恢复；pct 合法范围 1..100。
 * context 为稳定的策略身份（< GPU_CAP_CONTEXT_SIZE 字节），不应包含随轮询变化的值。
 * 返回 1: 确认 sysfs 写入，0: 未写，-1: 写入/恢复或账本未确认。 */
int gpu_cap_update(struct gpu_cap *gpu, int enable, int pct, const char *context);
/* 同样的账本、回读、温控、外部让步和最低频保护，但目标以 Hz 指定。
 * 目标会向下吸附到频率表中的实际 OPP；0 仍表示没有可达的自定义目标，
 * 不会被当作恢复请求。enable=0 时 hz 被忽略并恢复原始上限。 */
int gpu_cap_update_hz(struct gpu_cap *gpu, int enable, unsigned long hz, const char *context);
struct gpu_cap_reading gpu_cap_read(const struct gpu_cap *gpu);

#endif
