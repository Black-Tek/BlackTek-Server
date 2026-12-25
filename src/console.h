/**
 * BlackTek Server Engine
 * https://github.com/Black-Tek/BlackTek-Server
 *
 * ============================================================================
 * COPYRIGHT & ATTRIBUTION NOTICE
 * ============================================================================
 *
 * Copyright (C) 2024-2026 BlackTek (Author: Codinablack)
 *
 * This file is an original BlackTek contribution, created since this project's
 * inception, and contains no code inherited from The Forgotten Server.
 * It is licensed solely under the MIT License (see the licensing/License file
 * in the project root for the full text).
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fmt/chrono.h>
#include <fmt/color.h>
#include <fmt/core.h>
#include <fmt/format.h>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <print>
#include <source_location>
#include <string>
#include <thread>
#include <toml++/toml.h>
#include <type_traits>
#include <utility>

namespace BlackTek::Console
{
    enum class MessageType : uint8_t
    {
        Print,
        Log,
        LogAndPrint,
        StyledPrint,
        LogAndStyledPrint,
        DebugPrint,
        DebugLog,
        DebugLogAndPrint
    };

    enum class LogLevel : uint8_t
    {
        Trace,
        Debug,
        Info,
        Warning,
        Error,
        Fatal
    };

    enum class ChannelType : uint8_t
    {
        System,
        Network,
        Database,
        Combat,
        Script,
        Map,
        Player,
        Admin,
        Security,
        COUNT
    };

    inline constexpr size_t CHANNEL_COUNT = static_cast<size_t>(ChannelType::COUNT);

    struct ChannelMeta
    {
        ChannelType type;
        std::string_view key;   // lowercase identifier used for the per-channel log directory and config table
        std::string_view label; // padded uppercase label used in structured log lines
    };

    inline constexpr std::array<ChannelMeta, CHANNEL_COUNT> CHANNEL_TABLE
    {{
        { ChannelType::System,   "system",   "SYSTEM " },
        { ChannelType::Network,  "network",  "NETWORK" },
        { ChannelType::Database, "database", "DATABASE" },
        { ChannelType::Combat,   "combat",   "COMBAT " },
        { ChannelType::Script,   "script",   "SCRIPT " },
        { ChannelType::Map,      "map",      "MAP    " },
        { ChannelType::Player,   "player",   "PLAYER " },
        { ChannelType::Admin,    "admin",    "ADMIN  " },
        { ChannelType::Security, "security", "SECURITY" },
    }};

    struct Message
    {
        using Style = fmt::text_style;

        std::string text;
        std::optional<Style> secondary_style{};
        Style primary_style{};
        MessageType msg_type{MessageType::Print};
        ChannelType channel{ChannelType::System};
        LogLevel level{LogLevel::Info};

        bool styled { false };
        bool linebreak { true };

        // Set only by the metrics system. When non-null, the Worker writes straight to
        // *target_file and skips WriteToChannel()'s per-channel flood-guard/rotation —
        // metrics files have their own rotation policy (see OpenMetricsChannels below).
        std::ofstream* target_file = nullptr;

        Message() = default;
        Message(std::string_view msg_data, MessageType message_type, bool l_break = true, bool style = false) : text(msg_data), msg_type(message_type), linebreak(l_break), styled(style) {}
        Message(std::string_view msg_data, MessageType message_type, Style main_style, bool l_break = true) : text(msg_data), msg_type(message_type), primary_style(main_style), linebreak(l_break) {}
        Message(std::string_view msg_data, MessageType message_type, Style main_style, std::optional<Style> other_style, bool l_break = true,  bool style = true) : text(msg_data), msg_type(message_type), primary_style(main_style), secondary_style(other_style), linebreak(l_break), styled(style) {}

        Message(std::string msg_data, MessageType message_type, bool l_break = true, bool style = false) : text(msg_data), msg_type(message_type), linebreak(l_break), styled(style) {}
        Message(std::string msg_data, MessageType message_type, Style main_style, bool l_break = true) : text(msg_data), msg_type(message_type), primary_style(main_style), linebreak(l_break) {}
        Message(std::string msg_data, MessageType message_type, Style main_style, std::optional<Style> other_style, bool l_break = true, bool style = true) : text(msg_data), msg_type(message_type), primary_style(main_style), secondary_style(other_style), linebreak(l_break), styled(style) {}
    };

    struct FloodGuard
    {
        std::string lastMessage;
        uint32_t repeatCount { 0 };
        uint32_t suppressedCount { 0 };
        std::chrono::steady_clock::time_point windowStart { std::chrono::steady_clock::now() };
        uint32_t maxPerWindow { 100 };
    };

    struct LogChannel
    {
        std::string name;
        std::string dir;
        std::ofstream file;
        LogLevel minLevel { LogLevel::Info };
        LogLevel printLevel { LogLevel::Warning };
        bool enabled { true };
        FloodGuard flood;
        std::atomic<uint64_t> messagesWritten { 0 };
        std::atomic<uint64_t> messagesDropped { 0 };

        LogChannel() = default;
        LogChannel(const LogChannel&) = delete;
        LogChannel& operator=(const LogChannel&) = delete;
        LogChannel(LogChannel&&) = delete;
        LogChannel& operator=(LogChannel&&) = delete;

        void Open(const std::string& logRoot, const std::string& dateSuffix)
        {
            if (not enabled)
                return;

            std::filesystem::create_directories(logRoot + "/" + dir);
            file.open(logRoot + "/" + dir + "/" + dir + "_" + dateSuffix + ".log", std::ios::out | std::ios::app);

            if (file.is_open())
                file << "==== Session started " << dateSuffix << " ====" << '\n';
        }

        void Close()
        {
            if (file.is_open())
            {
                file << "==== Session ended ====" << '\n';
                file.close();
            }
        }

        void Cleanup(const std::string& logRoot, uint32_t retentionDays) const
        {
            namespace fs = std::filesystem;

            std::error_code ec;
            fs::path channelDir = fs::path(logRoot) / dir;
            if (not fs::exists(channelDir, ec))
                return;

            auto cutoff = fs::file_time_type::clock::now() - std::chrono::hours(24LL * retentionDays);

            for (const auto& entry : fs::directory_iterator(channelDir, ec))
            {
                if (not entry.is_regular_file())
                    continue;

                if (entry.last_write_time() < cutoff)
                    fs::remove(entry, ec);
            }
        }

        void Rotate(const std::string& logRoot, const std::string& dateSuffix, uint32_t retentionDays)
        {
            Close();
            Open(logRoot, dateSuffix);
            Cleanup(logRoot, retentionDays);
        }
    };

    inline constexpr size_t BUFFER_SIZE = 4096;
    inline constexpr size_t BUFFER_MASK = BUFFER_SIZE - 1;

    inline std::jthread worker;
    inline std::atomic<bool> running = false;
    inline std::atomic<size_t> notifyCounter{0};

    inline std::array<LogChannel, CHANNEL_COUNT> channels;

    inline std::string log_dir = "data/logs";
    inline std::string timestamp_format = "%Y-%m-%d %H:%M:%S";
    inline uint32_t retention_days = 7;
    inline std::chrono::milliseconds dedup_window { 1000 };
    inline std::string current_date;

    class RingBuffer
    {
    private:
        struct Slot
        {
            std::atomic<size_t> sequence;
            Message message;
        };

    public:
        RingBuffer()
        {
            for (size_t i = 0; i < BUFFER_SIZE; ++i)
                buffer_[i].sequence.store(i, std::memory_order_relaxed);
        }

        bool Push(Message&& msg) noexcept
        {
            size_t pos = head_.load(std::memory_order_relaxed);

            for (;;)
            {
                Slot& slot = buffer_[pos & BUFFER_MASK];
                size_t seq = slot.sequence.load(std::memory_order_acquire);

                intptr_t diff = (intptr_t)seq - (intptr_t)pos;

                if (diff == 0)
                {
                    if (head_.compare_exchange_weak(
                            pos, pos + 1,
                            std::memory_order_relaxed))
                    {
                        slot.message = std::move(msg);
                        slot.sequence.store(pos + 1, std::memory_order_release);
                        return true;
                    }
                }
                else if (diff < 0)
                {
                    return false; // full
                }
                else
                {
                    pos = head_.load(std::memory_order_relaxed);
                }
            }
        }

        bool Pop(Message& out) noexcept
        {
            size_t pos = tail_.load(std::memory_order_relaxed);
            Slot& slot = buffer_[pos & BUFFER_MASK];

            size_t seq = slot.sequence.load(std::memory_order_acquire);
            intptr_t diff = (intptr_t)seq - (intptr_t)(pos + 1);

            if (diff == 0)
            {
                tail_.store(pos + 1, std::memory_order_relaxed);

                out = std::move(slot.message);
                slot.sequence.store(
                    pos + BUFFER_SIZE,
                    std::memory_order_release);

                return true;
            }

            return false;
        }

    private:
        std::array<Slot, BUFFER_SIZE> buffer_;
        alignas(64) std::atomic<size_t> head_{0};
        alignas(64) std::atomic<size_t> tail_{0};
    };

    inline RingBuffer queue;

    inline std::string_view LevelLabel(LogLevel level)
    {
        switch (level)
        {
            case LogLevel::Trace:   return "TRACE";
            case LogLevel::Debug:   return "DEBUG";
            case LogLevel::Info:    return "INFO ";
            case LogLevel::Warning: return "WARN ";
            case LogLevel::Error:   return "ERROR";
            case LogLevel::Fatal:   return "FATAL";
        }
        return "?????";
    }

    inline fmt::text_style LevelColor(LogLevel level)
    {
        switch (level)
        {
            case LogLevel::Trace:   return fmt::fg(fmt::color::gray);
            case LogLevel::Debug:   return fmt::fg(fmt::color::cyan) | fmt::emphasis::bold;
            case LogLevel::Info:    return fmt::fg(fmt::color::cyan) | fmt::emphasis::bold;
            case LogLevel::Warning: return fmt::fg(fmt::color::orange) | fmt::emphasis::bold;
            case LogLevel::Error:   return fmt::fg(fmt::color::red) | fmt::emphasis::bold;
            case LogLevel::Fatal:   return fmt::fg(fmt::color::red) | fmt::emphasis::bold;
        }
        return fmt::text_style{};
    }

	inline std::mutex file_mutex;
	inline std::mutex metrics_mutex;

	[[nodiscard]] inline std::tm LocalTime(std::time_t timeT) noexcept
	{
		std::tm result{};
#ifdef _WIN32
		localtime_s(&result, &timeT);
#else
		localtime_r(&timeT, &result);
#endif
		return result;
	}

	inline std::string FormatLine(std::string_view channelLabel, LogLevel level, std::string_view text)
    {
		const auto timeT = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
		const std::tm localTm = LocalTime(timeT);

		try
        {
            std::string pattern = "[{:" + timestamp_format + "}][{}][{}] {}";
			return fmt::format(fmt::runtime(pattern), localTm, channelLabel, LevelLabel(level), text);
		}
        catch (const fmt::format_error&)
        {
			return fmt::format("[{:%Y-%m-%d %H:%M:%S}][{}][{}] {}", localTm, channelLabel, LevelLabel(level), text);
		}
    }

    inline std::string CurrentDateString()
    {
		const auto timeT = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
		return fmt::format("{:%Y-%m-%d}", LocalTime(timeT));
	}

    inline LogLevel ParseLevel(std::string_view text)
    {
        if (text == "trace")   return LogLevel::Trace;
        if (text == "debug")   return LogLevel::Debug;
        if (text == "warning") return LogLevel::Warning;
        if (text == "error")   return LogLevel::Error;
        if (text == "fatal")   return LogLevel::Fatal;
        return LogLevel::Info;
    }

    struct ChannelDefaults
    {
        bool enabled;
        LogLevel minLevel;
        LogLevel printLevel;
    };

    inline constexpr std::array<ChannelDefaults, CHANNEL_COUNT> CHANNEL_DEFAULTS
    {{
        { true,  LogLevel::Info,    LogLevel::Info },    // System
        { true,  LogLevel::Warning, LogLevel::Error },   // Network
        { true,  LogLevel::Warning, LogLevel::Error },   // Database
        { true,  LogLevel::Info,    LogLevel::Warning }, // Combat
        { true,  LogLevel::Debug,   LogLevel::Error },   // Script
        { true,  LogLevel::Info,    LogLevel::Warning }, // Map
        { true,  LogLevel::Info,    LogLevel::Warning }, // Player
        { true,  LogLevel::Info,    LogLevel::Info },    // Admin
        { true,  LogLevel::Warning, LogLevel::Warning }, // Security
    }};

    inline void LoadLoggingConfig()
    {
        toml::table tbl;

        try
        {
            tbl = toml::parse_file("config/logging.toml");
        }
        catch (const toml::parse_error& err)
        {
            std::cerr << "[Warning - Console] Failed to parse config/logging.toml: " << err.description() << "\n";
        }

        log_dir          = tbl["logging"]["log_dir"].value_or<std::string>("data/logs");
        timestamp_format = tbl["logging"]["timestamp_format"].value_or<std::string>("%Y-%m-%d %H:%M:%S");
        retention_days   = static_cast<uint32_t>(tbl["logging"]["retention_days"].value_or(int64_t{7}));
        dedup_window     = std::chrono::milliseconds(tbl["logging"]["dedup_window_ms"].value_or(int64_t{1000}));

        for (size_t i = 0; i < CHANNEL_COUNT; ++i)
        {
            const auto& fallback = CHANNEL_DEFAULTS[i];
            auto channelTbl = tbl["logging"]["channels"][std::string(CHANNEL_TABLE[i].key)];

            channels[i].enabled = channelTbl["enabled"].value_or(fallback.enabled);

            if (auto val = channelTbl["min_level"].value<std::string>())
                channels[i].minLevel = ParseLevel(*val);
            else
                channels[i].minLevel = fallback.minLevel;

            if (auto val = channelTbl["print_level"].value<std::string>())
                channels[i].printLevel = ParseLevel(*val);
            else
                channels[i].printLevel = fallback.printLevel;
        }
    }

	inline void PrintMessageDirectly(const Message& msg)
	{
		switch (msg.msg_type)
		{
			case MessageType::Print:
			case MessageType::LogAndPrint:
			case MessageType::DebugPrint:
			case MessageType::DebugLogAndPrint:
				if (msg.styled)
				{
					if (msg.secondary_style.has_value())
						fmt::print(msg.primary_style, "{}", fmt::styled(msg.text, msg.secondary_style.value()));

					else
						fmt::print(msg.primary_style, "{}", msg.text);

					if (msg.linebreak)
						std::println();
				}
				else
				{
					std::println("{}", msg.text);
				}
				break;

			case MessageType::StyledPrint:
			case MessageType::LogAndStyledPrint:
				if (msg.secondary_style.has_value())
					fmt::print(msg.primary_style, "{}", fmt::styled(msg.text, msg.secondary_style.value()));

				else
					fmt::print(msg.primary_style, "{}", msg.text);

				if (msg.linebreak)
					std::println();
				break;

			default:
				break;
		}
	}

	inline void PushAndNotify(Message&& msg)
    {
		if (not running.load(std::memory_order_acquire))
		{
			PrintMessageDirectly(msg);
			return;
		}

		while (not queue.Push(std::move(msg)))
		{
			if (not running.load(std::memory_order_acquire))
			{
				return;
			}
			std::this_thread::yield();
		}

		notifyCounter.fetch_add(1, std::memory_order_release);
        notifyCounter.notify_one();
    }

    inline void PushFormatted(ChannelType channel, LogLevel level, std::string text)
    {
        auto& ch = channels[static_cast<size_t>(channel)];
        bool shouldPrint = level >= ch.printLevel;

        Message msg{
            std::move(text),
            shouldPrint ? MessageType::LogAndStyledPrint : MessageType::Log,
            LevelColor(level),
            std::nullopt,
            true,
            true
        };
        msg.channel = channel;
        msg.level = level;

        PushAndNotify(std::move(msg));
    }

    template <typename... Args>
    inline void Dispatch(ChannelType channel, LogLevel level, fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        auto& ch = channels[static_cast<size_t>(channel)];
        if (not ch.enabled or level < ch.minLevel)
            return;

        PushFormatted(channel, level, fmt::format(fmtStr, std::forward<Args>(args)...));
    }

    template <typename... Args>
    struct SourceFormat
    {
        fmt::format_string<Args...> text;
        std::source_location loc;

        template <typename T>
        consteval SourceFormat(const T& fmtStr, std::source_location location = std::source_location::current())
            : text(fmtStr), loc(location)
        {
        }
    };

    template <typename... Args>
    inline void DebugDispatch(ChannelType channel, SourceFormat<Args...> fmtAndLoc, Args&&... args)
    {
        auto& ch = channels[static_cast<size_t>(channel)];
        if (not ch.enabled or LogLevel::Debug < ch.minLevel)
            return;

        PushFormatted(channel, LogLevel::Debug, fmt::format("[{}:{}] {}", fmtAndLoc.loc.file_name(), fmtAndLoc.loc.line(), fmt::format(fmtAndLoc.text, std::forward<Args>(args)...)));
    }

    template <typename... Args>
    inline void TraceDispatch(ChannelType channel, SourceFormat<Args...> fmtAndLoc, Args&&... args)
    {
        auto& ch = channels[static_cast<size_t>(channel)];
        if (not ch.enabled or LogLevel::Trace < ch.minLevel)
            return;

        PushFormatted(channel, LogLevel::Trace, fmt::format("[{}:{}] {}", fmtAndLoc.loc.file_name(), fmtAndLoc.loc.line(), fmt::format(fmtAndLoc.text, std::forward<Args>(args)...)));
    }

    inline void FatalWrite(ChannelType channel, const std::string& text)
    {
        {
			std::lock_guard<std::mutex> lock(file_mutex);
			auto& ch = channels[static_cast<size_t>(channel)];
			if (ch.file.is_open())
			{
				ch.file << FormatLine(ch.name, LogLevel::Fatal, text) << '\n';
				ch.file.flush();
			}
		}
        fmt::print(fmt::fg(fmt::color::red) | fmt::emphasis::bold, "[FATAL] {}\n", text);
    }

    template <typename... Args>
    inline void FatalDispatch(ChannelType channel, fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        FatalWrite(channel, fmt::format(fmtStr, std::forward<Args>(args)...));
    }

    inline void WriteToChannel(LogChannel& channel, const Message& msg)
    {
		std::lock_guard<std::mutex> lock(file_mutex);
		if (not channel.enabled or not channel.file.is_open())
        {
            channel.messagesDropped.fetch_add(1, std::memory_order_relaxed);
            return;
        }

        auto& flood = channel.flood;
        auto now = std::chrono::steady_clock::now();

        if (msg.text != flood.lastMessage or now - flood.windowStart > dedup_window)
        {
            if (flood.suppressedCount > 0)
            {
                channel.file << FormatLine(channel.name, LogLevel::Warning,
                    fmt::format("{} identical messages suppressed", flood.suppressedCount)) << '\n';
                flood.suppressedCount = 0;
            }

            flood.lastMessage = msg.text;
            flood.windowStart = now;
            flood.repeatCount = 1;
        }
        else
        {
            ++flood.repeatCount;
            if (flood.repeatCount > flood.maxPerWindow)
            {
                ++flood.suppressedCount;
                channel.messagesDropped.fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }

        channel.file << FormatLine(channel.name, msg.level, msg.text) << '\n';
        channel.messagesWritten.fetch_add(1, std::memory_order_relaxed);
    }

    inline void CheckRotation()
    {
		std::lock_guard<std::mutex> lock(file_mutex);
		std::string today = CurrentDateString();
        if (today == current_date)
            return;

        current_date = today;
        for (auto& channel : channels)
            channel.Rotate(log_dir, current_date, retention_days);
    }

    // --- Metrics live-log channels ------------------------------------------
    // Owned directly by the Console namespace rather than by the ChannelType/
    // LogChannel system above: metrics rows are raw CSV/JSONL data, not formatted
    // log lines, and rotate by size as well as by day. Opened by Metrics::Initialize()
    // via OpenMetricsChannels(), not by Console::Initialize().

    inline std::ofstream metrics_strikes_file;
    inline std::ofstream metrics_modifiers_file;
    inline std::ofstream metrics_heals_file;
    inline std::ofstream metrics_conditions_file;
    inline std::ofstream metrics_anomalies_file;

    inline constexpr size_t METRICS_CHANNEL_COUNT = 5;

    struct MetricsChannelState
    {
        std::string directory;
        std::string extension; // "csv" | "jsonl"
        std::string current_date;
        std::array<uint32_t, METRICS_CHANNEL_COUNT> rotation_index{};
        std::array<std::string, METRICS_CHANNEL_COUNT> headers{}; // csv only; written by OpenMetricsChannel on every fresh file, including post-rotation
        uint32_t max_file_mb = 100;
		bool daily_rotation = true;
	};
    inline MetricsChannelState metrics_state;

    // Called once from Metrics::Initialize() per channel so every file OpenMetricsChannel
    // creates afterwards — including ones opened by daily/size rotation — gets a header.
    inline void SetMetricsChannelHeader(size_t index, std::string header)
    {
		std::lock_guard<std::mutex> lock(metrics_mutex);
		metrics_state.headers[index] = std::move(header);
    }

    inline constexpr std::array<std::string_view, METRICS_CHANNEL_COUNT> METRICS_CHANNEL_NAMES
    {{ "strikes", "modifiers", "heals", "conditions", "formula_anomalies" }};

    inline std::ofstream& GetMetricsChannelFile(size_t index)
    {
        switch (index)
        {
            case 0:  return metrics_strikes_file;
            case 1:  return metrics_modifiers_file;
            case 2:  return metrics_heals_file;
            case 3:  return metrics_conditions_file;
            default: return metrics_anomalies_file;
        }
    }

	inline void OpenMetricsChannelLocked(size_t index)
	{
        auto& file = GetMetricsChannelFile(index);
        if (file.is_open())
            file.close();

        std::filesystem::create_directories(metrics_state.directory);

        std::string path = metrics_state.directory + "/" + std::string(METRICS_CHANNEL_NAMES[index])
            + "_" + metrics_state.current_date;
        if (metrics_state.rotation_index[index] > 0)
            path += fmt::format("_{:03d}", metrics_state.rotation_index[index]);
        path += "." + metrics_state.extension;

        file.open(path, std::ios::out | std::ios::app);

		if (file.is_open() and metrics_state.extension == "csv" and not metrics_state.headers[index].empty())
		{
			const auto pos = file.tellp();
			if (pos == 0)
			{
				file << metrics_state.headers[index] << '\n';
			}
		}
    }

	inline void OpenMetricsChannel(size_t index)
	{
		std::lock_guard<std::mutex> lock(metrics_mutex);
		OpenMetricsChannelLocked(index);
	}

	inline void OpenMetricsChannels(const std::string& directory, const std::string& format, uint32_t maxFileMb = 100, bool dailyRotation = true)
	{
		std::lock_guard<std::mutex> lock(metrics_mutex);
		metrics_state.directory = directory;
		metrics_state.extension = (format == "jsonl" or format == "both") ? "jsonl" : "csv";
		metrics_state.current_date = CurrentDateString();
        metrics_state.max_file_mb = maxFileMb;
		metrics_state.daily_rotation = dailyRotation;
		metrics_state.rotation_index.fill(0);

        for (size_t i = 0; i < METRICS_CHANNEL_COUNT; ++i)
			OpenMetricsChannelLocked(i);
	}

    // Returns the current size of the given metrics file (0 for a freshly-opened
    // file) so the caller can decide whether to write a CSV header line.
    inline uint64_t GetMetricsChannelSize(size_t index)
    {
		std::lock_guard<std::mutex> lock(metrics_mutex);
		auto& file = GetMetricsChannelFile(index);
		if (not file.is_open())
			return 0;

		const auto pos = file.tellp();
		return pos >= 0 ? static_cast<uint64_t>(pos) : 0;
	}

	inline void RotateMetricsChannelsIfNeeded()
	{
		std::lock_guard<std::mutex> lock(metrics_mutex);
		if (metrics_state.directory.empty())
			return;

		const std::string today = CurrentDateString();
		const bool day_changed = metrics_state.daily_rotation and (today != metrics_state.current_date);

		if (day_changed)
        {
            metrics_state.current_date = today;
            metrics_state.rotation_index.fill(0);
			for (size_t i = 0; i < METRICS_CHANNEL_COUNT; ++i)
				OpenMetricsChannelLocked(i);
			return;
		}

		if (metrics_state.max_file_mb == 0)
			return;

		const uint64_t max_bytes = static_cast<uint64_t>(metrics_state.max_file_mb) * 1024 * 1024;
		for (size_t i = 0; i < METRICS_CHANNEL_COUNT; ++i)
		{
			auto& file = GetMetricsChannelFile(i);
			if (not file.is_open())
				continue;

			const auto pos = file.tellp();
			if (pos >= 0 and static_cast<uint64_t>(pos) >= max_bytes)
			{
				++metrics_state.rotation_index[i];
				OpenMetricsChannelLocked(i);
			}
		}
	}

    inline void Worker(std::stop_token stop)
    {
        Message msg;
        size_t observed = notifyCounter.load(std::memory_order_acquire);

        const auto printStyled = [&]()
        {
            if (msg.secondary_style.has_value())
                fmt::print(msg.primary_style, "{}", fmt::styled(msg.text, msg.secondary_style.value()));
            else
                fmt::print(msg.primary_style, "{}", msg.text);

            if (msg.linebreak)
                std::println();
        };

        const auto printPlain = [&]()
        {
            std::println("{}", msg.text);
        };

        const auto logToFile = [&]()
        {
            if (msg.target_file)
            {
				std::lock_guard<std::mutex> lock(metrics_mutex);
				if (msg.target_file->is_open())
                    *msg.target_file << msg.text << '\n';
                return;
            }
            WriteToChannel(channels[static_cast<size_t>(msg.channel)], msg);
        };

        const auto processMessage = [&]()
        {
            switch (msg.msg_type)
            {
                case MessageType::Print:
                    msg.styled ? printStyled() : printPlain();
                    break;

                case MessageType::Log:
                    logToFile();
                    break;

                case MessageType::LogAndPrint:
                    msg.styled ? printStyled() : printPlain();
                    logToFile();
                    break;

                case MessageType::StyledPrint:
                    printStyled();
                    break;

                case MessageType::LogAndStyledPrint:
                    printStyled();
                    logToFile();
                    break;

                case MessageType::DebugPrint:
                    msg.styled ? printStyled() : printPlain();
                    break;

                case MessageType::DebugLog:
                    logToFile();
                    break;

                case MessageType::DebugLogAndPrint:
                    msg.styled ? printStyled() : printPlain();
                    logToFile();
                    break;
            }
        };

        while (not stop.stop_requested())
        {
            CheckRotation();
            RotateMetricsChannelsIfNeeded();

            while (queue.Pop(msg))
                processMessage();

            notifyCounter.wait(observed, std::memory_order_relaxed);
            observed = notifyCounter.load(std::memory_order_acquire);
        }

        while (queue.Pop(msg))
            processMessage();
    }

    inline void Initialize()
    {
        if (running.exchange(true))
            return;

        for (size_t i = 0; i < CHANNEL_COUNT; ++i)
        {
            channels[i].dir  = std::string(CHANNEL_TABLE[i].key);
            channels[i].name = std::string(CHANNEL_TABLE[i].label);
        }

        LoadLoggingConfig();

        current_date = CurrentDateString();
        for (auto& channel : channels)
            channel.Open(log_dir, current_date);

        worker = std::jthread(Worker);
    }

    inline void Shutdown()
    {
        if (not running.exchange(false))
            return;

        worker.request_stop();
        notifyCounter.fetch_add(1, std::memory_order_release);
        notifyCounter.notify_one();
        worker.join();

		{
			std::lock_guard<std::mutex> lock(file_mutex);
			for (auto& channel : channels)
				channel.Close();
		}

		{
			std::lock_guard<std::mutex> lock(metrics_mutex);
			for (size_t i = 0; i < METRICS_CHANNEL_COUNT; ++i)
			{
				auto& file = GetMetricsChannelFile(i);
				if (file.is_open())
					file.close();
			}
		}
	}

    struct ChannelStats
    {
        uint64_t written;
        uint64_t dropped;
    };

    inline ChannelStats GetChannelStats(ChannelType channel)
    {
        const auto& ch = channels[static_cast<size_t>(channel)];
        return { ch.messagesWritten.load(std::memory_order_relaxed), ch.messagesDropped.load(std::memory_order_relaxed) };
    }

    inline std::optional<std::string> GetChannelLogPath(ChannelType channel)
    {
		std::lock_guard<std::mutex> lock(file_mutex);
		const auto& ch = channels[static_cast<size_t>(channel)];
        if (not ch.enabled)
            return std::nullopt;

        return log_dir + "/" + ch.dir + "/" + ch.dir + "_" + current_date + ".log";
    }

    inline void LuaLog(ChannelType channel, LogLevel level, std::string_view text)
    {
        auto& ch = channels[static_cast<size_t>(channel)];
        if (not ch.enabled or level < ch.minLevel)
            return;

        PushFormatted(channel, level, std::string(text));
    }

    inline void Print(std::string_view text)
    {
        PushAndNotify({text, MessageType::Print});
    }

    template <typename... Args>
    inline void Print(fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        PushAndNotify(Message{
            fmt::format(fmtStr, std::forward<Args>(args)...),
            MessageType::Print
        });
    }

    inline void Log(std::string_view text)
    {
        PushAndNotify(Message{std::move(text), MessageType::Log});
    }

    inline void LogAndPrint(std::string_view text)
    {
        PushAndNotify(Message{text, MessageType::LogAndPrint});
    }

    inline void StyledPrint(std::string_view text, fmt::text_style primaryStyle, bool line_break = true)
    {
        PushAndNotify(Message{
            text,
            MessageType::StyledPrint,
            primaryStyle,
            std::nullopt,
            line_break
        });
    }

    template <typename... Args>
    inline void StyledPrint(bool line_break, fmt::text_style style, fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        PushAndNotify(Message{
            fmt::format(fmtStr, std::forward<Args>(args)...),
            MessageType::StyledPrint,
            style,
            std::nullopt,
            line_break,
            true
        });
    }

    inline void StyledPrint(std::string_view text, fmt::text_style primaryStyle, fmt::text_style secondaryStyle, bool line_break = true)
    {
        PushAndNotify(Message{
            text,
            MessageType::StyledPrint,
            primaryStyle,
            std::optional<fmt::text_style>(secondaryStyle),
            line_break,
            true
        });
    }

    template <typename... Args>
    inline void StyledPrint(bool line_break, fmt::text_style primaryStyle, fmt::text_style secondaryStyle, fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        PushAndNotify(Message{
            fmt::format(fmtStr, std::forward<Args>(args)...),
            MessageType::StyledPrint,
            primaryStyle,
            secondaryStyle,
            line_break,
            true
        });
    }

    inline void LogAndStyledPrint(std::string_view text, fmt::text_style primaryStyle, bool line_break = true)
    {
        PushAndNotify(Message{
            text,
            MessageType::LogAndStyledPrint,
            primaryStyle,
            std::nullopt,
            line_break,
            true
        });
    }

    inline void DebugPrint(std::string_view text)
    {
        StyledPrint(text, fmt::fg(fmt::color::cyan) | fmt::emphasis::bold);
    }

    inline void DebugLog(std::string_view text)
    {
        Message msg{
            text,
            MessageType::DebugLog,
            false
        };
        msg.level = LogLevel::Debug;
        PushAndNotify(std::move(msg));
    }

    inline void DebugLogAndPrint(std::string_view text)
    {
        Message msg{
            text,
            MessageType::LogAndStyledPrint,
            fmt::fg(fmt::color::cyan) | fmt::emphasis::bold,
            std::nullopt,
            true,
            true
        };
        msg.level = LogLevel::Debug;
        PushAndNotify(std::move(msg));
    }

    // These are the intended "Debugger" methods to be used in the codebase.
    template <typename... Args>
    inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        Dispatch(ChannelType::System, LogLevel::Info, fmtStr, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        Dispatch(ChannelType::System, LogLevel::Warning, fmtStr, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        Dispatch(ChannelType::System, LogLevel::Error, fmtStr, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
    {
        DebugDispatch<Args...>(ChannelType::System, fmtStr, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
    {
        TraceDispatch<Args...>(ChannelType::System, fmtStr, std::forward<Args>(args)...);
    }

    template <typename... Args>
    inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
    {
        FatalDispatch(ChannelType::System, fmtStr, std::forward<Args>(args)...);
    }


    namespace Net
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Network, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Network, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Network, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Network, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Network, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Network, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Database
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Database, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Database, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Database, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Database, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Database, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Database, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Script
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Script, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Script, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Script, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Script, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Script, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Script, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Combat
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Combat, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Combat, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Combat, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Combat, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Combat, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Combat, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Map
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Map, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Map, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Map, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Map, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Map, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Map, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Player
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Player, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Player, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Player, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Player, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Player, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Player, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Admin
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Admin, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Admin, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Admin, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Admin, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Admin, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Admin, fmtStr, std::forward<Args>(args)...); }
    }

    namespace Security
    {
        template <typename... Args>
        inline void Info(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Security, LogLevel::Info, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Warn(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Security, LogLevel::Warning, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Error(fmt::format_string<Args...> fmtStr, Args&&... args)
        { Dispatch(ChannelType::Security, LogLevel::Error, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Debug(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { DebugDispatch<Args...>(ChannelType::Security, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Trace(SourceFormat<std::type_identity_t<Args>...> fmtStr, Args&&... args)
        { TraceDispatch<Args...>(ChannelType::Security, fmtStr, std::forward<Args>(args)...); }

        template <typename... Args>
        inline void Fatal(fmt::format_string<Args...> fmtStr, Args&&... args)
        { FatalDispatch(ChannelType::Security, fmtStr, std::forward<Args>(args)...); }
    }
}
