#include "DesktopSettings.h"
#include "AtomicFile.h"

#include <shellapi.h>

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string_view>

#pragma comment(lib, "shell32.lib")

namespace Yua::DesktopSettings
{
    namespace
    {
        namespace fs = std::filesystem;
        using File = std::unique_ptr<void, decltype(&::CloseHandle)>;

        std::wstring SettingsSiblingPath(const std::wstring& path, const wchar_t* tag)
        {
            const auto normal = Common::AtomicFile::UniqueSiblingPath(path, tag);
            if (normal.size() < MAX_PATH) return normal;

            // 旧便携目录中的 YuaExtract.ini 可能刚好能打开。探针、暂存和备份
            // 都要能放在同一目录，短文件名连扩展名最多与 YuaExtract.ini 等长。
            const auto directory = fs::path(path).parent_path();
            const auto extension = std::wstring_view(tag) == L"yua-bak" ? L"bak" : L"tmp";
            for (int attempt = 0; attempt < 16; ++attempt)
            {
                GUID id{};
                if (FAILED(::CoCreateGuid(&id))) return {};
                wchar_t name[15]{};
                ::swprintf_s(name, L"%08lX%02X.%s", id.Data1, id.Data2 & 0xFFu, extension);
                const auto candidate = directory / name;
                if (::GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES &&
                    ::GetLastError() == ERROR_FILE_NOT_FOUND) return candidate.native();
            }
            return {};
        }

        bool CanWritePortable(const std::wstring& path)
        {
            if (PathSafety::HasReparsePoint(path)) return false;
            const DWORD attributes = ::GetFileAttributesW(path.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES)
            {
                if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_READONLY)) return false;
                HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE | DELETE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                // 并发打开导致的临时占用不应把整个会话切换到另一份配置。
                if (file == INVALID_HANDLE_VALUE) return ::GetLastError() == ERROR_SHARING_VIOLATION;
                ::CloseHandle(file);
            }
            else if (::GetLastError() != ERROR_FILE_NOT_FOUND)
            {
                return false;
            }

