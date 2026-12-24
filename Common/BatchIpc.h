#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace BatchIpc
{
    inline constexpr wchar_t PipeEnvironment[] = L"YUA_BATCH_PIPE";
    inline constexpr wchar_t PipePrefix[] = L"\\\\.\\pipe\\YuaBatch-";
    inline constexpr std::uint32_t Magic = 0x42415559u; // YUAB
    inline constexpr std::uint32_t Version = 1;
    inline constexpr std::uint32_t HeaderBytes = 24;
    inline constexpr std::uint32_t MaxFrameBytes = 256u * 1024u;
    inline constexpr std::uint32_t MaxFiles = 128;
    inline constexpr std::uint32_t MaxStringChars = 32767;

    enum class Kind : std::uint32_t
    {
        Hello = 1, Ready, Start, Stop, Started, TaskUpdate, Finished, Error
    };

    enum class TaskState : std::uint32_t { Queued, Running, Done, Failed, Cancelled };
    enum class Outcome : std::uint32_t { Success, Failed, Cancelled };
    enum class IoResult { Ok, Timeout, Closed, Invalid };

    struct Frame
    {
        Kind kind{};
        std::uint32_t batchId{};
        std::uint32_t seq{};
        std::vector<std::uint8_t> payload;
    };

    inline std::wstring QuiescedEventName(std::wstring_view pipeName)
    {
        return L"Local\\" + std::wstring(pipeName.substr(pipeName.find_last_of(L'\\') + 1)) + L"-quiesced";
    }

    inline void PutU32(std::vector<std::uint8_t>& buffer, std::uint32_t value)
    {
        for (unsigned int shift = 0; shift < 32; shift += 8)
            buffer.push_back(static_cast<std::uint8_t>(value >> shift));
    }

    inline bool PutString(std::vector<std::uint8_t>& buffer, std::wstring_view value)
    {
        static_assert(sizeof(wchar_t) == 2);
        if (value.size() > MaxStringChars || value.find(L'\0') != value.npos ||
            buffer.size() + 4 + 2 * value.size() > MaxFrameBytes - HeaderBytes)
            return false;
        PutU32(buffer, static_cast<std::uint32_t>(value.size()));
        for (const wchar_t ch : value)
        {
            buffer.push_back(static_cast<std::uint8_t>(ch));
            buffer.push_back(static_cast<std::uint8_t>(ch >> 8));
        }
        return true;
    }

    struct Reader
    {
        const std::vector<std::uint8_t>& buffer;
        size_t pos{};

        bool U32(std::uint32_t& value)
        {
            if (buffer.size() - pos < 4)
                return false;
            value = 0;
            for (unsigned int shift = 0; shift < 32; shift += 8)
                value |= static_cast<std::uint32_t>(buffer[pos++]) << shift;
            return true;
        }

        bool String(std::wstring& value)
        {
            std::uint32_t length;
            if (!U32(length) || length > MaxStringChars || buffer.size() - pos < 2u * length)
                return false;
            value.clear();
            value.reserve(length);
            for (std::uint32_t i = 0; i < length; ++i)
            {
                const wchar_t ch = static_cast<wchar_t>(buffer[pos] | (buffer[pos + 1] << 8));
                pos += 2;
                if (ch == L'\0')
                    return false;
                value.push_back(ch);
            }
            return true;
        }

        bool End() const { return pos == buffer.size(); }
    };

    namespace Detail
    {
        inline IoResult Transfer(HANDLE pipe, void* data, DWORD size, bool write,
                                 HANDLE stop, HANDLE completed, ULONGLONG deadline)
        {
            auto* bytes = static_cast<std::uint8_t*>(data);
            for (DWORD done = 0; done < size;)
            {
                OVERLAPPED io{};
                io.hEvent = completed;
                ::ResetEvent(completed);
                DWORD count = 0;
                const BOOL immediate = write
                    ? ::WriteFile(pipe, bytes + done, size - done, &count, &io)
                    : ::ReadFile(pipe, bytes + done, size - done, &count, &io);
                if (!immediate)
                {
                    if (::GetLastError() != ERROR_IO_PENDING)
                        return IoResult::Closed;
                    const ULONGLONG now = ::GetTickCount64();
                    const DWORD remaining = deadline == 0 ? INFINITE
                        : (now >= deadline ? 0u : static_cast<DWORD>(deadline - now));
                    const HANDLE waits[] = {completed, stop};
                    const DWORD result = ::WaitForMultipleObjects(stop ? 2 : 1, waits, FALSE, remaining);
                    if (result != WAIT_OBJECT_0)
                    {
                        ::CancelIoEx(pipe, &io);
                        // A read that won the race against a timeout still owns bytes in the stream.
                        if (::GetOverlappedResult(pipe, &io, &count, TRUE) && result == WAIT_TIMEOUT && count)
                        {
                            done += count;
                            continue;
                        }
                        return result == WAIT_TIMEOUT && !done ? IoResult::Timeout : IoResult::Closed;
                    }
                    if (!::GetOverlappedResult(pipe, &io, &count, FALSE))
                        return IoResult::Closed;
                }
                if (!count)
                    return IoResult::Closed;
                done += count;
            }
            return IoResult::Ok;
        }

        struct Handle
        {
            HANDLE value;
            ~Handle() { if (value && value != INVALID_HANDLE_VALUE) ::CloseHandle(value); }
            Handle(const Handle&) = delete;
            Handle& operator=(const Handle&) = delete;
            explicit Handle(HANDLE handle) : value(handle) {}
        };
    }

    // Byte mode with overlapped handles. Use one reader and one writer per connection.
    inline IoResult ReadFrame(HANDLE pipe, Frame& frame, HANDLE stop = nullptr, DWORD timeout = INFINITE)
    {
        Detail::Handle completed(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!completed.value)
            return IoResult::Closed;
        std::vector<std::uint8_t> header(HeaderBytes);
        const ULONGLONG deadline = timeout == INFINITE ? 0 : ::GetTickCount64() + timeout;
        const auto result = Detail::Transfer(pipe, header.data(), HeaderBytes, false, stop, completed.value, deadline);
        if (result != IoResult::Ok)
            return result;
        Reader reader{header};
        std::uint32_t magic, version, kind, size;
        if (!reader.U32(magic) || !reader.U32(version) || !reader.U32(kind) ||
            !reader.U32(size) || !reader.U32(frame.batchId) || !reader.U32(frame.seq) ||
            magic != Magic || version != Version || kind < static_cast<std::uint32_t>(Kind::Hello) ||
            kind > static_cast<std::uint32_t>(Kind::Error) || size > MaxFrameBytes - HeaderBytes)
            return IoResult::Invalid;
        frame.kind = static_cast<Kind>(kind);
        frame.payload.resize(size);
        return Detail::Transfer(pipe, frame.payload.data(), size, false, stop, completed.value, deadline) == IoResult::Ok
            ? IoResult::Ok : IoResult::Closed;
    }

    inline IoResult WriteFrame(HANDLE pipe, const Frame& frame, HANDLE stop = nullptr, DWORD timeout = INFINITE)
    {
        if (frame.payload.size() > MaxFrameBytes - HeaderBytes)
            return IoResult::Invalid;
        Detail::Handle completed(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!completed.value)
            return IoResult::Closed;
        std::vector<std::uint8_t> bytes;
        bytes.reserve(HeaderBytes + frame.payload.size());
        PutU32(bytes, Magic);
        PutU32(bytes, Version);
        PutU32(bytes, static_cast<std::uint32_t>(frame.kind));
        PutU32(bytes, static_cast<std::uint32_t>(frame.payload.size()));
        PutU32(bytes, frame.batchId);
        PutU32(bytes, frame.seq);
        for (const auto byte : frame.payload)
            bytes.push_back(byte);
        const ULONGLONG deadline = timeout == INFINITE ? 0 : ::GetTickCount64() + timeout;
        return Detail::Transfer(pipe, bytes.data(), static_cast<DWORD>(bytes.size()), true, stop, completed.value, deadline);
    }
}
