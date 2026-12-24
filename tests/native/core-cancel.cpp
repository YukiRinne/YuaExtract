#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "ExtractCore.h"
#include <objbase.h>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace {
void Check(bool condition, const char* label)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s (GetLastError=%lu)\n", label, GetLastError());
        std::exit(1);
    }
}

tTJSVariant_S& Variant(tTJSVariant* variant) { return *reinterpret_cast<tTJSVariant_S*>(variant); }
const tTJSVariant_S& Variant(const tTJSVariant* variant) { return *reinterpret_cast<const tTJSVariant_S*>(variant); }
void __stdcall Clear(tTJSVariant* variant) { Variant(variant) = {}; }

struct IndexNode : tTJSDispatch
{
    tTJSVariant_S cells[4]{};
    tjs_int size;
    explicit IndexNode(tjs_int count) : size(count) {}
    tjs_error TJS_INTF_METHOD PropGet(tjs_uint32, const tjs_char* member, tjs_uint32*,
                                     tTJSVariant* result, iTJSDispatch2*) override
    {
        if (std::wstring_view(member) != L"count")
            return TJS_E_MEMBERNOTFOUND;
        Variant(result).vt = tvtInteger;
        Variant(result).Integer = size;
        return TJS_S_OK;
    }
    tjs_error TJS_INTF_METHOD PropGetByNum(tjs_uint32, tjs_int index,
                                          tTJSVariant* result, iTJSDispatch2*) override
    {
        if (index < 0 || index >= size)
            return TJS_E_MEMBERNOTFOUND;
        Variant(result) = cells[index];
        return TJS_S_OK;
    }
};

struct FixtureIndex
{
    IndexNode root{2};
    IndexNode files{4};
    IndexNode info[2]{IndexNode(2), IndexNode(2)};
    tjs_uint8 dirBytes[8]{0x31};
    tjs_uint8 fileBytes[2][32]{{0x51}, {0x52}};
    tTJSVariantOctet_S dirHash{8, 1, dirBytes};
    tTJSVariantOctet_S fileHash[2]{{32, 1, fileBytes[0]}, {32, 1, fileBytes[1]}};
    FixtureIndex()
    {
        AddOctet(root.cells[0], dirHash);
        AddObject(root.cells[1], files);
        for (unsigned int i = 0; i < 2; ++i)
        {
            AddOctet(files.cells[2 * i], fileHash[i]);
            AddObject(files.cells[2 * i + 1], info[i]);
            AddInteger(info[i].cells[0], i + 1);
            AddInteger(info[i].cells[1], 0);
        }
    }
    static void AddOctet(tTJSVariant_S& cell, tTJSVariantOctet_S& data)
    {
        cell.vt = tvtOctet;
        cell.Octet = reinterpret_cast<tTJSVariantOctet*>(&data);
    }
    static void AddObject(tTJSVariant_S& cell, IndexNode& node)
    {
        cell.vt = tvtObject;
        cell.Object = {&node, nullptr};
    }
    static void AddInteger(tTJSVariant_S& cell, tjs_int32 value)
    {
        cell.vt = tvtInteger;
        cell.Integer = value;
    }
};
FixtureIndex* g_index{};
unsigned int g_opened{};
bool g_failSecond{};
constexpr char kContents[] = "First entry payload";

tjs_error __cdecl GetIndex(tTJSVariant* result, const tTJSVariant*)
{
    FixtureIndex::AddObject(Variant(result), g_index->root);
    return TJS_S_OK;
}

IStream* __cdecl OpenResource(const tTJSString*, tjs_int64, tjs_uint32)
{
    ++g_opened;
    if (g_failSecond && g_opened == 2)
        return nullptr;
    IStream* stream{};
    Check(SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)), "create memory resource");
    ULONG bytes{};
    constexpr ULONG size = sizeof(kContents) - 1;
    Check(SUCCEEDED(stream->Write(kContents, size, &bytes)) && bytes == size, "write memory resource");
    Check(SUCCEEDED(stream->Seek({}, STREAM_SEEK_SET, nullptr)), "rewind memory resource");
    return stream;
}

