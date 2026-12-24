#include "DesktopWorkspace.h"

#include <utility>

namespace Yua
{
    // 目标 exe 名去扩展名：图2 的「游戏名称」默认值（设计稿 §8.2）。
    std::wstring ExeStem(const std::wstring& path)
    {
        const size_t slash = path.find_last_of(L"\\/");
        std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
        const size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0)
        {
            name.resize(dot);
        }
        return name;
    }

    void DesktopWorkspace::SelectTarget(const std::wstring& exePath)
    {
        auto next = BuildWorkspace(exePath);
        if (next.GameDir.empty() || _wcsicmp(Paths.GameDir.c_str(), next.GameDir.c_str()) != 0)
        {
            *this = DesktopWorkspace{};
            Meta.title = ExeStem(next.GameExe);
        }
        Paths = std::move(next);
        if (!Paths.GameDir.empty())
        {
            DraftDir = ExtensionSet::DefaultDraftDirectory(Paths.GameDir);
            DraftArchive = ExtensionSet::DefaultArchivePath(Paths.GameDir);
            StaticHashDir = ExtensionSet::DefaultStaticHashDirectory(Paths.GameDir);
        }
    }

    bool DesktopWorkspace::PresenceChanged() const
    {
        if (Paths.GameDir.empty()) return false;
        const auto presence = ProbeWorkspacePresence(Paths);
        return ExtractProbe.exists != presence.ExtractProbe.exists ||
               HashProbe.exists != presence.HashProbe.exists ||
               RestoreProbe.exists != presence.RestoreProbe.exists;
    }

    void DesktopWorkspace::RefreshPresence()
    {
        auto presence = ProbeWorkspacePresence(Paths);
        // 同一工作区刷新时保留已知的计数，直到新统计完成。目录消失则立即清空。
        if (!presence.ExtractProbe.exists || !ExtractProbe.exists) ExtractProbe = std::move(presence.ExtractProbe);
        if (!presence.RestoreProbe.exists || !RestoreProbe.exists) RestoreProbe = std::move(presence.RestoreProbe);
        if (!presence.HashProbe.exists || !HashProbe.exists)
        {
            HashProbe = std::move(presence.HashProbe);
            Mapping = {};
        }
    }

    void DesktopWorkspace::ApplyProbe(WorkspaceProbeResult result)
    {
        if (Paths.GameExe != result.Paths.GameExe || !result.Error.empty()) return;
        ExtractProbe = std::move(result.ExtractProbe);
        HashProbe = std::move(result.HashProbe);
        RestoreProbe = std::move(result.RestoreProbe);
        Mapping = std::move(result.Mapping);
    }
}
