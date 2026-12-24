#include "DesktopJob.h"

#include <algorithm>

namespace Yua
{
    namespace
    {
        // 窗口的固定定时器使用小整数。不同窗口和不同任务共享此序列。
        UINT_PTR NextTimer()
        {
            static std::atomic<UINT_PTR> next{0x10000};
            UINT_PTR id = next.fetch_add(1);
            while (id < 0x10000) id = next.fetch_add(1);
            return id;
        }
    }

    DesktopJob::~DesktopJob()
    {
        if (!Active()) return;
        // 弹窗异常退出后，最后一个 shared_ptr 可能由工作线程在返回前释放。
        if (::GetThreadId(thread_) == ::GetCurrentThreadId())
        {
            ::CloseHandle(thread_);
            return;
        }
        TryStop(INFINITE);
    }

    bool DesktopJob::Start(HWND owner, LPTHREAD_START_ROUTINE run, void* input,
                           const std::wstring& stage, unsigned int percent)
    {
        if (Active() || !owner || !run || !::IsWindow(owner)) return false;
        progress_ = {std::min(percent, 100u), stage};
        changed_ = false;
        cancelled_ = false;
        // 先确认 UI 能取回进度和结果，避免线程启动后因通知丢失而永久占用状态。
        const UINT_PTR timer = NextTimer();
        if (!::SetTimer(owner, timer, 100, nullptr)) return false;
        timer_ = timer;
        owner_ = owner;
        thread_ = ::CreateThread(nullptr, 0, run, input, 0, nullptr);
        if (!thread_)
        {
            ::KillTimer(owner_, timer_);
            timer_ = 0;
            owner_ = nullptr;
            return false;
        }
        ::SetThreadPriority(thread_, THREAD_PRIORITY_BELOW_NORMAL);
        return true;
    }

    bool DesktopJob::Join(DWORD timeout)
    {
        if (::WaitForSingleObject(thread_, timeout) != WAIT_OBJECT_0) return false;
        ::KillTimer(owner_, timer_);
        ::CloseHandle(thread_);
        timer_ = 0;
        owner_ = nullptr;
        thread_ = nullptr;
        return true;
    }

    bool DesktopJob::TryFinish(UINT_PTR id)
    {
        return Matches(id) && Join(0);
    }

    bool DesktopJob::TryStop(DWORD timeout)
    {
        if (!Active()) return true;
        Cancel();
        return Join(timeout);
    }

    void DesktopJob::Cancel()
    {
        cancelled_ = true;
    }

    void DesktopJob::Report(unsigned int percent, const std::wstring& stage)
    {
        std::lock_guard guard(mutex_);
        progress_ = {std::min(percent, 100u), stage};
        changed_ = true;
    }

    DesktopProgress DesktopJob::Snapshot() const
    {
        std::lock_guard guard(mutex_);
        return progress_;
    }

    bool DesktopJob::TakeProgress(DesktopProgress& progress)
    {
        std::lock_guard guard(mutex_);
        if (!Active() || !changed_ || Cancelled()) return false;
        progress = progress_;
        changed_ = false;
        return true;
    }
}
