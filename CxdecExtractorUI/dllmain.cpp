#include <Windows.h>
#include <Shlwapi.h>

#include "BatchExtractorUI.h"
#include "BatchIpc.h"

#pragma comment(lib, "shlwapi.lib")

namespace
{
    constexpr size_t MaxPath = 1024u;
    UI::StartupContext g_Startup{};
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(lpReserved);

    switch (ul_reason_for_call)
    {
        case DLL_PROCESS_ATTACH:
        {
            constexpr const wchar_t CoreDllNameW[] = L"CxdecExtractor.dll";

            wchar_t moduleFullPath[MaxPath]{};
            ::GetModuleFileNameW(hModule, moduleFullPath, MaxPath);
            wchar_t* dllName = ::PathFindFileNameW(moduleFullPath);
            memcpy(dllName, CoreDllNameW, sizeof(CoreDllNameW));

            g_Startup.ModuleInstance = hModule;
            wchar_t pipeName[256]{};
            const DWORD pipeLength = ::GetEnvironmentVariableW(
                BatchIpc::PipeEnvironment, pipeName, _countof(pipeName));
            if (pipeLength > 0 && pipeLength < _countof(pipeName))
            {
                g_Startup.BatchPipe.assign(pipeName, pipeLength);
                // Only this process uses the endpoint.
                ::SetEnvironmentVariableW(BatchIpc::PipeEnvironment, nullptr);
            }
            const bool managed = !g_Startup.BatchPipe.empty();
            HMODULE coreBase = ::LoadLibraryW(moduleFullPath);
            g_Startup.Api.Module = coreBase;
            if (!coreBase)
            {
                g_Startup.StartupError = L"CxdecExtractor.dll 加载失败";
            }
            else
            {
                g_Startup.Api.ExtractPackageEx = (tExtractPackageExProc)::GetProcAddress(coreBase, "ExtractPackageEx");
                g_Startup.Api.SetExtractProgressCallback = (tSetExtractProgressCallbackProc)::GetProcAddress(coreBase, "SetExtractProgressCallback");
                if (managed)
                {
                    g_Startup.Api.ExtractPackageManaged = (tExtractPackageManagedProc)::GetProcAddress(coreBase, "ExtractPackageManaged");
                    g_Startup.Api.GetBatchExtractorReady = (tGetBatchExtractorReadyProc)::GetProcAddress(coreBase, "GetBatchExtractorReady");
                    if (!g_Startup.Api.ExtractPackageManaged || !g_Startup.Api.GetBatchExtractorReady ||
                        !g_Startup.Api.SetExtractProgressCallback)
                        g_Startup.StartupError = L"CxdecExtractor.dll 版本不匹配，请使用同一发行包中的完整组件。";
                }
                else if (!g_Startup.Api.ExtractPackageEx || !g_Startup.Api.SetExtractProgressCallback)
                    g_Startup.StartupError = L"CxdecExtractor.dll 缺少批量解包接口";
            }
            if (g_Startup.StartupError && !managed)
            {
                ::MessageBoxW(nullptr, g_Startup.StartupError, L"错误", MB_OK);
                break;
            }

            HANDLE thread = ::CreateThread(nullptr, 0u, UI::RunBatchExtractorUi, &g_Startup, 0u, nullptr);
            if (thread)
            {
                ::CloseHandle(thread);
            }
            break;
        }
        case DLL_THREAD_ATTACH:
        case DLL_THREAD_DETACH:
            break;
        case DLL_PROCESS_DETACH:
            break;
    }
    return TRUE;
}

extern "C" __declspec(dllexport) void Dummy()
{
}

