#pragma once

#include "HashNameRestorer.h"
#include "YuaExtractWorkspace.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace Yua
{
    struct WorkspaceProbeResult
    {
        WorkspacePaths Paths;
        bool Deep = false;
        std::uint64_t Generation = 0;
        DirProbe ExtractProbe;
        DirProbe HashProbe;
        DirProbe RestoreProbe;
        MappingSummary Mapping;
        std::wstring Error;
    };

    // 立即给出根目录存在性，所有枚举、递归和摘要读取均由后台服务负责。
    WorkspaceProbeResult ProbeWorkspacePresence(const WorkspacePaths& paths);

    class WorkspaceProbeService
    {
    public:
        using ReadMapping = MappingSummary (*)(const std::wstring&);
        explicit WorkspaceProbeService(ReadMapping readMapping = nullptr);
        ~WorkspaceProbeService();

        // 持有方串行调用。每次请求都淘汰上次的扫描及未领取结果。
        // notify 在后台线程调用，只发唤醒信号，不传递数据或等待持有方。
        bool Request(const WorkspacePaths& paths, bool deep, std::function<void()> notify = {});
        bool TryTake(WorkspaceProbeResult& result);
        void Cancel();
        void Stop();

    private:
        struct PendingProbe
        {
            WorkspaceProbeResult Result;
            std::function<void()> Notify;
        };

        void InvalidateLocked();
        void Run();

        ReadMapping readMapping_;
        std::mutex mutex_;
        std::condition_variable wake_;
        std::atomic<std::uint64_t> generation_{0};
        bool stopped_ = false;
        std::optional<PendingProbe> pending_;
        std::optional<WorkspaceProbeResult> ready_;
        std::thread worker_;
    };
}
