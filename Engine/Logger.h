#pragma once
#include "pch.h"
#include <string>
#include <deque>
#include <mutex>
#include <format>
#include <print>

class Logger
{
public:
    template <typename... Args>
    static void Info(std::string_view fmt, Args&&... args)
    {
        std::lock_guard lock(m_mutex);
        std::string msg = Format(fmt, args...);
        std::println("[Info] {}", msg);
        m_logBuffer.push_back("[Info] " + msg);
    }

    // Something unexpected that the program handles, e.g. an asset that falls back to a default
    template <typename... Args>
    static void Warning(std::string_view fmt, Args&&... args)
    {
        std::lock_guard lock(m_mutex);
        std::string msg = Format(fmt, args...);
        std::println("\033[33m[Warning] {}\033[0m", msg);
        m_logBuffer.push_back("[Warning] " + msg); std::fflush(stdout);
    }

    template <typename... Args>
    static void Error(std::string_view fmt, Args&&... args)
    {
        std::lock_guard lock(m_mutex);
        std::string msg = Format(fmt, args...);
        std::println("\033[31m[Error] {}\033[0m", msg);
        m_logBuffer.push_back("[Error] " + msg); std::fflush(stdout);
    }

    static std::deque<std::string>& GetLog();

private:
    // Messages without arguments are printed as is, they can contain braces (e.g. lua errors) that would break std::format
    template <typename... Args>
    static std::string Format(std::string_view fmt, Args&... args)
    {
        if constexpr (sizeof...(Args) == 0)
        {
            return std::string(fmt);
        }
        else
        {
            try
            {
                return std::vformat(fmt, std::make_format_args(args...));
            }
            catch (const std::format_error&)
            {
                return std::string(fmt);
            }
        }
    }

private:
    static std::mutex m_mutex;
    static std::deque<std::string> m_logBuffer;
};