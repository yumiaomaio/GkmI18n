#pragma once

#include <atomic>
#include <format>
#include <string>
#include <string_view>

namespace GakumasLocal::EngineLog {
    // Matches GkmPluginLogLevel values (0=DEBUG, 1=INFO, 2=WARN, 3=ERROR).
    enum class Level : int {
        Debug = 0,
        Info = 1,
        Warn = 2,
        Error = 3,
    };

    using Sink = void (*)(int level, std::string_view message);

    namespace detail {
        inline void NoOpSink(int, std::string_view) noexcept {}
        inline std::atomic<Sink> activeSink{&NoOpSink};
    }

    inline void SetSink(Sink sink) noexcept {
        detail::activeSink.store(sink ? sink : &detail::NoOpSink, std::memory_order_release);
    }

    inline Sink GetSink() noexcept {
        return detail::activeSink.load(std::memory_order_acquire);
    }

    inline void Write(int level, std::string_view message) {
        const auto sink = detail::activeSink.load(std::memory_order_acquire);
        if (sink) sink(level, message);
    }

    inline void Write(Level level, std::string_view message) {
        Write(static_cast<int>(level), message);
    }

    template <typename... Args>
    inline void WriteFmt(Level level, std::format_string<Args...> fmt, Args&&... args) {
        try {
            const std::string text = std::format(fmt, std::forward<Args>(args)...);
            Write(level, text);
        } catch (...) {
            Write(level, fmt.get());
        }
    }

    inline void Debug(std::string_view message) { Write(Level::Debug, message); }
    inline void Info(std::string_view message) { Write(Level::Info, message); }
    inline void Warn(std::string_view message) { Write(Level::Warn, message); }
    inline void Error(std::string_view message) { Write(Level::Error, message); }

    template <typename... Args>
    inline void DebugFmt(std::format_string<Args...> fmt, Args&&... args) {
        WriteFmt(Level::Debug, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void InfoFmt(std::format_string<Args...> fmt, Args&&... args) {
        WriteFmt(Level::Info, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void WarnFmt(std::format_string<Args...> fmt, Args&&... args) {
        WriteFmt(Level::Warn, fmt, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void ErrorFmt(std::format_string<Args...> fmt, Args&&... args) {
        WriteFmt(Level::Error, fmt, std::forward<Args>(args)...);
    }
}
