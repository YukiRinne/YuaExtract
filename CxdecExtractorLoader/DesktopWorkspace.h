#pragma once

#include "ExtensionSet.h"
#include "WorkspaceProbeService.h"

namespace Yua
{
    enum class LoadVerdict
    {
        NotLoaded = 0,
        Verified = 1,   // 通过归属校验（exe 摘要命中 / 盐一致）
        Unverified = 2, // 用户确认后放宽 allowUnverified 放行
        Rejected = 3    // 明确拒绝加载
    };

    std::wstring ExeStem(const std::wstring& path);

    // 工作区以目录为边界。同目录内改选程序时，保留本轮草稿和步骤。
    struct DesktopWorkspace
    {
        WorkspacePaths Paths;
        DirProbe ExtractProbe;
        DirProbe HashProbe;
        DirProbe RestoreProbe;
        MappingSummary Mapping;

        int Stage = 0;
        std::wstring StageNote;
        std::wstring DraftDir;
        std::wstring DraftArchive;
        std::wstring StaticHashDir;
        std::wstring SourceOverride;
        std::wstring TestSourceOverride;
        ExtensionSet::Meta Meta;
        std::wstring MakeNote;
        std::wstring LastGenerateNote;
        std::wstring LastTestNote;
        std::wstring LastStaticNote;
        std::wstring LastLoadNote;
        LoadVerdict LastLoadVerdict = LoadVerdict::NotLoaded;
        bool HasGenerate = false;
        bool HasDryRun = false;
        bool HasStatic = false;

        void SelectTarget(const std::wstring& exePath);
        bool PresenceChanged() const;
        void RefreshPresence();
        void ApplyProbe(WorkspaceProbeResult result);
    };
}
