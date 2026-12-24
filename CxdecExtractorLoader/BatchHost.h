#pragma once

#include "../Common/BatchIpc.h"
#include <sddl.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

namespace Yua::BatchHost
{
    struct Task
    {
        std::wstring path;
        BatchIpc::TaskState state = BatchIpc::TaskState::Queued;
        std::uint32_t current = 0, total = 0;
        std::wstring detail;
    };

    struct Snapshot
    {
        std::wstring sessionId, outputDir, state = L"idle", error;
        std::uint32_t batchId = 0;
        std::uint64_t revision = 0;
        bool busy = false;
        std::vector<Task> tasks;
    };

    inline bool AbsolutePath(const std::wstring& path)
    {
        return (path.size() >= 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/')) ||
               (path.size() > 2 && path[0] == L'\\' && path[1] == L'\\');
    }

    inline std::wstring FullPath(const std::wstring& path)
    {
        const DWORD size = ::GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
        if (!size || size > BatchIpc::MaxStringChars) return {};
        std::wstring result(size, L'\0');
        const DWORD written = ::GetFullPathNameW(path.c_str(), size, result.data(), nullptr);
        if (!written || written >= size) return {};
        result.resize(written);
        while (result.size() > 3 && (result.back() == L'\\' || result.back() == L'/')) result.pop_back();
        return result;
    }

    inline std::wstring FileName(const std::wstring& path)
    {
        return path.substr(path.find_last_of(L"\\/") + 1);
    }

    // UI calls only manipulate snapshots/commands. The worker owns all pipe I/O.
    // Polling the revision also recovers from a lost window wake-up notification.
    class Session
    {
    public:
        ~Session() { Shutdown(); }
        Snapshot Get() const { std::lock_guard lock(mutex_); return snapshot_; }
        bool Busy() const { std::lock_guard lock(mutex_); return snapshot_.busy; }
        const std::wstring& PipeName() const { return pipeName_; }

        bool AddFiles(const std::vector<std::wstring>& paths, std::wstring& error)
        {
            std::lock_guard lock(mutex_);
            if (snapshot_.busy) { error = L"请先停止当前批次并等待结束。"; return false; }
            auto tasks = snapshot_.state == L"idle" ? snapshot_.tasks : std::vector<Task>{};
            for (const auto& path : paths)
            {
                const std::wstring full = AbsolutePath(path) ? FullPath(path) : std::wstring();
                const std::wstring name = FileName(full);
                const DWORD attrs = full.empty() ? INVALID_FILE_ATTRIBUTES : ::GetFileAttributesW(full.c_str());
                if (name.size() < 5 || ::_wcsicmp(name.c_str() + name.size() - 4, L".xp3") != 0 ||
                    attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY))
                {
                    error = L"无法读取 XP3 文件的完整路径：" + path;
                    return false;
                }
                bool duplicate = false;
                for (const auto& task : tasks)
                {
                    if (::_wcsicmp(task.path.c_str(), full.c_str()) == 0) { duplicate = true; break; }
                    if (::_wcsicmp(FileName(task.path).c_str(), name.c_str()) == 0)
                    {
                        error = L"两个封包会写入同名输出目录，请分批选择：" + task.path + L"\n" + full;
                        return false;
                    }
                }
                if (!duplicate) tasks.push_back(Task{full});
            }
            if (tasks.size() > BatchIpc::MaxFiles)
            {
                error = L"每批最多选择 128 个封包。";
                return false;
            }
            snapshot_.tasks = std::move(tasks);
            snapshot_.state = L"idle";
            snapshot_.error.clear();
            ++snapshot_.revision;
            return true;
        }

        // Returns whether a new process needs launching. AttachProcess takes ownership.
        bool Begin(const std::wstring& exe, const std::wstring& output, bool& launch, std::wstring& error)
        {
            if (Busy()) { error = L"上一批次尚未停止写入，请等待结束。"; return false; }
            const auto before = Get();
            if (before.tasks.empty()) { error = L"请先选择 XP3 文件。"; return false; }
            std::vector<std::uint8_t> payload;
            if (!BatchIpc::PutString(payload, output)) { error = L"输出路径过长。"; return false; }
            BatchIpc::PutU32(payload, static_cast<std::uint32_t>(before.tasks.size()));
            for (const auto& task : before.tasks)
                if (!BatchIpc::PutString(payload, task.path)) { error = L"本批次路径总长度过大，请分批选择。"; return false; }
            launch = !live_.load() || !child_ || ::WaitForSingleObject(child_, 0) != WAIT_TIMEOUT ||
                     ::_wcsicmp(exe_.c_str(), exe.c_str()) != 0;
            if (launch)
            {
                Shutdown();
                if (!CreateEndpoint(error)) return false;
                exe_ = exe;
            }
            {
                std::lock_guard lock(mutex_);
                snapshot_.sessionId = pipeName_;
                snapshot_.batchId = ++nextBatch_;
                snapshot_.outputDir = output;
                snapshot_.state = L"preparing";
                snapshot_.error.clear();
                snapshot_.busy = true;
                for (auto& task : snapshot_.tasks)
                {
                    task.state = BatchIpc::TaskState::Queued;
                    task.current = task.total = 0;
                    task.detail.clear();
                }
                pending_ = true;
                cancel_ = false;
                accepted_ = false;
                startPayload_ = std::move(payload);
                readinessDeadline_ = ::GetTickCount64() + 60000;
                ++snapshot_.revision;
            }
            return true;
        }

        void AttachProcess(HANDLE process)
        {
            child_ = process;
            live_ = true;
            try { worker_ = std::thread([this] { Run(); }); }
            catch (...) { live_ = false; LaunchFailed(L"无法创建批量任务通信线程。"); }
        }

        void LaunchFailed(const std::wstring& error)
        {
            std::lock_guard lock(mutex_);
            pending_ = false;
            snapshot_.state = L"failed";
            snapshot_.error = error;
            snapshot_.busy = false;
            for (auto& task : snapshot_.tasks)
            {
                task.state = BatchIpc::TaskState::Failed;
                task.detail = error;
            }
            ++snapshot_.revision;
        }

        void Cancel()
        {
            std::lock_guard lock(mutex_);
            if (!snapshot_.busy || snapshot_.state == L"interrupted") return;
            cancel_ = true;
            cancelTime_ = ::GetTickCount64();
            if (!sent_)
            {
                pending_ = false;
                snapshot_.state = L"cancelled";
                snapshot_.busy = false;
                for (auto& task : snapshot_.tasks) task.state = BatchIpc::TaskState::Cancelled;
            }
            else snapshot_.state = L"cancelling";
            ++snapshot_.revision;
        }

        void Shutdown()
        {
            if (shutdown_) ::SetEvent(shutdown_);
            if (worker_.joinable()) worker_.join();
            Close(pipe_); Close(child_); Close(quiesced_); Close(shutdown_);
            live_ = false;
            ready_ = sent_ = pending_ = cancel_ = accepted_ = false;
            txSeq_ = rxSeq_ = 0;
        }

    private:
        static void Close(HANDLE& handle)
        {
            if (handle && handle != INVALID_HANDLE_VALUE) ::CloseHandle(handle);
            handle = nullptr;
        }

        bool CreateEndpoint(std::wstring& error)
        {
            GUID guid{};
            wchar_t id[40]{};
            if (FAILED(::CoCreateGuid(&guid)) || !::StringFromGUID2(guid, id, 40))
            { error = L"无法创建批量会话标识。"; return false; }
            pipeName_ = std::wstring(BatchIpc::PipePrefix) + id;
            HANDLE token = nullptr;
            DWORD bytes = 0;
            if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
            { error = L"无法读取当前用户。"; return false; }
            ::GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
            std::vector<BYTE> storage(bytes);
            const BOOL gotUser = ::GetTokenInformation(token, TokenUser, storage.data(), bytes, &bytes);
            ::CloseHandle(token);
            LPWSTR sid = nullptr;
            if (!gotUser || !::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid, &sid))
            { error = L"无法建立当前用户的通信权限。"; return false; }
            const std::wstring sddl = L"D:P(A;;GA;;;" + std::wstring(sid) + L")";
            ::LocalFree(sid);
            PSECURITY_DESCRIPTOR descriptor = nullptr;
            if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
            { error = L"无法建立批量通信权限。"; return false; }
            SECURITY_ATTRIBUTES sa{sizeof(sa), descriptor, FALSE};
            pipe_ = ::CreateNamedPipeW(pipeName_.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                      1, 65536, 65536, 0, &sa);
            quiesced_ = ::CreateEventW(&sa, TRUE, TRUE, BatchIpc::QuiescedEventName(pipeName_).c_str());
            ::LocalFree(descriptor);
            shutdown_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            if (pipe_ == INVALID_HANDLE_VALUE || !quiesced_ || !shutdown_)
            {
                error = L"无法创建批量任务通信通道。";
                Shutdown();
                return false;
            }
            return true;
        }