// The fixture supplies the ABI used by the TVP adapter. Names are opaque to the core loop.
void __stdcall StringCtor(tTJSString* self) { reinterpret_cast<tTJSString_S*>(self)->Ptr = nullptr; }
void __stdcall StringFromText(tTJSString* self, const tjs_char*) { StringCtor(self); }
void __stdcall CopyString(tTJSString* self, const tTJSString&) { StringCtor(self); }
void __stdcall StringDtor(tTJSString*) {}
void __stdcall AppendString(tTJSString*, const tjs_char*) {}
tTJSString& __stdcall AssignString(tTJSString* self, const tTJSString&) { return *self; }
bool __stdcall IsEmpty(const tTJSString*) { return false; }
ttstr __stdcall Normalize(const ttstr&) { return ttstr(); }
void __stdcall VariantFromString(tTJSVariant* self, const tTJSString&) { Clear(self); }
tTJSVariantType __stdcall Type(tTJSVariant* self) { return Variant(self).vt; }
tTJSVariantClosure& __stdcall Closure(const tTJSVariant* self)
{
    return *reinterpret_cast<tTJSVariantClosure*>(&const_cast<tTJSVariant_S&>(Variant(self)).Object);
}
tTJSVariantOctet* __stdcall Octet(const tTJSVariant* self) { return Variant(self).Octet; }
tTVInteger __stdcall Integer(const tTJSVariant* self) { return Variant(self).Integer; }
tjs_uint __stdcall OctetLength(const tTJSVariantOctet* self)
{
    return reinterpret_cast<const tTJSVariantOctet_S*>(self)->Length;
}
const tjs_uint8* __stdcall OctetData(const tTJSVariantOctet* self)
{
    return reinterpret_cast<const tTJSVariantOctet_S*>(self)->Data;
}

struct FixtureExporter : iTVPFunctionExporter
{
    bool TJS_INTF_METHOD QueryFunctions(const tjs_char**, void**, tjs_uint) override { return false; }
    bool TJS_INTF_METHOD QueryFunctionsByNarrowString(const char** names, void** out, tjs_uint count) override
    {
        for (tjs_uint i = 0; i < count; ++i)
        {
            out[i] = Find(names[i]);
            if (!out[i])
                return false;
        }
        return true;
    }
    static void* Find(std::string_view name)
    {
        static const std::pair<std::string_view, void*> bindings[] = {
            {"tTJSString::tTJSString()", (void*)StringCtor},
            {"tTJSString::tTJSString(const tTJSString &)", (void*)CopyString},
            {"tTJSString::tTJSString(const tjs_char *)", (void*)StringFromText},
            {"tTJSString::~ tTJSString()", (void*)StringDtor},
            {"void tTJSString::operator +=(const tjs_char *)", (void*)AppendString},
            {"tTJSString & tTJSString::operator =(const tTJSString &)", (void*)AssignString},
            {"bool tTJSString::IsEmpty() const", (void*)IsEmpty},
            {"ttstr ::TVPNormalizeStorageName(const ttstr &)", (void*)Normalize},
            {"tTJSVariant::tTJSVariant()", (void*)Clear},
            {"tTJSVariant::tTJSVariant(const tTJSString &)", (void*)VariantFromString},
            {"tTJSVariant::~ tTJSVariant()", (void*)Clear},
            {"void tTJSVariant::Clear()", (void*)Clear},
            {"tTJSVariantType tTJSVariant::Type()", (void*)Type},
            {"tTJSVariantClosure & tTJSVariant::AsObjectClosureNoAddRef() const", (void*)Closure},
            {"tTJSVariantOctet * tTJSVariant::AsOctetNoAddRef() const", (void*)Octet},
            {"tTVInteger tTJSVariant::AsInteger() const", (void*)Integer},
            {"tjs_uint tTJSVariantOctet::GetLength() const", (void*)OctetLength},
            {"const tjs_uint8 * tTJSVariantOctet::GetData() const", (void*)OctetData},
        };
        for (const auto& [signature, fn] : bindings)
            if (name == signature)
                return fn;
        std::fprintf(stderr, "Unexpected TVP import: %.*s\n", static_cast<int>(name.size()), name.data());
        std::exit(1);
    }
};

