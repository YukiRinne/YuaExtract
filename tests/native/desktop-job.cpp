#include "DesktopJob.h"

#include <chrono>
#include <iostream>
#include <semaphore>
#include <stdexcept>

using namespace std::chrono_literals;
using namespace Yua;

namespace
{
    void Check(bool ok, const char* failure)
    {
        if (!ok) throw std::runtime_error(failure);
    }

    struct Fixture
    {
        std::binary_semaphore ready{0};
        std::binary_semaphore resume{0};
        bool observedCancel = false;
        bool timedOut = false;
        DesktopJob job;
    };

    DWORD WINAPI BlockedWorker(void* input)
    {
        auto& fixture = *static_cast<Fixture*>(input);
        fixture.job.Report(10, L"first");
        fixture.job.Report(64, L"second");
        fixture.ready.release();
        fixture.timedOut = !fixture.resume.try_acquire_for(5s);
        fixture.observedCancel = fixture.job.Cancelled();
        fixture.job.Report(120, L"last");
        return 0;
    }

    UINT_PTR WaitForTimer(HWND window, const DesktopJob& job)
    {
        const ULONGLONG deadline = ::GetTickCount64() + 3000;
        while (::GetTickCount64() < deadline)
        {
            MSG message{};
            if (::PeekMessageW(&message, window, WM_TIMER, WM_TIMER, PM_REMOVE) && job.Matches(message.wParam))
                return message.wParam;
            ::MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_TIMER);
        }
        throw std::runtime_error("missing WM_TIMER");
    }

    void Test(HWND window)
    {
        Fixture fixture;
        auto& job = fixture.job;
        DesktopProgress progress;
        Check(!job.Start(nullptr, BlockedWorker, &fixture, L"bad") &&
              !job.Start(window, nullptr, &fixture, L"bad") && !job.Active(), "invalid start");
        auto start = [&] {
            Check(job.Start(window, BlockedWorker, &fixture, L"initial"), "start");
            Check(fixture.ready.try_acquire_for(3s), "worker not started");
            Check(job.Active() && !job.Cancelled(), "invalid initial state");
            Check(!job.Start(window, BlockedWorker, &fixture, L"duplicate"), "duplicate start");
            Check(job.TakeProgress(progress) && progress.Percent == 64 && progress.Stage == L"second" &&
                  !job.TakeProgress(progress), "progress not coalesced");
            return WaitForTimer(window, job);
        };
        const auto firstTimer = start();
        Check(!job.TryFinish(firstTimer), "completed before worker exit");
        Check(!job.TryStop() && job.Active() && job.Cancelled(), "cancel dropped live worker");
        fixture.resume.release();
        Check(job.TryStop(3000) && !job.Active() && !job.Matches(firstTimer) &&
              !fixture.timedOut && fixture.observedCancel, "join after cancellation");
        Check(!job.TakeProgress(progress) && job.TryStop(), "late progress after cancellation");

        const auto nextTimer = start();
        fixture.resume.release();
        Check(firstTimer != nextTimer && !job.TryFinish(firstTimer), "old timer accepted");
        const ULONGLONG deadline = ::GetTickCount64() + 3000;
        while (!job.TryFinish(nextTimer))
        {
            Check(::GetTickCount64() < deadline, "worker still active");
            ::Sleep(1);
        }
        Check(!fixture.timedOut && !fixture.observedCancel && !job.Active() &&
              !job.TryFinish(nextTimer) && !job.TakeProgress(progress), "repeated completion");
        const auto result = job.Snapshot();
        Check(result.Percent == 100 && result.Stage == L"last", "bad final snapshot");
    }
}

int main()
{
    HWND window = ::CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (!window) return 1;
    try
    {
        Test(window);
        ::DestroyWindow(window);
        std::cout << "pass desktop job" << std::endl;
        return 0;
    }
    catch (const std::exception& error)
    {
        ::DestroyWindow(window);
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
