#include "../../CxdecExtractorLoader/BatchHost.h"
#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace BatchIpc;
using BatchIpc::Detail::Handle;
using Yua::BatchHost::Session;
using namespace std::chrono_literals;

std::wstring LateStartEvent(const std::wstring& pipe, const wchar_t* stage)
{
    return QuiescedEventName(pipe) + stage;
}

void Check(bool condition, const char* failure)
{
    if (!condition) throw std::runtime_error(failure);
}

template <typename Predicate>
void Wait(Predicate predicate, const char* failure)
{
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (!predicate() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(10ms);
    Check(predicate(), failure);
}

int Child(const std::wstring& name, const std::wstring& mode)
{
    Handle pipe(::CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    Handle quiesced(::OpenEventW(EVENT_MODIFY_STATE, FALSE, QuiescedEventName(name).c_str()));
    Check(pipe.value != INVALID_HANDLE_VALUE && quiesced.value, "child: opening channel");
    std::uint32_t seq = 0;
    const auto send = [&](Kind kind, std::uint32_t batchId = 0, const std::vector<std::uint8_t>& payload = {})
    {
        Check(WriteFrame(pipe.value, {kind, batchId, ++seq, payload}, nullptr, 3000) == IoResult::Ok, "child: sending frame");
    };
    const auto receive = [&](Kind kind)
    {
        Frame frame;
        Check(ReadFrame(pipe.value, frame, nullptr, 5000) == IoResult::Ok && frame.kind == kind, "child: receiving frame");
        return frame.batchId;
    };
    const auto task = [&](std::uint32_t batchId, TaskState state)
    {
        std::vector<std::uint8_t> payload;
        PutU32(payload, 1);
        PutU32(payload, static_cast<std::uint32_t>(state));
        PutU32(payload, 1);
        PutU32(payload, 2);
        Check(PutString(payload, L"fixture"), "child: task payload");
        send(Kind::TaskUpdate, batchId, payload);
    };
    const auto finish = [&](std::uint32_t batchId, Outcome outcome)
    {
        ::SetEvent(quiesced.value);
        std::vector<std::uint8_t> payload;
        PutU32(payload, static_cast<std::uint32_t>(outcome));
        send(Kind::Finished, batchId, payload);
    };
    send(Kind::Hello);
    send(Kind::Ready);

    if (mode == L"pre-cancel")
    {
        Frame unused;
        Check(ReadFrame(pipe.value, unused, nullptr, 600) == IoResult::Timeout, "child: cancelled batch sent Start");
        return 0;
    }

    const auto batchId = receive(Kind::Start);
    if (mode == L"late-start")
    {
        Handle received(::OpenEventW(EVENT_MODIFY_STATE, FALSE, LateStartEvent(name, L".received").c_str()));
        Handle finishAllowed(::OpenEventW(SYNCHRONIZE, FALSE, LateStartEvent(name, L".finish").c_str()));
        Check(received.value && finishAllowed.value && ::SetEvent(received.value), "child: signal that Start arrived");
        Check(receive(Kind::Stop) == batchId, "child: Stop batch mismatch");
        ::ResetEvent(quiesced.value);
        send(Kind::Started, batchId);
        Check(::WaitForSingleObject(finishAllowed.value, 5000) == WAIT_OBJECT_0, "child: wait to report result");
        task(batchId, TaskState::Cancelled);
        finish(batchId, Outcome::Cancelled);
    }
    else if (mode == L"old-message")
    {
        ::ResetEvent(quiesced.value);
        send(Kind::Started, batchId);
        task(batchId, TaskState::Done);
        finish(batchId, Outcome::Success);
        const auto nextBatch = receive(Kind::Start);
        Check(nextBatch != batchId, "child: batch id reused");
        ::ResetEvent(quiesced.value);
        send(Kind::Started, nextBatch);
        task(batchId, TaskState::Failed);
        std::this_thread::sleep_for(350ms);
        task(nextBatch, TaskState::Done);
        finish(nextBatch, Outcome::Success);
    }
    else if (mode == L"disconnect" || mode == L"process-exit")
    {
        ::ResetEvent(quiesced.value);
        send(Kind::Started, batchId);
        task(batchId, TaskState::Running);
        std::this_thread::sleep_for(100ms);
        ::CloseHandle(pipe.value);
        pipe.value = INVALID_HANDLE_VALUE;
        std::this_thread::sleep_for(1100ms);
        if (mode == L"disconnect") ::SetEvent(quiesced.value);
    }
    else if (mode == L"rejected")
    {
        std::vector<std::uint8_t> payload;
        Check(PutString(payload, L"archive moved"), "child: rejected payload");
        send(Kind::Error, batchId, payload);
    }
    std::this_thread::sleep_for(300ms);
    return 0;
}

HANDLE Launch(const Session& session, const std::wstring& mode)
{
    wchar_t image[MAX_PATH]{};
    Check(::GetModuleFileNameW(nullptr, image, MAX_PATH) > 0, "host: reading executable name");
    std::wstring arguments = L"\"" + std::wstring(image) + L"\" --child \"" + session.PipeName() + L"\" " + mode;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    Check(::CreateProcessW(image, arguments.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process), "host: launching child");
    ::CloseHandle(process.hThread);
    return process.hProcess;
}

void Host(const std::wstring& path, const std::wstring& mode)
{
    Session session;
    std::wstring error;
    bool launch = false;
    Check(session.AddFiles({path}, error), "host: adding fixture");
    Check(session.Begin(L"game.exe", L"C:\\fixture", launch, error) && launch, "host: beginning first batch");
    if (mode == L"pre-cancel") session.Cancel();
    Handle startReceived(nullptr);
    Handle finishAllowed(nullptr);
    if (mode == L"late-start")
    {
        startReceived.value = ::CreateEventW(nullptr, TRUE, FALSE, LateStartEvent(session.PipeName(), L".received").c_str());
        finishAllowed.value = ::CreateEventW(nullptr, TRUE, FALSE, LateStartEvent(session.PipeName(), L".finish").c_str());
        Check(startReceived.value && finishAllowed.value, "host: creating delayed start events");
    }
    Handle process(Launch(session, mode));
    HANDLE copy = nullptr;
    Check(::DuplicateHandle(::GetCurrentProcess(), process.value, ::GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS), "host: duplicating child handle");
    session.AttachProcess(copy);

    if (mode == L"pre-cancel")
    {
        Check(!session.Busy() && session.Get().state == L"cancelled", "host: pre-ready cancel did not settle");
    }
    else if (mode == L"late-start")
    {
        Check(::WaitForSingleObject(startReceived.value, 5000) == WAIT_OBJECT_0, "host: child did not receive Start");
        session.Cancel();
        auto cancelled = session.Get();
        Check(cancelled.state == L"cancelling" && cancelled.busy, "host: sent-batch cancel did not wait");
        Wait([&]() { return session.Get().revision > cancelled.revision; }, "host: missing delayed Started");
        Check(session.Get().state == L"cancelling" && session.Busy(), "host: delayed Started replaced cancelling");
        Check(::SetEvent(finishAllowed.value), "host: allow child to finish cancelling");
        Wait([&]() { return !session.Busy(); }, "host: missing cancellation finish");
        Check(session.Get().state == L"cancelled", "host: final state is not cancelled");
        Check(session.Get().tasks[0].state == TaskState::Cancelled, "host: task did not cancel");
    }
    else if (mode == L"old-message")
    {
        Wait([&]() { return session.Get().state == L"completed"; }, "host: first batch did not complete");
        Check(session.AddFiles({path}, error), "host: could not queue again");
        Check(session.Begin(L"game.exe", L"C:\\fixture", launch, error) && !launch, "host: live process was not reused");
        Wait([&]() { return session.Get().state == L"completed"; }, "host: second batch did not complete");
        Check(session.Get().tasks[0].state == TaskState::Done, "host: accepted message from previous batch");
    }
    else if (mode == L"disconnect" || mode == L"process-exit")
    {
        Wait([&]() { return session.Get().state == L"interrupted"; }, "host: did not acknowledge disconnect");
        Check(session.Busy(), "host: disconnected before child stopped writing");
        session.Cancel();
        Wait([&]() { return !session.Busy(); }, "host: did not release after quiesced");
        Check(session.Get().state == L"interrupted", "host: late cancel replaced terminal interrupted state");
    }
    else if (mode == L"rejected")
    {
        Wait([&]() { return session.Get().state == L"failed"; }, "host: start rejection did not fail");
        auto failed = session.Get();
        Check(!failed.busy && failed.error == L"archive moved", "host: rejected batch remained locked");
        Check(failed.tasks[0].state == TaskState::Failed, "host: rejected task remained queued");
    }

    Check(::WaitForSingleObject(process.value, 5000) == WAIT_OBJECT_0, "host: child did not finish");
    DWORD status;
    Check(::GetExitCodeProcess(process.value, &status) && status == 0, "host: child failed");
}

int wmain(int argc, wchar_t** argv)
{
    try
    {
        if (argc == 4 && std::wstring(argv[1]) == L"--child") return Child(argv[2], argv[3]);
        Check(argc == 3, "usage: session-lifecycle.exe <archive> <mode>");
        Host(argv[1], argv[2]);
        std::wcout << L"pass " << argv[2] << std::endl;
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << std::endl;
        return 1;
    }
}
