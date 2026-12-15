/* smartp_arena.h —— 对 WarpPlugin_RunArena 的薄封装。
 *
 * 快照/写回都只构造记录、解释 64 个本地句柄，不碰 il2cpp 内部结构；
 * 字段/方法解析仍由 WarpHook 完成。
 */
#pragma once

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "warp_plugin_api.h"

namespace smartp {

class Arena {
public:
    using Runner = int (*)(const WarpPluginArenaRec *, int, uint64_t *, int *);

    static void SetRunner(Runner runner) { runner_ref() = runner; }
    static void SetReadRunner(Runner runner) { read_ref() = runner; }

    explicit Arena(bool read_only = false) : read_only_(read_only) { reset(); }

    void reset() {
        recs_.clear();
        std::memset(handles_, 0, sizeof(handles_));
        failed_ = 0;
    }

    long runs() const { return runs_; }
    long records() const { return records_; }

    void add(uint16_t op, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
             uint32_t d = 0, const char *text = "") {
        ++records_;
        WarpPluginArenaRec rec;
        std::memset(&rec, 0, sizeof(rec));
        rec.op = op;
        rec.a = a;
        rec.b = b;
        rec.c = c;
        rec.d = d;
        if (text && *text)
            std::snprintf(rec.text, sizeof(rec.text), "%s", text);
        recs_.push_back(rec);
    }

    void addf(uint16_t op, uint32_t a, uint32_t b, const char *fmt, ...) {
        char text[248];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(text, sizeof(text), fmt, ap);
        va_end(ap);
        add(op, a, b, 0, 0, text);
    }

    /* 执行整串记录；返回 false 表示宿主侧失败（不是单条记录失败）。 */
    bool run() {
        ++runs_;
        Runner runner = read_only_ ? read_ref() : runner_ref();
        if (!runner || recs_.empty())
            return false;
        failed_ = 0;
        int rc = runner(recs_.data(), (int)recs_.size(), handles_, &failed_);
        return rc == 0;
    }

    uint64_t h(int index) const {
        return (index >= 0 && index < WARP_PLUGIN_ARENA_HANDLES)
                   ? handles_[index]
                   : 0;
    }

    int failed() const { return failed_; }

private:
    static Runner &runner_ref() {
        static Runner runner = nullptr;
        return runner;
    }

    static Runner &read_ref() {
        static Runner runner = nullptr;
        return runner;
    }

    std::vector<WarpPluginArenaRec> recs_;
    uint64_t handles_[WARP_PLUGIN_ARENA_HANDLES];
    int failed_ = 0;
    bool read_only_ = false;
    long runs_ = 0;
    long records_ = 0;
};

/* 与 Python 侧完全一致的小工具。 */
inline uint32_t low32(uint64_t raw) { return (uint32_t)(raw & 0xFFFFFFFFu); }

inline int32_t signed32(uint64_t raw) {
    uint32_t v = low32(raw);
    return (v >= 0x80000000u) ? (int32_t)(v - 0x100000000ull) : (int32_t)v;
}

inline uint32_t decode_obscured(uint64_t raw) {
    return (uint32_t)((raw >> 32) ^ (raw & 0xFFFFFFFFu));
}

/* UnitSinModel._skillId 的 8 字节读取：低 32=_skillId，高 32=_sinoption。 */
struct SinInfo {
    uint32_t id;
    uint32_t option;
};

inline SinInfo sin_info(uint64_t raw) {
    return {(uint32_t)(raw & 0xFFFFFFFFu), (uint32_t)((raw >> 32) & 0xFFFFFFFFu)};
}

}  // namespace smartp
