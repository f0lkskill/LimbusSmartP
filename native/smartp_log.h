/* smartp_log.h —— 极简日志出口。
 *
 * DLL 不自己创建日志文件：宿主把收到的文本写进共享内存 message 字段，
 * 面板/启动器需要时再读。开发调试下同时走 OutputDebugString。
 */
#pragma once

#include <cstdarg>
#include <cstdio>

namespace smartp {

using LogSink = void (*)(const char *text);

inline LogSink &LogSinkRef() {
    static LogSink sink = nullptr;
    return sink;
}

inline void SetLogSink(LogSink sink) { LogSinkRef() = sink; }

inline void Log(const char *text) {
    if (LogSinkRef() && text)
        LogSinkRef()(text);
}

inline void Logf(const char *fmt, ...) {
    if (!LogSinkRef())
        return;
    char buffer[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    LogSinkRef()(buffer);
}

}  // namespace smartp