struct ObservedProgress
{
    HANDLE cancel{};
    bool cancelAfterFirst{};
    unsigned int cancelled{};
    unsigned int completed{};
    unsigned int failed{};
    std::wstring failure;
    HANDLE firstFileOpen{};
    HANDLE resume{};
};
void WINAPI Report(unsigned int taskId, const wchar_t*, unsigned int state, unsigned int current,
                   unsigned int total, const wchar_t* detail, void* opaque)
{
    auto& progress = *static_cast<ObservedProgress*>(opaque);
    Check(taskId == 42, "task ID survives callback");
    if (state == Engine::ExtractTaskExtracting && current == 1 && progress.cancelAfterFirst)
        Check(SetEvent(progress.cancel), "signal cancellation after first file");
    if (state == Engine::ExtractTaskExtracting && current == 1 && progress.firstFileOpen)
    {
        const HANDLE ready = progress.firstFileOpen;
        progress.firstFileOpen = nullptr;
        Check(SetEvent(ready), "signal first resource written");
        Check(WaitForSingleObject(progress.resume, 20000) == WAIT_OBJECT_0, "resume legacy extraction");
    }
    if (state == Engine::ExtractTaskCancelled)
    {
        Check(current == 1 && total == 2, "cancelled progress is one of two");
        ++progress.cancelled;
    }
    if (state == Engine::ExtractTaskCompleted)
        ++progress.completed;
    if (state == Engine::ExtractTaskFailed)
    {
        ++progress.failed;
        progress.failure = detail;
    }
}
}

namespace Engine {
struct ExtractCoreTestAccess
{
    static void BindFixture(ExtractCore& core)
    {
        core.mCreateIndexFunc = GetIndex;
        core.mCreateStreamFunc = OpenResource;
    }
};
}

