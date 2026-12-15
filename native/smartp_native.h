/* smartp_native.h —— SmartP DLL 与 Python 面板共用的共享内存契约。
 *
 * 只放「面板需要知道的状态」和「DLL 需要知道的开关/权重」。规则文件、
 * 引擎路径都从 DLL 自己所在目录推导，不走共享内存传长路径。
 *
 * 结构体必须与 addons/SmartP/scr.py 里的 ctypes.Structure 逐字段一致。
 */
#pragma once

#include <stdint.h>

#define SMARTP_MAGIC 0x50544D53u /* "SMTP" */

/* 面板展示用的粗粒度状态。 */
enum SmartPStatus {
    SMARTP_STATUS_OFFLINE = 0,   /* 总开关关闭 / 未连接 */
    SMARTP_STATUS_WAITING = 1,   /* 等待 WarpHook 就绪 */
    SMARTP_STATUS_READY = 2,     /* 已连接，等待指令阶段 */
    SMARTP_STATUS_RUNNING = 3,   /* 正在读快照/调用引擎/写回 */
    SMARTP_STATUS_APPLIED = 4,   /* 上一回合已接管 */
    SMARTP_STATUS_NO_ACTIVE = 5, /* 按了 P 但不在指令阶段 */
    SMARTP_STATUS_FAILED = 6,    /* 接管失败（见 last_error） */
    SMARTP_STATUS_ERROR = 7,     /* 运行时错误 */
};

/* last_error 取值；0 表示没有错误。 */
enum SmartPError {
    SMARTP_ERR_NONE = 0,
    SMARTP_ERR_NO_SHM = 1,
    SMARTP_ERR_HOST_NOT_READY = 2,
    SMARTP_ERR_ARENA_FAILED = 3,
    SMARTP_ERR_ENGINE_MISSING = 4,
    SMARTP_ERR_ENGINE_FAILED = 5,
    SMARTP_ERR_PLAN_INVALID = 6,
    SMARTP_ERR_WRITEBACK_FAILED = 7,
    SMARTP_ERR_HOOK_FAILED = 8,
};

#pragma pack(push, 4)
typedef struct SmartPConfig {
    int32_t magic;               /* 0  */
    int32_t enabled;             /* 4  总开关 */
    int32_t auto_battle;         /* 8  自动战斗 */
    int32_t debug;               /* 12 开发调试 */
    int32_t hooked;              /* 16 DLL 已注册 tick + P 钩子 */
    int32_t status;              /* 20 SmartPStatus */
    int32_t last_error;          /* 24 SmartPError */
    int32_t p_hits;              /* 28 P 键累计命中 */
    int32_t last_round;          /* 32 上次接管的回合 */
    int32_t applied;             /* 36 */
    int32_t skipped;             /* 40 */
    int32_t failed;              /* 44 */
    int32_t slot_count;          /* 48 */
    int32_t unit_count;          /* 52 */
    int32_t command_active;      /* 56 0/1 */
    int32_t busy;                /* 60 0/1 */
    float index_target_weight;   /* 64 */
    float marked_skill_weight;   /* 68 */
    int32_t tick_count;          /* 72 */
    int32_t arena_ready;         /* 76 WarpPlugin_RunArena 可用 */
    int32_t request_seq;         /* 80 面板「立即执行」序号 */
    int32_t request_ack;         /* 84 */
    int32_t heartbeat;           /* 88 WarpHook Service 心跳 */
    int32_t last_ms;             /* 92 上次接管耗时 */
    char message[192];           /* 96 最后一条人类可读状态 */
} SmartPConfig;
#pragma pack(pop)

#define SMARTP_CONFIG_SIZE ((int)sizeof(SmartPConfig))

#ifdef __cplusplus
static_assert(sizeof(SmartPConfig) == 288, "SmartPConfig 布局必须与 Python 一致");
#endif