        bool Connect()
        {
            BatchIpc::Detail::Handle completed(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
            if (!completed.value) return false;
            OVERLAPPED io{}; io.hEvent = completed.value;
            if (!::ConnectNamedPipe(pipe_, &io))
            {
                const DWORD code = ::GetLastError();
                if (code != ERROR_PIPE_CONNECTED)
                {
                    if (code != ERROR_IO_PENDING) return false;
                    const HANDLE waits[] = {completed.value, shutdown_, child_};
                    const DWORD result = ::WaitForMultipleObjects(3, waits, FALSE, 10000);
                    if (result != WAIT_OBJECT_0) ::CancelIoEx(pipe_, &io);
                    DWORD ignored = 0;
                    if (!::GetOverlappedResult(pipe_, &io, &ignored, TRUE) || result != WAIT_OBJECT_0) return false;
                }
            }
            ULONG pid = 0;
            return ::GetNamedPipeClientProcessId(pipe_, &pid) && pid == ::GetProcessId(child_);
        }

        bool Send(BatchIpc::Kind kind, std::uint32_t batch, const std::vector<std::uint8_t>& payload = {})
        {
            return BatchIpc::WriteFrame(pipe_, {kind, batch, ++txSeq_, payload}, shutdown_, 5000) == BatchIpc::IoResult::Ok;
        }

        void Disconnect(const std::wstring& error)
        {
            // Closing the pipe requests cooperative cancellation in the child.
            ::DisconnectNamedPipe(pipe_);
            live_ = false;
            std::lock_guard lock(mutex_);
            if (snapshot_.busy)
            {
                snapshot_.state = sent_ ? L"interrupted" : L"failed";
                snapshot_.error = error;
                pending_ = false;
                for (auto& task : snapshot_.tasks)
                    if (task.state == BatchIpc::TaskState::Queued || task.state == BatchIpc::TaskState::Running)
                    { task.state = BatchIpc::TaskState::Failed; task.detail = error; }
            }
            snapshot_.busy = sent_ && ::WaitForSingleObject(child_, 0) == WAIT_TIMEOUT &&
                             ::WaitForSingleObject(quiesced_, 0) != WAIT_OBJECT_0;
            ++snapshot_.revision;
        }

        bool Receive(const BatchIpc::Frame& frame)
        {
            if (!frame.seq || frame.seq <= rxSeq_) return false;
            rxSeq_ = frame.seq;
            std::lock_guard lock(mutex_);
            BatchIpc::Reader reader{frame.payload};
            if (frame.kind == BatchIpc::Kind::Hello || frame.kind == BatchIpc::Kind::Ready)
            {
                if (frame.batchId || !reader.End()) return false;
                if (frame.kind == BatchIpc::Kind::Ready) ready_ = true;
                return true;
            }
            if (frame.kind == BatchIpc::Kind::Error)
            {
                std::wstring error;
                if (!reader.String(error) || !reader.End()) return false;
                if (frame.batchId && frame.batchId != snapshot_.batchId) return true;
                if (!snapshot_.busy && !sent_) return false; // A late startup error cannot undo cancellation.
                // Error is a startup/Start rejection, never an alternative to Finished.
                if (sent_ && (accepted_ || !frame.batchId ||
                    ::WaitForSingleObject(quiesced_, 0) != WAIT_OBJECT_0)) return false;
                snapshot_.state = L"failed"; snapshot_.error = error;
                snapshot_.busy = false; pending_ = sent_ = false;
                for (auto& task : snapshot_.tasks)
                {
                    task.state = BatchIpc::TaskState::Failed;
                    task.detail = error;
                }
                ++snapshot_.revision;
                return frame.batchId != 0;
            }
            if (frame.batchId != snapshot_.batchId) return true;
            if (!sent_) return false;
            if (frame.kind == BatchIpc::Kind::Started)
            {
                if (!reader.End()) return false;
                accepted_ = true;
                snapshot_.state = cancel_ ? L"cancelling" : L"running";
            }
            else if (frame.kind == BatchIpc::Kind::TaskUpdate)
            {
                std::uint32_t id, state, current, total;
                std::wstring detail;
                if (!reader.U32(id) || !reader.U32(state) || !reader.U32(current) || !reader.U32(total) ||
                    !reader.String(detail) || !reader.End() || !id || id > snapshot_.tasks.size() ||
                    state > static_cast<std::uint32_t>(BatchIpc::TaskState::Cancelled)) return false;
                auto& task = snapshot_.tasks[id - 1];
                if (task.state == BatchIpc::TaskState::Done || task.state == BatchIpc::TaskState::Failed ||
                    task.state == BatchIpc::TaskState::Cancelled) return true;
                task.state = static_cast<BatchIpc::TaskState>(state);
                task.current = current; task.total = total; task.detail = std::move(detail);
            }
            else if (frame.kind == BatchIpc::Kind::Finished)
            {
                std::uint32_t outcome;
                if (!reader.U32(outcome) || !reader.End() || outcome > static_cast<std::uint32_t>(BatchIpc::Outcome::Cancelled)) return false;
                for (const auto& task : snapshot_.tasks)
                    if (task.state == BatchIpc::TaskState::Running || task.state == BatchIpc::TaskState::Queued) return false;
                snapshot_.state = outcome == 0 ? L"completed" : outcome == 1 ? L"failed" : L"cancelled";
                snapshot_.busy = false; sent_ = false; cancel_ = false; accepted_ = false;
                snapshot_.error.clear();
            }
            else return false;
            ++snapshot_.revision;
            return true;
        }

        void Run()
        {
            try
            {
                if (!Connect()) { Disconnect(L"解包模块未能连接，请关闭该游戏并使用整套新版模块重试。"); return; }
                bool stopSent = false;
                for (;;)
                {
                    if (::WaitForSingleObject(shutdown_, 0) == WAIT_OBJECT_0) break;
                    std::vector<std::uint8_t> payload;
                    std::uint32_t batch = 0;
                    bool start = false, stop = false;
                    {
                        std::lock_guard lock(mutex_);
                        batch = snapshot_.batchId;
                        if (pending_ && ready_)
                        {
                            pending_ = false; sent_ = true; start = true; stopSent = false;
                            payload = startPayload_;
                            // Child resets quiesced before Started, and only publishes work after
                            // Started is written. DisconnectNamedPipe therefore fences future work.
                        }
                        else if (pending_ && ::GetTickCount64() >= readinessDeadline_)
                        {
                            pending_ = false; snapshot_.busy = false; snapshot_.state = L"failed";
                            snapshot_.error = L"等待游戏提取接口就绪超时。请进入游戏后重试，或检查游戏是否兼容。";
                            for (auto& task : snapshot_.tasks)
                            {
                                task.state = BatchIpc::TaskState::Failed;
                                task.detail = snapshot_.error;
                            }
                            ++snapshot_.revision;
                        }
                        stop = sent_ && cancel_ && !stopSent;
                        if (sent_ && cancel_ && ::GetTickCount64() - cancelTime_ > 10000 && snapshot_.error.empty())
                        {
                            snapshot_.error = L"正在等待当前资源返回，已写出的文件会保留。";
                            ++snapshot_.revision;
                        }
                    }
                    if (start && !Send(BatchIpc::Kind::Start, batch, payload)) break;
                    if (stop)
                    {
                        if (!Send(BatchIpc::Kind::Stop, batch)) break;
                        stopSent = true;
                    }
                    BatchIpc::Frame frame;
                    const auto result = BatchIpc::ReadFrame(pipe_, frame, shutdown_, 200);
                    if (result == BatchIpc::IoResult::Ok)
                    {
                        if (!Receive(frame)) break;
                    }
                    else if (result != BatchIpc::IoResult::Timeout) break;
                    else if (::WaitForSingleObject(child_, 0) == WAIT_OBJECT_0) break;
                }
                Disconnect(L"游戏退出或解包连接中断；未完成的任务已中断。等待停止写入后可重试。");
                // A disconnect is not proof that an in-flight resource stopped writing.
                const HANDLE waits[] = {quiesced_, child_, shutdown_};
                ::WaitForMultipleObjects(3, waits, FALSE, INFINITE);
                std::lock_guard lock(mutex_);
                snapshot_.busy = false;
                ++snapshot_.revision;
            }
            catch (...)
            {
                Disconnect(L"批量通信发生异常，请关闭游戏后重试。");
                const HANDLE waits[] = {quiesced_, child_, shutdown_};
                ::WaitForMultipleObjects(3, waits, FALSE, INFINITE);
                std::lock_guard lock(mutex_);
                snapshot_.busy = false;
                ++snapshot_.revision;
            }
            live_ = false;
        }

        mutable std::mutex mutex_;
        Snapshot snapshot_;
        std::thread worker_;
        std::atomic<bool> live_{false};
        HANDLE pipe_ = nullptr, child_ = nullptr, quiesced_ = nullptr, shutdown_ = nullptr;
        std::wstring pipeName_, exe_;
        std::vector<std::uint8_t> startPayload_;
        std::uint32_t nextBatch_ = 0, txSeq_ = 0, rxSeq_ = 0;
        bool ready_ = false, sent_ = false, pending_ = false, cancel_ = false, accepted_ = false;
        ULONGLONG readinessDeadline_ = 0, cancelTime_ = 0;
    };
}
