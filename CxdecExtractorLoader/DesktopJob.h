#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <mutex>
#include <string>

namespace Yua
{
    struct DesktopProgress
    {
        unsigned int Percent = 0;
        std::wstring Stage;
    };

    // UI 线程拥有任务和结果。每次启动分配独立的 WM_TIMER 代号，旧消息不能结束新任务。
    // worker 只检查 Cancelled、写进度和结果，完全退出后 UI 才能取结果或复用输入。
    class DesktopJob
    {
    public:
        DesktopJob() = default;
        ~DesktopJob();
        DesktopJob(const DesktopJob&) = delete;
        DesktopJob& operator=(const DesktopJob&) = delete;

        bool Start(HWND owner, LPTHREAD_START_ROUTINE run, void* input,
                   const std::wstring& stage, unsigned int percent = 0);
        bool Active() const { return thread_ != nullptr; }
        bool Matches(UINT_PTR id) const { return Active() && id == timer_; }
        bool TryFinish(UINT_PTR id);
        bool TryStop(DWORD timeout = 0);
        void Cancel();
        bool Cancelled() const { return cancelled_.load(); }

        void Report(unsigned int percent, const std::wstring& stage);
        DesktopProgress Snapshot() const;
        bool TakeProgress(DesktopProgress& progress);

    private:
        bool Join(DWORD timeout);

        HWND owner_ = nullptr;
        UINT_PTR timer_ = 0;
        HANDLE thread_ = nullptr;
        std::atomic<bool> cancelled_{false};
        mutable std::mutex mutex_;
        DesktopProgress progress_;
        bool changed_ = false;
    };
}
