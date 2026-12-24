#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>
#include <string>

#include "../CxdecExtractor/ExtractApi.h"

namespace UI
{
    struct CoreApi
    {
        HMODULE Module;
        tExtractPackageExProc ExtractPackageEx;
        tSetExtractProgressCallbackProc SetExtractProgressCallback;
        tExtractPackageManagedProc ExtractPackageManaged;
        tGetBatchExtractorReadyProc GetBatchExtractorReady;
    };

    struct StartupContext
    {
        HINSTANCE ModuleInstance;
        CoreApi Api;
        std::wstring BatchPipe;
        const wchar_t* StartupError{};
    };

    DWORD WINAPI RunBatchExtractorUi(LPVOID parameter);
}
