#pragma once

#include <string>
#include <vector>

namespace Yua::Online
{
    struct DownloadSource
    {
        std::wstring name;
        std::wstring prefix; // 空串表示直连。
        bool enabled = true;
    };
}

namespace Yua::DesktopSettings
{
    struct StartupOptions
    {
        bool legacyWin32 = false;
        std::wstring target;
    };

    // 接收包含程序名的完整命令行，同时读取 YUA_LEGACY_WIN32。
    StartupOptions ParseStartup(const wchar_t* commandLine);

    std::wstring ResolvePath(const std::wstring& toolDirectory, const std::wstring& localAppData);

    // 持久层只处理 ini。地址策略、下载源校验和缺省值仍由 Online 负责。
    struct OnlinePreferences
    {
        std::wstring base;
        std::vector<Online::DownloadSource> sources;
    };

    bool ReadOnline(const std::wstring& path, OnlinePreferences& preferences, std::wstring& error);
    bool SaveBase(const std::wstring& path, const std::wstring& base, std::wstring& error);
    bool SaveSources(const std::wstring& path, const std::vector<Online::DownloadSource>& sources,
                     std::wstring& error);
}