int wmain(int argc, wchar_t** argv)
{
    FixtureIndex index;
    g_index = &index;
    FixtureExporter exporter;
    Check(TVPInitImportStub(&exporter), "initialize fake TVP imports");
    Engine::ExtractCore core;
    Engine::ExtractCoreTestAccess::BindFixture(core);
    if (argc == 4 && std::wstring_view(argv[1]) == L"--legacy")
    {
        const std::wstring events = argv[3];
        const HANDLE ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, (events + L"-ready").c_str());
        const HANDLE resume = OpenEventW(SYNCHRONIZE, FALSE, (events + L"-resume").c_str());
        Check(ready && resume, "open legacy test events");
        const std::filesystem::path root = argv[2];
        std::filesystem::create_directory(root / L"legacy-logs");
        core.SetLoggerDirectory((root / L"legacy-logs").wstring());
        core.SetOutputDirectory(root.wstring());
        ObservedProgress legacy{};
        legacy.firstFileOpen = ready;
        legacy.resume = resume;
        core.SetProgressCallback(Report, &legacy);
        Check(core.ExtractPackage((root / L"archive.xp3").wstring(), 42), "legacy extraction finishes");
        Check(g_opened == 2, "legacy extraction opened both entries");
        CloseHandle(resume);
        CloseHandle(ready);
        return 0;
    }

    const auto root = std::filesystem::current_path() / L"core-fixture";
    std::filesystem::create_directory(root);
    core.SetLoggerDirectory(root.wstring());
    const auto package = (root / L"archive.xp3").wstring();
    ObservedProgress progress{CreateEventW(nullptr, TRUE, FALSE, nullptr), true};
    Check(progress.cancel != nullptr, "create cancel event");
    core.SetProgressCallback(Report, &progress);
    const auto checkOutput = [](const std::filesystem::path& output, unsigned int expected) {
        unsigned int count = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(output / L"archive"))
        {
            if (!entry.is_regular_file())
                continue;
            std::ifstream in(entry.path(), std::ios::binary);
            std::string contents{std::istreambuf_iterator<char>(in), {}};
            Check(contents == kContents, "preserve complete output bytes");
            ++count;
        }
        Check(count == expected, "expected number of files written");
    };
    bool cancelled = false;
    auto output = root / L"cancelled";
    Check(!core.ExtractPackageTo(package, output.wstring(), 42, progress.cancel, &cancelled) && cancelled,
          "return cancellation result");
    Check(progress.cancelled == 1 && progress.completed == 0 && g_opened == 1,
          "publish cancellation before opening second entry");
    checkOutput(output, 1);
    std::ifstream table(output / L"archive.alst", std::ios::binary);
    const std::string tableBytes{std::istreambuf_iterator<char>(table), {}};
    Check(tableBytes.size() > 2 && tableBytes.ends_with(std::string("\r\0\n\0", 4)), "flush partial mapping on cancel");
    table.close();

    Check(ResetEvent(progress.cancel), "reset cancellation");
    progress.cancelAfterFirst = false;
    cancelled = false;
    Check(core.ExtractPackageTo(package, output.wstring(), 42, progress.cancel, &cancelled) && !cancelled,
          "same output directory is usable immediately after cancellation");
    Check(progress.cancelled == 1 && progress.completed == 1 && g_opened == 3,
          "publish successful control result");
    checkOutput(output, 2);

    // Fail after opening the real mapping and verify the same output can be reused.
    output = root / L"failure";
    g_opened = 0;
    g_failSecond = true;
    Check(!core.ExtractPackageTo(package, output.wstring(), 42) && g_opened == 2,
          "fixture fails while extracting second resource");
    g_failSecond = false;
    Check(core.ExtractPackageTo(package, output.wstring(), 42),
          "same output directory is usable immediately after failure");

    const std::wstring events = L"Local\\YuaExtract.CoreTest." + std::to_wstring(GetCurrentProcessId());
    const HANDLE firstFileOpen = CreateEventW(nullptr, TRUE, FALSE, (events + L"-ready").c_str());
    const HANDLE resume = CreateEventW(nullptr, TRUE, FALSE, (events + L"-resume").c_str());
    Check(firstFileOpen && resume, "create legacy test events");
    wchar_t image[MAX_PATH]{};
    Check(GetModuleFileNameW(nullptr, image, MAX_PATH) > 0, "get legacy process image");
    auto arguments = L"\"" + std::wstring(image) + L"\" --legacy \"" + root.wstring() + L"\" " + events;
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION child{};
    Check(CreateProcessW(image, arguments.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                         &startup, &child),
          "launch legacy process");
    CloseHandle(child.hThread);
    HANDLE waitHandles[] = {firstFileOpen, child.hProcess};
    Check(WaitForMultipleObjects(2, waitHandles, FALSE, 10000) == WAIT_OBJECT_0, "legacy process holds output");
    const auto shared = root / L"Extractor_Output";
    const auto alias = root / L"EXTRACTOR_OUTPUT" / L".";
    const auto mapping = shared / L"archive.alst";
    const auto readMapping = [&]() {
        std::ifstream in(mapping, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const auto firstMapping = readMapping();
    Check(firstMapping.size() > 2, "legacy process wrote a mapping");
    checkOutput(shared, 1);
    g_opened = 0;
    progress.failed = 0;
    Check(!core.ExtractPackageTo(package, alias.wstring(), 42) && g_opened == 0,
          "managed extraction refuses the busy directory alias before opening any resource");
    Check(progress.failed == 1 && progress.failure.find(L"同一输出目录") != std::wstring::npos,
          "managed extraction reports output contention");
    Check(readMapping() == firstMapping, "managed rejection leaves the live legacy mapping intact");
    Check(core.ExtractPackageTo(package, (root / L"independent").wstring(), 42),
          "different output directory can extract while legacy is busy");
    Check(SetEvent(resume), "allow legacy process to finish");
    Check(WaitForSingleObject(child.hProcess, 10000) == WAIT_OBJECT_0, "legacy process exited");
    DWORD childStatus{};
    Check(GetExitCodeProcess(child.hProcess, &childStatus) && childStatus == 0, "legacy process succeeded");
    Check(core.ExtractPackageTo(package, alias.wstring(), 42), "managed extraction can reuse released output");
    checkOutput(shared, 2);
    CloseHandle(child.hProcess);
    CloseHandle(resume);
    CloseHandle(firstFileOpen);
    CloseHandle(progress.cancel);
    std::puts("PASS: real extraction preserves partial output on cancel, rejects cross-process contention, and releases the output after cancellation, failure, and success");
}
