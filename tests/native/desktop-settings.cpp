#include "DesktopSettings.h"
#include <Windows.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace Yua::DesktopSettings;

void Check(bool ok, const char* reason)
{
    if (!ok) throw std::runtime_error(reason);
}

void Write(const fs::path& path, const std::string& bytes)
{
    std::ofstream out(path, std::ios::binary);
    out << bytes;
    out.close();
    Check(out.good(), "write fixture");
}

std::string Read(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void CheckStartup()
{
    ::SetEnvironmentVariableW(L"YUA_LEGACY_WIN32", L"0");
    const auto legacy = ParseStartup(L"\"C:\\My App\\app.exe\" --legacy-win32 \"C:\\game folder\\target.exe\"");
    Check(legacy.legacyWin32 && legacy.target == L"C:\\game folder\\target.exe", "flag before target");
    const auto last = ParseStartup(L"app.exe target.exe --legacy-win32");
    Check(last.legacyWin32 && last.target == L"target.exe", "flag after target");
    Check(!ParseStartup(L"app.exe \"C:\\--legacy-win32\\file.exe\"").legacyWin32, "flag in a path");
    Check(!ParseStartup(L"app.exe --legacy-win32-suffix").legacyWin32, "flag prefix");
    Check(ParseStartup(L"app.exe").target.empty(), "executable is not a target");
    for (auto value : {L"1", L"YeS", L"TRUE"})
    {
        ::SetEnvironmentVariableW(L"YUA_LEGACY_WIN32", value);
        Check(ParseStartup(L"app.exe").legacyWin32, "legacy environment");
    }
    ::SetEnvironmentVariableW(L"YUA_LEGACY_WIN32", L"1234567890123456789012345678901234567");
    Check(!ParseStartup(L"app.exe").legacyWin32, "overlong environment");
}

void CheckBlockedReplacement(const fs::path& root)
{
    const auto path = (root / L"YuaExtract.ini").wstring();
    const std::string original = "[online]\nbase=before\n";
    Write(path, original);
    // Permit the read phase but deny the delete access required for atomic replacement.
    HANDLE reader = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(reader != INVALID_HANDLE_VALUE, "open shared reader");
    const auto selected = ResolvePath(root.wstring(), (root / L"local").wstring());
    OnlinePreferences prefs;
    std::wstring error;
    const bool readable = ReadOnline(path, prefs, error);
    const bool saved = SaveBase(path, L"blocked", error);
    ::CloseHandle(reader);
    Check(selected == path && readable && prefs.base == L"before", "keep portable path during contention");
    Check(!saved && !error.empty() && Read(path) == original && !fs::exists(path + L".lock"),
          "failed replacement preserves data and releases lock");
    Check(SaveBase(path, L"after", error) && error.empty() && ReadOnline(path, prefs, error) &&
          prefs.base == L"after", "retry after releasing shared reader");
}

void CheckLongPortablePaths(const fs::path& root)
{
    const auto minimum = (root / L"x" / L"YuaExtract.ini").native().size();
    for (const size_t length : {225u, 259u})
    {
        if (minimum > length) continue;
        const auto folder = root / std::wstring(length - minimum + 1, L'x');
        Check(fs::create_directory(folder), "create long portable folder");
        CheckBlockedReplacement(folder);

        const auto path = (folder / L"YuaExtract.ini").wstring();
        const auto local = (root / L"local").wstring();
        OnlinePreferences prefs;
        std::wstring error;
        const std::string original = "[other]\nkeep=保留\n[online]\nbase=old\nsource_count=1\nsource_0_name=镜像\n";
        Write(path, original);
        Check(ResolvePath(folder.wstring(), local) == path && ReadOnline(path, prefs, error) &&
              prefs.base == L"old" && prefs.sources.size() == 1 && prefs.sources[0].name == L"镜像" &&
              Read(path) == original, "read existing long portable configuration without fallback");
        Check(SaveBase(path, L"new", error) && ReadOnline(path, prefs, error) &&
              prefs.sources.size() == 1 && prefs.sources[0].name == L"镜像", "long path preserves sources");
        Check(SaveSources(path, {{L"direct", L"", true}}, error) && ReadOnline(path, prefs, error) &&
              prefs.base == L"new" && prefs.sources.size() == 1 && prefs.sources[0].name == L"direct" &&
              Read(path).find("keep=保留") != std::string::npos, "long path preserves base and other sections");
        for (const auto& entry : fs::directory_iterator(folder))
            Check(entry.path().wstring() == path, "no stray lock, probe, temporary or backup");
    }
}

void CheckDuplicateSourceCount(const fs::path& root)
{
    const auto path = (root / L"YuaExtract.ini").wstring();
    const std::string original = "[online]\nbase=before\nsource_count=1\nsource_0_name=custom\n";
    OnlinePreferences prefs;
    std::wstring error;
    for (const char* invalid : {"bad", "", "0", "17", "1x"})
    {
        const auto content = original + "SOURCE_COUNT = " + invalid + "\n";
        Write(path, content);
        Check(ReadOnline(path, prefs, error) && error.empty() && prefs.base == L"before" &&
              prefs.sources.empty() && Read(path) == content, "invalid last count selects defaults without rewriting");
    }

    Check(SaveBase(path, L"after", error) && ReadOnline(path, prefs, error) && prefs.base == L"after" &&
          prefs.sources.empty(), "base edit keeps invalid count semantics");
    const auto updated = Read(path);
    Check(updated.find("source_count=1\r\nsource_0_name=custom\r\nSOURCE_COUNT = 1x\r\n") != updated.npos,
          "base edit preserves duplicate source lines");
    Write(path, updated + "[Online]\nsource_count=1\n");
    Check(ReadOnline(path, prefs, error) && prefs.sources.size() == 1 && prefs.sources[0].name == L"custom",
          "later valid count restores the source list");
    Check(SaveSources(path, {{L"new", L"", true}}, error) && ReadOnline(path, prefs, error) &&
          prefs.base == L"after" && prefs.sources.size() == 1 && prefs.sources[0].name == L"new",
          "source edit replaces duplicate groups");
    const auto saved = Read(path);
    Check(saved.find("source_count=1") != saved.npos && saved.find("source_count=") == saved.rfind("source_count=") &&
          saved.find("SOURCE_COUNT") == saved.npos && saved.find("custom") == saved.npos,
          "source edit leaves one count and no stale source fields");
}

void CheckSettings(const fs::path& root)
{
    Check(root.is_absolute() && fs::create_directory(root), "fresh fixture directory required");
    const auto local = (root / L"local").wstring();
    const auto path = (root / L"YuaExtract.ini").wstring();
    const auto fallback = (root / L"local" / L"YuaExtract" / L"YuaExtract.ini").wstring();
    Check(ResolvePath(root.wstring(), local) == path && fs::is_empty(root), "portable probe cleanup");
    Check(ResolvePath({}, local) == fallback && ResolvePath({}, {}).empty(), "missing tool path");
    std::wstring error;
    OnlinePreferences prefs;
    Check(ReadOnline(path, prefs, error) && prefs.base.empty() && prefs.sources.empty(), "empty defaults");
    Check(SaveBase(fallback, L"https://example.org/", error), "create fallback directory");
    Check(ReadOnline(fallback, prefs, error) && prefs.base == L"https://example.org/", "read fallback");

    Write(path, "# note\n\n[other]\nbase=other\nsource_count=11\n[Online]\n BASE = old \n"
                "source_0_name=直连\nsource_0_enabled=False\nsource_0_prefix=\nSOURCE_COUNT=1\n"
                "source_5_future=keep\n[online]\nbase=stale\nsource_9_name=stale\n");
    Check(::SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_READONLY), "make read-only");
    Check(ResolvePath(root.wstring(), local) == fallback, "read-only portable config");
    Check(::SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL), "make writable");
    Check(ReadOnline(path, prefs, error) && prefs.base == L"old" && prefs.sources.size() == 1 &&
          prefs.sources[0].name == L"直连" && !prefs.sources[0].enabled, "old format");
    Check(SaveBase(path, L"new", error) && ReadOnline(path, prefs, error) && prefs.sources.size() == 1,
          "saving base preserves sources");
    Check(SaveSources(path, {{L"镜像", L"https://example.org/", true}}, error), "replace sources");
    Check(ReadOnline(path, prefs, error) && prefs.base == L"new" && prefs.sources.size() == 1 &&
          prefs.sources[0].name == L"镜像" && prefs.sources[0].enabled, "saving sources preserves base");
    const auto content = Read(path);
    Check(content.starts_with("\xEF\xBB\xBF# note\r\n\r\n[other]\r\nbase=other\r\nsource_count=11\r\n") &&
          content.find("source_5_future=keep") != content.npos && content.find("stale") == content.npos,
          "unrelated lines and duplicate groups");

    Write(path, "[online] ; comment\nbase=current\n[other] # unrelated\nbase=preserve\n"
                "source_count=5\nsource_0_name=keep\n[unfinished\nbase=untouched\n");
    Check(ReadOnline(path, prefs, error) && prefs.base == L"current" && prefs.sources.empty(),
          "section boundary with trailing comment");
    Check(SaveBase(path, L"updated", error) && SaveSources(path, {{L"direct", L"", true}}, error),
          "edit section with trailing comment");
    const auto edited = Read(path);
    Check(edited.find("[other] # unrelated\r\nbase=preserve\r\nsource_count=5\r\nsource_0_name=keep\r\n"
                      "[unfinished\r\nbase=untouched\r\n") != edited.npos &&
          edited.find("base=current") == edited.npos, "preserve unrelated sections");
    Check(!SaveSources(path, {}, error) &&
          !SaveSources(path, std::vector<Yua::Online::DownloadSource>(17), error) && Read(path) == edited,
          "prevent writing unreadable source counts");
    std::wstring broken = L"\xFEFF[online]\r\nbase=";
    broken.push_back(static_cast<wchar_t>(0xD800));
    const std::string malformed(reinterpret_cast<const char*>(broken.data()), broken.size() * sizeof(wchar_t));
    Write(path, malformed);
    Check(!ReadOnline(path, prefs, error) && !SaveBase(path, L"new", error) && Read(path) == malformed,
          "preserve malformed UTF-16 in the field being replaced");

    for (bool little : {false, true})
    {
        std::string bytes;
        for (wchar_t ch : std::wstring(L"\xFEFF[online]\r\nbase=中文\nsource_count=2\nsource_count=99999999999999999999999"))
        {
            bytes.push_back(static_cast<char>(little ? ch : ch >> 8));
            bytes.push_back(static_cast<char>(little ? ch >> 8 : ch));
        }
        Write(path, bytes);
        Check(ReadOnline(path, prefs, error) && prefs.base == L"中文" && prefs.sources.empty(),
              "UTF-16 and invalid duplicate count");
    }

    const auto original = Read(path);
    HANDLE busy = ::CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    Check(busy != INVALID_HANDLE_VALUE, "exclusive file");
    Check(!SaveBase(path, L"overwrite", error) && error.find(path) != error.npos, "read failure diagnostic");
    ::CloseHandle(busy);
    Check(!fs::exists(path + L".lock"), "release write lock");
    Write(path + L".lock", "other");
    Check(!SaveBase(path, L"overwrite", error) && error.find(path) != error.npos && Read(path + L".lock") == "other",
          "concurrent writer");
    fs::remove(path + L".lock");
    Check(!SaveBase(path, L"new\r\nsource_count=1", error) && Read(path) == original, "reject multiline value");
    Write(path, "\xFFinvalid");
    Check(!SaveBase(path, L"new", error) && !error.empty() && Read(path) == "\xFFinvalid", "preserve bad encoding");
    Write(path, "");
    Check(SaveBase(path, L"new", error) && error.empty(), "successful retry clears diagnostic");

    std::vector<Yua::Online::DownloadSource> sources(16);
    for (size_t i = 0; i < sources.size(); ++i) sources[i].name = L"source " + std::to_wstring(i);
    sources.back().enabled = false;
    Check(SaveSources(path, sources, error) && ReadOnline(path, prefs, error) && prefs.sources.size() == 16 &&
          prefs.sources.back().name == L"source 15" && !prefs.sources.back().enabled, "maximum source count");
    const auto fullList = Read(path);
    sources.back().name.push_back(L'\0');
    Check(!SaveSources(path, sources, error) && !error.empty() && Read(path) == fullList,
          "reject embedded NUL without replacing the source list");
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Check(argc == 2, "expected a new temporary directory");
        CheckStartup();
        CheckSettings(argv[1]);
        CheckDuplicateSourceCount(argv[1]);
        CheckBlockedReplacement(argv[1]);
        CheckLongPortablePaths(argv[1]);
        std::cout << "Desktop settings passed\n";
        return 0;
    }
    catch (const std::exception& ex)
    {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