            // 原子替换需要在同一目录中新建文件。只清理由本次探测创建的文件。
            const std::wstring probe = SettingsSiblingPath(path, L"probe");
            HANDLE file = ::CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (file == INVALID_HANDLE_VALUE) return false;
            ::CloseHandle(file);
            return true;
        }

        bool Decode(std::string_view bytes, std::wstring& text)
        {
            const bool little = bytes.starts_with("\xFF\xFE");
            if (little || bytes.starts_with("\xFE\xFF"))
            {
                if (bytes.size() % 2u != 0) return false;
                for (size_t i = 2; i < bytes.size(); i += 2)
                {
                    const auto low = static_cast<unsigned char>(bytes[i + (little ? 0 : 1)]);
                    const auto high = static_cast<unsigned char>(bytes[i + (little ? 1 : 0)]);
                    text.push_back(static_cast<wchar_t>((high << 8) | low));
                }
                // 保存时会替换目标键，必须先检查原文以免顺带吞掉损坏的代理码元。
                return text.empty() || ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                    text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr) != 0;
            }
            if (bytes.starts_with("\xEF\xBB\xBF")) bytes.remove_prefix(3);
            if (bytes.empty()) return true;
            const int size = static_cast<int>(bytes.size());
            const int length = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, nullptr, 0);
            if (!length) return false;
            text.resize(length);
            return ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), size, text.data(), length) == length;
        }

        bool ReadText(const std::wstring& path, std::wstring& text, std::wstring& error,
                      bool* exists = nullptr)
        {
            error.clear();
            if (exists) *exists = false;
            if (path.empty() || PathSafety::HasReparsePoint(path))
            {
                error = L"配置文件路径不可用：" + path;
                return false;
            }
            auto failed = [&](DWORD code) {
                error = L"读取配置文件失败：" + path + L"（Win32 错误码 " + std::to_wstring(code) + L"）";
                return false;
            };
            HANDLE raw = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (raw == INVALID_HANDLE_VALUE)
            {
                const DWORD code = ::GetLastError();
                // 只有真正缺失的文件才能按空配置处理。读失败时不能覆盖旧内容。
                if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) return true;
                return failed(code);
            }
            const File file(raw, ::CloseHandle);
            if (exists) *exists = true;
            LARGE_INTEGER size{};
            if (!::GetFileSizeEx(file.get(), &size)) return failed(::GetLastError());
            if (size.QuadPart < 0 || size.QuadPart > INT_MAX) return failed(ERROR_FILE_TOO_LARGE);
            std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
            DWORD read = 0;
            if (!::ReadFile(file.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr))
                return failed(::GetLastError());
            if (read != bytes.size()) return failed(ERROR_HANDLE_EOF);
            if (!Decode(bytes, text) || text.find(L'\0') != std::wstring::npos)
                return failed(ERROR_NO_UNICODE_TRANSLATION);
            return true;
        }

        std::wstring Trim(std::wstring_view text)
        {
            const auto first = text.find_first_not_of(L" \t");
            if (first == text.npos) return {};
            return std::wstring(text.substr(first, text.find_last_not_of(L" \t") - first + 1));
        }

        struct IniLine
        {
            std::wstring_view raw;
            bool onlineHeader = false;
            std::wstring key; // 只解析 [online] 下的键。
            std::wstring value;
        };

        std::vector<IniLine> Parse(std::wstring_view text)
        {
            bool online = false;
            std::vector<IniLine> lines;
            while (!text.empty())
            {
                const auto end = text.find_first_of(L"\r\n");
                IniLine& line = lines.emplace_back();
                line.raw = text.substr(0, end);
                text.remove_prefix(line.raw.size());
                if (text.starts_with(L'\r')) text.remove_prefix(1);
                if (text.starts_with(L'\n')) text.remove_prefix(1);
                const std::wstring trimmed = Trim(line.raw);
                if (trimmed.empty() || trimmed[0] == L';' || trimmed[0] == L'#') continue;
                if (trimmed.front() == L'[')
                {
                    // 其他段即使有行尾注释或残缺的段名，也不能继承上一段的 online 状态。
                    online = false;
                    const auto close = trimmed.find(L']');
                    if (close == trimmed.npos) continue;
                    const auto suffix = trimmed.find_first_not_of(L" \t", close + 1);
                    if (suffix != trimmed.npos && trimmed[suffix] != L';' && trimmed[suffix] != L'#') continue;
                    online = ::_wcsicmp(trimmed.substr(0, close + 1).c_str(), L"[online]") == 0;
                    line.onlineHeader = online;
                    continue;
                }
                const auto equals = trimmed.find(L'=');
                if (!online || equals == trimmed.npos) continue;
                line.key = Trim(trimmed.substr(0, equals));
                for (wchar_t& ch : line.key) ch = static_cast<wchar_t>(::towlower(ch));
                line.value = Trim(trimmed.substr(equals + 1));
            }
            return lines;
        }

        // 超长数字按越界处理，旧配置的越界源键也应在保存新列表时清理。
        constexpr size_t maxSources = 16;
        size_t ParseNumber(std::wstring_view digits)
        {
            if (digits.empty()) return maxSources + 1;
            size_t value = 0;
            for (wchar_t ch : digits)
            {
                if (ch < L'0' || ch > L'9') return maxSources + 1;
                value = value * 10 + (ch - L'0');
                if (value > maxSources) return maxSources + 1;
            }
            return value;
        }

        bool SourceField(std::wstring_view key, size_t& index, std::wstring_view& field)
        {
            if (!key.starts_with(L"source_")) return false;
            const auto split = key.find(L'_', 7);
            if (split == key.npos || split == 7) return false;
            const auto digits = key.substr(7, split - 7);
            if (digits.find_first_not_of(L"0123456789") != digits.npos) return false;
            index = ParseNumber(digits);
            field = key.substr(split + 1);
            return field == L"name" || field == L"prefix" || field == L"enabled";
        }

        enum class Group { Base, Sources };

        bool Update(const std::wstring& path, Group group, const std::wstring& replacement,
                    std::wstring& error)
        try
        {
            if (path.empty() || PathSafety::HasReparsePoint(path))
            {
                error = L"找不到可写的配置文件位置：" + path;
                return false;
            }
            std::error_code ec;
            fs::create_directories(fs::path(path).parent_path(), ec);
            if (ec)
            {
                error = L"创建配置目录失败：" + path + L"（错误码 " + std::to_wstring(ec.value()) + L"）";
                return false;
            }

            // 一次持有整个读改写周期。旧锁存在时保留它并返回可重试的错误。
            auto lockPath = path + L".lock";
            if (lockPath.size() >= MAX_PATH) lockPath = fs::path(path).replace_extension(L".lck").native();
            HANDLE raw = ::CreateFileW(lockPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (raw == INVALID_HANDLE_VALUE)
            {
                const DWORD code = ::GetLastError();
                error = L"无法锁定配置文件，请稍后重试：" + path + L"（Win32 错误码 " + std::to_wstring(code) + L"）";
                return false;
            }
            const File lock(raw, ::CloseHandle);
            std::wstring text;
            bool existed = false;
            if (!ReadText(path, text, error, &existed)) return false;
            std::wstring updated;
            bool inserted = false;
            for (const auto& line : Parse(text))
            {
                size_t index;
                std::wstring_view field;
                const bool replace = group == Group::Base ? line.key == L"base" :
                    line.key == L"source_count" || SourceField(line.key, index, field);
                if (replace) continue;
                updated.append(line.raw).append(L"\r\n");
                if (line.onlineHeader && !inserted)
                {
                    updated += replacement;
                    inserted = true;
                }
            }
            if (!inserted)
            {
                if (!updated.empty()) updated += L"\r\n";
                updated += L"[online]\r\n" + replacement;
            }

            const int size = static_cast<int>(updated.size());
            const int count = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, updated.data(), size,
                                                     nullptr, 0, nullptr, nullptr);
            std::string bytes("\xEF\xBB\xBF");
            bytes.resize(bytes.size() + count);
            if (!count || !::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, updated.data(), size,
                                                 bytes.data() + 3, count, nullptr, nullptr))
            {
                error = L"配置中包含无效的 Unicode 文本：" + path;
                return false;
            }
            // 普通编辑器不参与 .lock 协议。暂存完成后再读一次，发现修改就放弃本次写入。
            auto unchanged = [&] {
                std::wstring current;
                bool present = false;
                if (!ReadText(path, current, error, &present)) return false;
                if (present == existed && current == text) return true;
                error = L"配置文件已被其他程序修改，请重新读取后重试：" + path;
                return false;
            };
            return Common::AtomicFile::WriteFileAtomic(path, bytes.data(), bytes.size(), error,
                                                        {SettingsSiblingPath, unchanged});
        }
        catch (const std::bad_alloc&)
        {
            error = L"更新配置文件时内存不足：" + path;
            return false;
        }
        catch (const std::length_error&)
        {
            error = L"配置文件过大：" + path;
            return false;
        }

        bool SingleLine(const std::wstring& value)
        {
            return value.find_first_of(L"\r\n\0", 0, 3) == std::wstring::npos;
        }
    }

    StartupOptions ParseStartup(const wchar_t* commandLine)
    {
        StartupOptions options;
        wchar_t env[32]{};
        const DWORD length = ::GetEnvironmentVariableW(L"YUA_LEGACY_WIN32", env, _countof(env));
        options.legacyWin32 = length > 0 && length < _countof(env) &&
            (wcscmp(env, L"1") == 0 || _wcsicmp(env, L"true") == 0 || _wcsicmp(env, L"yes") == 0);

        int argc = 0;
        auto** argv = ::CommandLineToArgvW(commandLine, &argc);
        if (!argv) return options;
        for (int i = 1; i < argc; ++i)
        {
            if (wcscmp(argv[i], L"--legacy-win32") == 0) options.legacyWin32 = true;
            else if (options.target.empty()) options.target = argv[i];
        }
        ::LocalFree(argv);
        return options;
    }

    std::wstring ResolvePath(const std::wstring& toolDirectory, const std::wstring& localAppData)
    {
        if (fs::path(toolDirectory).is_absolute())
        {
            const auto primary = fs::path(toolDirectory) / L"YuaExtract.ini";
            if (CanWritePortable(primary.native())) return primary.native();
        }
        if (!fs::path(localAppData).is_absolute()) return {};
        return (fs::path(localAppData) / L"YuaExtract" / L"YuaExtract.ini").native();
    }

    bool ReadOnline(const std::wstring& path, OnlinePreferences& preferences, std::wstring& error)
    try
    {
        preferences = {};
        std::wstring text;
        if (!ReadText(path, text, error)) return false;
        const auto lines = Parse(text);
        size_t count = 0;
        for (const auto& line : lines)
        {
            if (line.key == L"base" && preferences.base.empty()) preferences.base = line.value;
            if (line.key == L"source_count") count = ParseNumber(line.value);
        }
        if (count == 0 || count > maxSources) return true;
        preferences.sources.resize(count);
        for (const auto& line : lines)
        {
            size_t index;
            std::wstring_view field;
            if (!SourceField(line.key, index, field) || index >= count) continue;
            auto& source = preferences.sources[index];
            if (field == L"name") source.name = line.value;
            if (field == L"prefix") source.prefix = line.value;
            if (field == L"enabled") source.enabled = line.value != L"0" && _wcsicmp(line.value.c_str(), L"false") != 0;
        }
        return true;
    }
    catch (const std::bad_alloc&)
    {
        preferences = {};
        error = L"读取配置文件时内存不足：" + path;
        return false;
    }
    catch (const std::length_error&)
    {
        preferences = {};
        error = L"配置文件过大：" + path;
        return false;
    }

    bool SaveBase(const std::wstring& path, const std::wstring& base, std::wstring& error)
    {
        if (!SingleLine(base))
        {
            error = L"配置值中包含换行符或空字符。";
            return false;
        }
        return Update(path, Group::Base, L"base=" + base + L"\r\n", error);
    }

    bool SaveSources(const std::wstring& path, const std::vector<Online::DownloadSource>& sources,
                     std::wstring& error)
    {
        if (sources.empty() || sources.size() > maxSources)
        {
            error = L"下载源数量必须在 1 至 " + std::to_wstring(maxSources) + L" 之间。";
            return false;
        }
        std::wstring lines = L"source_count=" + std::to_wstring(sources.size()) + L"\r\n";
        for (size_t i = 0; i < sources.size(); ++i)
        {
            const auto& source = sources[i];
            if (!SingleLine(source.name) || !SingleLine(source.prefix))
            {
                error = L"下载源配置中包含换行符或空字符。";
                return false;
            }
            const std::wstring prefix = L"source_" + std::to_wstring(i) + L"_";
            lines += prefix + L"name=" + source.name + L"\r\n";
            lines += prefix + L"prefix=" + source.prefix + L"\r\n";
            lines += prefix + L"enabled=" + (source.enabled ? L"1\r\n" : L"0\r\n");
        }
        return Update(path, Group::Sources, lines, error);
    }
}
