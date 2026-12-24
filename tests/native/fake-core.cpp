#include <Windows.h>
#include "CxdecExtractor/ExtractApi.h"
#include <string>
static Engine::tExtractProgressCallback callback{};
static void* context{};
extern "C" BOOL WINAPI GetBatchExtractorReady() { return TRUE; }
extern "C" void WINAPI SetExtractProgressCallback(Engine::tExtractProgressCallback cb, void* ctx) {
  callback = cb;
  context = ctx;
}
extern "C" Engine::ManagedExtractResult WINAPI ExtractPackageManaged(
    const wchar_t* path, const wchar_t* out, unsigned int id, HANDLE cancel) {
  if (!std::wstring(out).ends_with(L"输出")) return Engine::ManagedExtractResult::Failed;
  if (!callback) return Engine::ManagedExtractResult::Failed;
  callback(id, path, Engine::ExtractTaskPreparing, 0, 10, L"准备", context);
  if (std::wstring(path).find(L"stop") != std::wstring::npos) {
    if (WaitForSingleObject(cancel, 10000) != WAIT_OBJECT_0) return Engine::ManagedExtractResult::Failed;
    Sleep(80);
    callback(id, path, Engine::ExtractTaskCancelled, 2, 10, L"已取消", context);
    return Engine::ManagedExtractResult::Cancelled;
  }
  if (std::wstring(path).find(L"bad") != std::wstring::npos) {
    callback(id, path, Engine::ExtractTaskFailed, 1, 10, L"错误:封包", context);
    return Engine::ManagedExtractResult::Failed;
  }
  callback(id, path, Engine::ExtractTaskCompleted, 10, 10, L"成功:星夜", context);
  return Engine::ManagedExtractResult::Success;
}
