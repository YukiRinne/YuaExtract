#include "WorkspaceProbeService.h"

#include <utility>

namespace Yua
{
WorkspaceProbeResult ProbeWorkspacePresence(const WorkspacePaths& paths)
{
    WorkspaceProbeResult result;
    result.Paths = paths;
    if (!paths.GameDir.empty())
    {
        result.ExtractProbe = ProbeDirectoryPresence(paths.ExtractDir);
        result.HashProbe = ProbeDirectoryPresence(paths.HashDir);
        result.RestoreProbe = ProbeDirectoryPresence(paths.RestoreDir);
    }
    return result;
}

WorkspaceProbeService::WorkspaceProbeService(ReadMapping readMapping) : readMapping_(readMapping)
{
}

WorkspaceProbeService::~WorkspaceProbeService()
{
    Stop();
}

void WorkspaceProbeService::InvalidateLocked()
{
    ++generation_;
    pending_.reset();
    ready_.reset();
}

bool WorkspaceProbeService::Request(const WorkspacePaths& paths, bool deep, std::function<void()> notify)
{
    {
        std::lock_guard lock(mutex_);
        if (stopped_) return false;
        InvalidateLocked();
        if (paths.GameDir.empty()) return true;

        try
        {
            PendingProbe& request = pending_.emplace();
            request.Result.Paths = paths;
            request.Result.Deep = deep;
            request.Result.Generation = generation_.load();
            request.Notify = std::move(notify);
            if (!worker_.joinable())
            {
                worker_ = std::thread(&WorkspaceProbeService::Run, this);
            }
        }
        catch (...)
        {
            pending_.reset();
            return false;
        }
    }
    wake_.notify_one();
    return true;
}

bool WorkspaceProbeService::TryTake(WorkspaceProbeResult& result)
{
    std::lock_guard lock(mutex_);
    if (!ready_) return false;
    result = std::move(*ready_);
    ready_.reset();
    return true;
}

void WorkspaceProbeService::Cancel()
{
    std::lock_guard lock(mutex_);
    InvalidateLocked();
}

void WorkspaceProbeService::Stop()
{
    {
        std::lock_guard lock(mutex_);
        if (stopped_) return;
        stopped_ = true;
        InvalidateLocked();
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
}

void WorkspaceProbeService::Run()
{
    for (;;)
    {
        PendingProbe request;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopped_ || pending_.has_value(); });
            if (stopped_) return;
            request = std::move(*pending_);
            pending_.reset();
        }

        WorkspaceProbeResult& result = request.Result;
        const auto cancelled = [this, generation = result.Generation]
        {
            return generation_.load(std::memory_order_relaxed) != generation;
        };
        try
        {
            result.ExtractProbe = ProbeDirectory(result.Paths.ExtractDir, result.Deep, cancelled);
            result.HashProbe = ProbeDirectory(result.Paths.HashDir, result.Deep, cancelled);
            result.RestoreProbe = ProbeDirectory(result.Paths.RestoreDir, result.Deep, cancelled);
            if (readMapping_ && result.HashProbe.exists && result.HashProbe.error.empty() && !cancelled())
            {
                result.Mapping = readMapping_(result.Paths.HashDir);
            }
        }
        catch (...)
        {
            result.Error = L"读取工作区状态时发生异常";
        }

        // 回调可能在扫描期间切换工作区之后才返回。发布与新请求共用一把锁，
        // 所以即使旧通知晚到，领取时也只可能拿到当前代的快照。
        {
            std::lock_guard lock(mutex_);
            if (cancelled()) continue;
            ready_ = std::move(result);
        }
        if (request.Notify)
        {
            try { request.Notify(); }
            catch (...) { /* 结果仍由服务持有，等待下次 TryTake。 */ }
        }
    }
}
}
