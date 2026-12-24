#include "DesktopWorkspace.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <semaphore>
#include <stdexcept>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace Yua;

// Keep this test independent of archive I/O. Only the path factories are used here.
namespace Yua::ExtensionSet
{
    std::wstring DefaultDraftDirectory(const std::wstring& root) { return JoinPath(root, kDraftFolderName); }
    std::wstring DefaultArchivePath(const std::wstring& root) { return JoinPath(DefaultDraftDirectory(root), kArchiveFileName); }
    std::wstring DefaultStaticHashDirectory(const std::wstring& root) { return JoinPath(root, kStaticHashFolderName); }
}

namespace
{
    void Check(bool condition, const char* failure)
    {
        if (!condition) throw std::runtime_error(failure);
    }

    std::binary_semaphore entered{0}, resume{0};
    std::atomic<bool> timedOut{false}, scannedB{false};

    MappingSummary ReadFixture(const std::wstring& path)
    {
        const auto workspace = fs::path(path).parent_path().filename();
        if (workspace == L"A")
        {
            entered.release();
            if (!resume.try_acquire_for(5s)) timedOut = true;
        }
        if (workspace == L"B") scannedB = true;
        if (workspace == L"error") throw std::runtime_error("fixture read failure");
        MappingSummary mapping;
        mapping.ok = true;
        mapping.message = workspace.wstring();
        return mapping;
    }

    void Test(const fs::path& root)
    {
        auto makeWorkspace = [&](const wchar_t* name) {
            const auto paths = BuildWorkspace((root / name / L"fixture.exe").wstring());
            fs::create_directories(paths.HashDir);
            return paths;
        };
        const auto a = makeWorkspace(L"A");
        const auto b = makeWorkspace(L"B");
        const auto c = makeWorkspace(L"C");
        const auto failing = makeWorkspace(L"error");
        const fs::path output = c.ExtractDir;
        fs::create_directories(output / "nested");
        std::ofstream(output / "one.txt") << "abc";
        std::ofstream(output / "nested" / "two.txt") << "defg";

        auto result = ProbeWorkspacePresence(c);
        Check(result.ExtractProbe.exists && result.HashProbe.exists && !result.RestoreProbe.exists &&
              result.ExtractProbe.topLevelEntries == 0, "presence should only read directory attributes");

        DesktopWorkspace workspace;
        workspace.SelectTarget(a.GameExe);
        workspace.Stage = 3;
        workspace.Meta.title = L"draft";
        workspace.SourceOverride = L"custom";
        workspace.HasDryRun = true;
        workspace.LastLoadVerdict = LoadVerdict::Verified;
        workspace.SelectTarget((root / "A" / "second.exe").wstring());
        Check(workspace.Stage == 3 && workspace.Meta.title == L"draft" && workspace.HasDryRun &&
              workspace.SourceOverride == L"custom", "same directory lost session state");
        workspace.SelectTarget(b.GameExe);
        workspace.ApplyProbe(result);
        Check(workspace.Paths.GameExe == b.GameExe && workspace.Stage == 0 && !workspace.HasDryRun &&
              workspace.Meta.title == L"fixture" && workspace.SourceOverride.empty() &&
              workspace.LastLoadVerdict == LoadVerdict::NotLoaded && !workspace.ExtractProbe.exists,
              "cross-directory selection retained old state or accepted an unrelated probe");
        workspace.SelectTarget(c.GameExe);
        Check(workspace.PresenceChanged(), "missing directory transition");
        workspace.RefreshPresence();
        Check(!workspace.PresenceChanged() && workspace.ExtractProbe.exists, "initial presence");
        workspace.SelectTarget({});
        Check(workspace.Paths.GameExe.empty() && workspace.DraftDir.empty() && workspace.Meta.title.empty() &&
              !workspace.ExtractProbe.exists, "target clear retained state");

        std::binary_semaphore ready{0};
        std::atomic<int> staleNotifications{0};
        WorkspaceProbeService service(ReadFixture);
        auto notify = [&] { ready.release(); };
        auto take = [&] {
            Check(ready.try_acquire_for(5s), "missing completion notification");
            Check(service.TryTake(result), "missing snapshot");
            Check(!service.TryTake(result), "duplicate snapshot");
        };
        Check(service.Request(c, false, notify), "queue shallow probe");
        take();
        Check(!result.Deep && result.ExtractProbe.topLevelEntries == 2 && result.ExtractProbe.files == 0 &&
              result.ExtractProbe.bytes == 0, "shallow probe should skip recursion");
        const auto firstGeneration = result.Generation;

        // A 正在读取时连续切到 B、C，确保 B 仍在队列中时就被 C 替换。
        auto stale = [&] { ++staleNotifications; };
        Check(service.Request(a, true, stale) && entered.try_acquire_for(5s), "A did not start");
        Check(service.Request(b, true, stale) && service.Request(c, true, notify), "queue B and C");
        resume.release();
        take();
        Check(!timedOut && !scannedB && staleNotifications == 0, "superseded scan or notification");
        Check(result.Generation > firstGeneration && result.Paths.GameDir == c.GameDir && result.Deep &&
              result.Mapping.message == L"C" && result.Error.empty(), "stale workspace snapshot");
        Check(result.ExtractProbe.files == 2 && result.ExtractProbe.bytes == 7, "incorrect recursive totals");

        Check(service.Request(failing, true, notify), "queue failed read");
        take();
        Check(!result.Error.empty(), "worker exception was lost");
        Check(service.Request(a, true, stale) && entered.try_acquire_for(5s), "worker did not recover");
        service.Cancel();
        resume.release();
        Check(service.Request(c, true, notify) && ready.try_acquire_for(5s), "probe after cancellation");
        Check(!timedOut && staleNotifications == 0, "cancelled request notified");
        service.Cancel();
        Check(!service.TryTake(result), "cancel retained an unread result");
        Check(service.Request(c, false, notify) && ready.try_acquire_for(5s), "probe before clearing target");
        service.Request({}, false);
        Check(!service.TryTake(result), "clearing target retained an unread result");

        Check(service.Request(c, true, notify) && ready.try_acquire_for(5s), "probe before shutdown");
        service.Stop();
        service.Stop();
        Check(!service.TryTake(result) && !service.Request(c, true), "stopped service accepted work or results");
    }
}

int main()
{
    try
    {
        const auto root = fs::current_path() / (L"workspace-probe-" + std::to_wstring(::GetCurrentProcessId()));
        Check(fs::create_directory(root), "fixture directory already exists");
        Test(root);
        fs::remove_all(root);
        std::cout << "pass workspace probe" << std::endl;
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
