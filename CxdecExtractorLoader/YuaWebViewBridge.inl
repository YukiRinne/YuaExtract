// YuaExtract 主界面的 WebView2 桥（实现文件，被 YuaExtractMainWindow.cpp 包含）。
//
// 放在 .inl 而不是独立 .cpp：这里要用到 YuaExtractMainWindow.cpp 匿名命名空间里的
// UiContext 与全部动作函数（OnStep1 / OnSetGenerate / OnAuxClean ...）。另起一个 cpp
// 就得把这些全部导出成公开接口，改动面反而更大。
//
// 设计约束（与 ARCHITECTURE.md §1.2 一致）：
//   · 所有 ICoreWebView2* 调用都只发生在 UI 线程（窗口过程里）；后台线程只往
//     加锁的队列里塞 JSON，再 PostMessage 叫醒 UI 线程。
//   · 只信任 https://yua.local/ 这一个源；导航 / 新窗口 / 资源 / 消息四处都查。
//   · 外壳缺失、WebView2 起不来时**退回纯 Win32 界面**，不伪造任何宿主事件。
//   · 传给 JS 的每条事件都是 C++ 侧的真实状态（探测结果 / 任务进度 / 库清单），
//     前端据此渲染；这里不造演示数据。

#include "RestoreReportStats.h"

namespace Bridge
{
    using namespace DesktopProtocol;

    constexpr UINT kPushMessage = WM_APP + 0x5D0; // UI 线程派发队列里的 HostEvent
    constexpr wchar_t kVirtualHost[] = L"yua.local";
    constexpr wchar_t kOriginPrefix[] = L"https://yua.local/";
    constexpr wchar_t kHostClass[] = L"YuaExtractWebHostWindow";
    constexpr UINT kFallbackMessage = WM_APP + 0x5D1;
    constexpr UINT_PTR kHandshakeTimer = 5;
    constexpr UINT kHandshakeTimeoutMs = 15000;

    long long NowMilliseconds()
    {
        FILETIME fileTime{};
        ::GetSystemTimeAsFileTime(&fileTime);
        const unsigned long long ticks =
            (static_cast<unsigned long long>(fileTime.dwHighDateTime) << 32) | fileTime.dwLowDateTime;
        return static_cast<long long>(ticks / 10000ull) - 11644473600000ll;
    }

    // ---------- 状态 ----------

    struct OnlineWork
    {
        enum class Kind
        {
            Index,
            Download
        };

        Kind kind = Kind::Index;
        std::wstring base;
        std::wstring usedSource;
        bool force = false;
        ExtensionSet::LibraryEntry entry;
        bool ok = false;
        std::wstring error;
        std::wstring detail;
        std::vector<ExtensionSet::LibraryEntry> entries;
        DesktopJob lifecycle;

        const wchar_t* JobName() const
        {
            return kind == Kind::Download ? L"online-download" : L"online-index";
        }
    };

    struct State
    {
        bool attached = false;
        bool comInitialized = false;
        bool hostCreated = false;
        bool ready = false; // 只由当前页面的 ready 消息置位。
        ULONGLONG handshakeDeadline = 0;
        std::wstring fallback;
        bool resourceFilterAdded = false;
        HWND main = nullptr;
        HWND host = nullptr;
        ICoreWebView2Environment* environment = nullptr;
        ICoreWebView2Controller* controller = nullptr;
        ICoreWebView2* webview = nullptr;
        UiContext* context = nullptr;
        std::mutex queueMutex;
        HWND subscriber = nullptr;
        std::vector<std::string> pending;
        std::wstring lastWorkspace;
        std::wstring lastLibrary;
        // 最近一次**成功**拉取的远端索引（仅 UI 线程读写，不加新锁；失败不清空旧值）。
        // 覆盖保护必须使用下载/安装时刻的本地库，不能缓存拉索引时的状态。
        std::vector<ExtensionSet::LibraryEntry> remoteEntries;
        std::unique_ptr<OnlineWork> online;
        bool pushPosted = false;
        ULONGLONG closeReplyDeadline = 0;
        bool closeConfirmed = false;
    };

    State& S()
    {
        static State state;
        return state;
    }

    bool UsingWebView()
    {
        return S().hostCreated;
    }

    // 重载间隙保留任务结果，由下一页或回退后的原生界面处理一次。
    bool AwaitingPage()
    {
        return UsingWebView() && !S().ready;
    }

    bool OnlineWorkActive()
    {
        return S().online != nullptr;
    }

    DesktopJob* ActiveJob(UiContext& context)
    {
        if (context.Job.Lifecycle.Active()) return &context.Job.Lifecycle;
        const auto& work = S().online;
        return work ? &work->lifecycle : nullptr;
    }

    bool TryStopOnlineWork(DWORD timeout)
    {
        auto& work = S().online;
        if (!work) return true;
        if (!work->lifecycle.TryStop(timeout)) return false;
        work.reset();
        return true;
    }

    void FailClosed(const wchar_t* reason, const wchar_t* title, const std::wstring& body, HRESULT hr = S_OK);

    bool ConfirmClose(HWND owner, const wchar_t* message)
    {
        State& state = S();
        if (state.closeConfirmed)
        {
            state.closeConfirmed = false;
            return true;
        }
        // 重载期间宿主窗口仍在，但页面已退订，必须用原生确认框。
        if (!state.ready) return Host::Confirm(owner, message, L"确认关闭");
        // 只在用户再次尝试关窗时兜底。等用户阅读弹窗期间不能自行切换视图。
        const auto now = ::GetTickCount64();
        if (state.closeReplyDeadline && now >= state.closeReplyDeadline)
        {
            FailClosed(L"close-timeout", L"网页未响应上一次关闭请求。", L"已切换到 Win32 界面。");
            return Host::Confirm(owner, message, L"确认关闭");
        }
        if (!state.closeReplyDeadline) state.closeReplyDeadline = now + kHandshakeTimeoutMs;
        RequestConfirm(L"close-app", L"确认关闭", message, L"确认关闭", L"取消", true);
        return false;
    }

    // 后台日志可能在关窗时已拿到回调指针。订阅目标和消息队列共用同一把锁，
    // 回调无须读取 UI 线程拥有的 COM 指针，也不依赖窗口的销毁顺序。
    void SetSubscriber(HWND window)
    {
        State& state = S();
        std::lock_guard guard(state.queueMutex);
        state.subscriber = window;
        state.pending.clear();
        state.pushPosted = false;
    }

    void Emit(const std::string& json)
    {
        State& state = S();
        std::lock_guard guard(state.queueMutex);
        if (!state.subscriber) return;
        state.pending.push_back(json);
        if (!state.pushPosted)
        {
            state.pushPosted = ::PostMessageW(state.subscriber, kPushMessage, 0, 0) != FALSE;
        }
    }

    void HandlePush(UiContext& context)
    {
        State& state = S();
        if (!state.ready || !state.webview || state.context != &context) return;
        std::vector<std::string> batch;
        {
            std::lock_guard guard(state.queueMutex);
            batch.swap(state.pending);
            state.pushPosted = false;
        }
        for (const auto& json : batch)
        {
            const HRESULT result = state.webview->PostWebMessageAsJson(ToWide(json).c_str());
            if (FAILED(result))
            {
                FailClosed(L"post-message", L"无法向 WebView2 发送界面消息。", L"已切换到 Win32 界面。", result);
                return;
            }
        }
    }

    void EndSubscription()
    {
        State& state = S();
        state.ready = false;
        state.closeReplyDeadline = 0;
        state.closeConfirmed = false;
        SetSubscriber(nullptr);
    }

    // 导航时重置订阅，旧页面未读的消息和待确认的关闭请求随页面一起失效。
    void BeginHandshake()
    {
        State& state = S();
        EndSubscription();
        state.handshakeDeadline = ::GetTickCount64() + kHandshakeTimeoutMs;
        ::SetTimer(state.main, kHandshakeTimer, kHandshakeTimeoutMs, nullptr);
    }

    // ---------- 快照 ----------

    std::wstring FileLabel(const std::wstring& path)
    {
        const size_t slash = path.find_last_of(L"\\/");
        return slash == std::wstring::npos ? path : path.substr(slash + 1);
    }

    const wchar_t* ModeText(ActiveMode mode)
    {
        switch (mode)
        {
            case ActiveMode::SetExtract: return L"extension";
            case ActiveMode::SetCrack: return L"studio";
            default: return L"classic";
        }
    }

    const wchar_t* JobKindText(JobKind kind)
    {
        switch (kind)
        {
            case JobKind::Generate: return L"generate-set";
            case JobKind::StaticHash: return L"static-table";
            case JobKind::DryRun: return L"dry-run";
            default: return L"legacy";
        }
    }

    // ---------- 还原报告统计 ----------
    //
    // RestoreReport.txt 只有还原窗口会写；主界面只读它开头 64 KiB 抽统计三行
    // （哈希名文件 / 已还原 / 还原成功率，口径见 RestoreReportStats.h）。
    // 没有报告是常态（还没跑过还原），不算失败；报告存在但读不出 / 解析不出时
    // 如实报 absent（上层写 null/0），绝不编数字。

    struct RestoreStats
    {
        bool present = false;
        unsigned int restored = 0u;
        unsigned int hashed = 0u;
        unsigned int ratePercent = 0u;
    };

    RestoreStats LoadRestoreStats(const std::wstring& path, bool logFailures)
    {
        RestoreStats stats;
        if (path.empty() ||
            ::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            return stats;
        }
        const std::wstring text = Yua::ReadRestoreReportHead(path);
        bool ok = false;
        const wchar_t* why = L"";
        if (text.empty())
        {
            why = L"读不出内容";
        }
        else
        {
            Yua::ParseRestoreReportStats(text, stats.present, stats.restored, stats.hashed, stats.ratePercent);
            ok = stats.present;
            if (!ok)
            {
                why = L"统计三行解析不出";
            }
        }
        if (logFailures)
        {
            // 快照会被定时器反复推：同一份报告的失败只记一行，恢复成功后复位。
            // 本函数只在 UI 线程跑，函数内静态标记是安全的。
            static std::wstring lastFailedPath;
            static bool lastFailureLogged = false;
            if (!ok)
            {
                if (!lastFailureLogged || lastFailedPath != path)
                {
                    lastFailedPath = path;
                    lastFailureLogged = true;
                    Host::LogLine(Log::Level::Warn, std::wstring(L"[YuaExtract] 还原报告") + why + L"：" + path);
                }
            }
            else
            {
                lastFailureLogged = false;
            }
        }
        return stats;
    }

    std::string WorkspaceJson(const UiContext& context)
    {
        const bool reportExists = !context.Workspace.Paths.RestoreReport.empty() &&
                                  ::GetFileAttributesW(context.Workspace.Paths.RestoreReport.c_str()) !=
                                      INVALID_FILE_ATTRIBUTES;
        const wchar_t* attribution = L"none";
        if (context.Workspace.LastLoadVerdict == LoadVerdict::Verified)
        {
            attribution = L"passed";
        }
        else if (context.Workspace.LastLoadVerdict == LoadVerdict::Unverified)
        {
            attribution = L"forced";
        }
        else if (context.Workspace.LastLoadVerdict == LoadVerdict::Rejected)
        {
            attribution = L"rejected";
        }

        const std::wstring title = context.Workspace.Paths.GameExe.empty()
                                       ? std::wstring()
                                       : [&context]() {
                                             std::wstring name = FileLabel(context.Workspace.Paths.GameExe);
                                             if (name.size() > 4u &&
                                                 _wcsicmp(name.c_str() + name.size() - 4u, L".exe") == 0)
                                             {
                                                 name.resize(name.size() - 4u);
                                             }
                                             return name;
                                         }();

        // 还原率只有还原窗口自己知道（它写 RestoreReport.txt）。报告存在且统计三行
        // 解析得出来时取真实数字；不存在或解析失败如实报 null/0，前端显示"尚未开始"，
        // 不编造百分比。
        const RestoreStats restore = LoadRestoreStats(context.Workspace.Paths.RestoreReport, true);

        const std::string snapshot = JsonObject({
            { "type", JsonString(L"workspace") },
            { "workspace",
              JsonObject({
                  { "exe", context.Workspace.Paths.GameExe.empty() ? "null" : JsonString(context.Workspace.Paths.GameExe) },
                  { "title", title.empty() ? "null" : JsonString(title) },
                  { "publisher",
                    context.SelectedPublisher.empty() ? "null" : JsonString(context.SelectedPublisher) },
                  { "workspace", context.Workspace.Paths.GameDir.empty() ? "null" : JsonString(context.Workspace.Paths.GameDir) },
                  { "extractDir", context.Workspace.Paths.ExtractDir.empty() ? "null" : JsonString(context.Workspace.Paths.ExtractDir) },
                  { "hashDir", context.Workspace.Paths.HashDir.empty() ? "null" : JsonString(context.Workspace.Paths.HashDir) },
                  { "restoreDir", context.Workspace.Paths.RestoreDir.empty() ? "null" : JsonString(context.Workspace.Paths.RestoreDir) },
                  { "reportPath",
                    context.Workspace.Paths.RestoreReport.empty() ? "null" : JsonString(context.Workspace.Paths.RestoreReport) },
                  { "staticHashDir", context.Workspace.StaticHashDir.empty() ? "null" : JsonString(context.Workspace.StaticHashDir) },
                  { "extractReady", JsonBool(context.Workspace.ExtractProbe.exists) },
                  { "hashReady",
                    JsonBool(context.Workspace.HashProbe.exists &&
                             (context.Workspace.Mapping.directoryEntries > 0 || context.Workspace.Mapping.fileNameEntries > 0)) },
                  { "hashDirEntries", JsonNumber(static_cast<long long>(context.Workspace.HashProbe.topLevelEntries)) },
                  { "hashFileEntries",
                    JsonNumber(static_cast<long long>(context.Workspace.Mapping.directoryEntries +
                                                      context.Workspace.Mapping.fileNameEntries)) },
                  { "restoreReady", JsonBool(context.Workspace.RestoreProbe.exists) },
                  { "staticReady", JsonBool(StaticHashReady(context)) },
                  { "attribution", JsonString(attribution) },
                  { "restoreRate",
                    restore.present ? JsonDouble(restore.ratePercent / 100.0) : std::string("null") },
                  { "restoredCount",
                    restore.present ? JsonNumber(static_cast<long long>(restore.restored)) : JsonNumber(0) },
                  { "hashedCount",
                    restore.present ? JsonNumber(static_cast<long long>(restore.hashed)) : JsonNumber(0) },
                  { "reportReady", JsonBool(reportExists) },
              }) },
        });
        return snapshot;
    }

    std::string LibraryEntryJson(const ExtensionSet::LibraryEntry& entry)
    {
        return JsonObject({
            { "id", JsonString(entry.publisher + L"/" + entry.title) },
            { "publisher", JsonString(entry.publisher) },
            { "title", JsonString(entry.title) },
            // 档案 META（贡献者/版本/留言）只在 rules.int 里；列表页用不到，
            // 需要时走 notes（readNotes）读全文，避免每次刷新库都解一遍所有档案。
            { "contributor", JsonString(L"") },
            { "version", JsonString(L"") },
            { "date", JsonString(L"") },
            { "comment", JsonString(L"") },
            { "entryCount", JsonNumber(static_cast<long long>(entry.entryCount)) },
            { "dirCount", JsonNumber(static_cast<long long>(entry.directoryCount)) },
            { "fileCount", JsonNumber(static_cast<long long>(entry.fileCount)) },
            { "exceptions", JsonNumber(static_cast<long long>(entry.exceptionCount)) },
            { "archiveSha", JsonString(entry.archiveDigest) },
            { "targetSha", JsonString(entry.exeDigest) },
            { "siblingSha", JsonString(entry.siblingDigest) },
            { "saltSha", JsonString(entry.saltDigest) },
            { "generatedAt", JsonString(entry.generatedAt) },
            { "installedAt", JsonString(entry.installedAt) },
            { "source", JsonString(entry.source) },
            { "path", JsonString(entry.archivePath) },
        });
    }

    std::string LibraryJson(const UiContext& context)
    {
        std::vector<std::string> entries;
        entries.reserve(context.Catalog.entries.size());
        for (const auto& entry : context.Catalog.entries)
        {
            entries.push_back(LibraryEntryJson(entry));
        }
        return JsonObject({
            { "type", JsonString(L"library") },
            { "entries", JsonArray(entries) },
        });
    }

    std::string DownloadSourcesArrayJson(const std::vector<Online::DownloadSource>& sources)
    {
        std::vector<std::string> items;
        items.reserve(sources.size());
        for (const auto& src : sources)
        {
            items.push_back(JsonObject({
                { "name", JsonString(src.name) },
                { "prefix", JsonString(src.prefix) },
                { "enabled", JsonBool(src.enabled) },
            }));
        }
        return JsonArray(items);
    }

    std::string HelloJson(const UiContext& context)
    {
        const BuildFingerprint& fingerprint = SelfFingerprint();
        return JsonObject({
            { "type", JsonString(L"hello") },
            { "info",
              JsonObject({
                  { "product", JsonString(Host::kProductName) },
                  { "version", JsonString(Host::kProductVersion) },
                  { "loaderDir", JsonString(Host::LoaderDirectory()) },
                  { "logDir", JsonString(Host::LogDirectory()) },
                  { "moduleDir", JsonString(JoinPath(Host::LoaderDirectory(), L"CxdecExtractordll")) },
                  { "libraryRoot", JsonString(context.LibraryRoot) },
                  { "fingerprint",
                    JsonObject({
                        { "fileName", JsonString(fingerprint.FileName) },
                        { "size", JsonNumber(static_cast<long long>(fingerprint.Size)) },
                        { "modified", JsonString(fingerprint.Modified) },
                        { "sha256", JsonString(fingerprint.Sha256) },
                    }) },
                  { "onlineBase", JsonString(Online::ResolveRepositoryBase()) },
                  { "defaultOnlineBase", JsonString(Online::DefaultRepositoryBase()) },
                  { "downloadSources", DownloadSourcesArrayJson(Online::LoadDownloadSources()) },
              }) },
        });
    }

    std::string TabIdText(int tabId)
    {
        switch (tabId)
        {
            case IDC_YUA_TAB_MAKE_SET: return "make";
            case IDC_YUA_TAB_SET: return "library";
            case IDC_YUA_TAB_ABOUT: return "about";
            default: return "home";
        }
    }

    std::wstring LogLevelText(Log::Level level)
    {
        switch (level)
        {
            case Log::Level::Debug: return L"debug";
            case Log::Level::Warn: return L"warn";
            case Log::Level::Error: return L"error";
            default: return L"info";
        }
    }

    // 通知：与真实状态比对后去重，避免定时器把同一份快照反复推给前端。
    void NotifyWorkspace(UiContext& context)
    {
        if (!UsingWebView())
        {
            return;
        }
        const std::string json = WorkspaceJson(context);
        const std::wstring wide = ToWide(json);
        if (wide == S().lastWorkspace)
        {
            return;
        }
        S().lastWorkspace = wide;
        Emit(json);
    }

    void NotifyLibrary(UiContext& context)
    {
        if (!UsingWebView())
        {
            return;
        }
        const std::string json = LibraryJson(context);
        const std::wstring wide = ToWide(json);
        if (wide == S().lastLibrary)
        {
            return;
        }
        S().lastLibrary = wide;
        Emit(json);
    }

    void NotifyUi(UiContext& context, const wchar_t* reason)
    {
        if (!UsingWebView())
        {
            return;
        }
        std::vector<std::pair<std::string, std::string>> patch;
        const std::wstring what = reason ? reason : L"";
        // 页签和日志栏由壳管理，只有原生界面的显式切换才通知壳。
        if (what == L"tab")
        {
            patch.emplace_back("tab", JsonString(ToWide(TabIdText(context.ActiveTab))));
        }
        if (what == L"logOpen")
        {
            patch.emplace_back("logOpen", JsonBool(context.LogVisible));
        }
        if (what.empty() || what == L"mode")
        {
            patch.emplace_back("mode", JsonString(ModeText(context.Mode)));
        }
        if (what.empty() || what == L"selection")
        {
            patch.emplace_back("selectedPublisher",
                               context.SelectedPublisher.empty() ? "null" : JsonString(context.SelectedPublisher));
            patch.emplace_back("selectedTitle",
                               context.SelectedTitle.empty() ? "null" : JsonString(context.SelectedTitle));
        }
        if (what.empty() || what == L"meta")
        {
            const std::wstring defaultTitle =
                context.Workspace.Meta.title.empty() ? ExeStem(context.Workspace.Paths.GameExe) : context.Workspace.Meta.title;
            const std::wstring defaultDate =
                context.Workspace.Meta.date.empty() ? TodayText() : context.Workspace.Meta.date;
            patch.emplace_back("draftMeta",
                               JsonObject({
                                   { "publisher", JsonString(context.Workspace.Meta.publisher) },
                                   { "title", JsonString(defaultTitle) },
                                   { "contributor", JsonString(context.Workspace.Meta.contributor) },
                                   { "version", JsonString(context.Workspace.Meta.version) },
                                   { "date", JsonString(defaultDate) },
                                   { "comment", JsonString(context.Workspace.Meta.comment) },
                               }));
        }
        if (what.empty())
        {
            patch.emplace_back("lastAction", JsonString(context.Workspace.MakeNote));
            patch.emplace_back("dryRunNote", JsonString(context.Workspace.LastTestNote));
            patch.emplace_back("sourceOverride", JsonString(context.Workspace.SourceOverride));
            patch.emplace_back("testOverride", JsonString(context.Workspace.TestSourceOverride));
        }
        if (patch.empty())
        {
            return;
        }
        Emit(UiSyncJson(patch));
    }

    std::string JobJson(const wchar_t* kind, const wchar_t* status, double progress, const std::wstring& text,
                        const std::wstring& error)
    {
        std::vector<std::pair<std::string, std::string>> members{
            { "type", JsonString(L"job") },
            { "kind", JsonString(kind) },
            { "status", JsonString(status) },
            { "progress", JsonDouble(progress) },
            { "text", JsonString(text) },
        };
        if (!error.empty())
        {
            members.emplace_back("error", JsonString(error));
        }
        return JsonObject(members);
    }

    void NotifyActiveJob(const wchar_t* name, const DesktopJob& job)
    {
        const auto progress = job.Snapshot();
        if (job.Cancelled())
        {
            Emit(JobJson(name, L"cancelling", progress.Percent / 100.0, L"正在取消……", {}));
            return;
        }
        Emit(JobJson(name, L"running", progress.Percent / 100.0, progress.Stage, {}));
    }

    void NotifyJob(UiContext& context)
    {
        if (!UsingWebView()) return;
        const SetJob& job = context.Job;
        if (job.Lifecycle.Active())
        {
            NotifyActiveJob(JobKindText(job.Kind), job.Lifecycle);
        }
        else if (const auto& work = S().online)
        {
            NotifyActiveJob(work->JobName(), work->lifecycle);
        }
        else if (job.Kind == JobKind::None)
        {
            Emit(JobJson(L"idle", L"idle", 0.0, L"（空闲）", {}));
        }
        else
        {
            const double progress = job.Ok ? 1.0 : job.Lifecycle.Snapshot().Percent / 100.0;
            Emit(JobJson(JobKindText(job.Kind), job.Ok ? L"success" : L"error", progress, job.Stage, job.Error));
        }
    }

    void NotifyRestore(UiContext& context, unsigned int state, unsigned int percent)
    {
        if (!UsingWebView())
        {
            return;
        }
        Restore::RunSnapshot snap;
        Restore::QueryRestoreSnapshot(context.RestoreWindow, context.Workspace.Paths.ExtractDir, snap);

        const wchar_t* status = L"running";
        std::wstring text = L"正在还原资源名……";
        std::wstring errText;
        if (state == Restore::kStateCompleted)
        {
            status = L"success";
            text = L"还原完成，详见还原报告";
        }
        else if (state == Restore::kStateFailed)
        {
            status = L"error";
            text = snap.lastError.empty() ? std::wstring(L"还原结束，有失败项") : snap.lastError;
            errText = text;
        }
        else if (state == Restore::kStateQueued)
        {
            status = snap.running ? L"running" : L"idle";
            text = snap.running ? L"还原任务排队中" : L"已就绪，点击「开始」执行还原";
        }
        const double progressVal =
            (state == Restore::kStateCompleted)
                ? 1.0
                : (snap.running ? snap.aggregateProgress : static_cast<double>(percent) / 100.0);
        Emit(JobJson(L"restore", status, progressVal, text, errText));

        const RestoreStats restore =
            (state == Restore::kStateCompleted || state == Restore::kStateFailed)
                ? LoadRestoreStats(context.Workspace.Paths.RestoreReport, false)
                : RestoreStats();
        std::vector<std::string> taskItems;
        taskItems.reserve(snap.tasks.size());
        for (const auto& t : snap.tasks)
        {
            taskItems.push_back(JsonObject({
                { "id", JsonString(Host::Format(L"pack-%u", t.id)) },
                { "pack", JsonString(t.pack) },
                { "status", JsonString(t.status) },
                { "progress", JsonDouble(t.progress) },
                { "current", JsonString(t.current) },
                { "detail", JsonString(t.detail) },
                { "files", JsonNumber(static_cast<long long>(t.files)) },
            }));
        }
        const long long restoredCount =
            restore.present ? static_cast<long long>(restore.restored) : static_cast<long long>(snap.restored);
        const long long hashedCount =
            restore.present ? static_cast<long long>(restore.hashed) : static_cast<long long>(snap.hashed);
        Emit(JsonObject({
            { "type", JsonString(L"restoreTasks") },
            { "tasks", JsonArray(taskItems) },
            { "stats",
              JsonObject({
                  { "total", JsonNumber(static_cast<long long>(snap.total)) },
                  { "running", JsonNumber(static_cast<long long>(snap.runningCount)) },
                  { "queued", JsonNumber(static_cast<long long>(snap.queued)) },
                  { "done", JsonNumber(static_cast<long long>(snap.done)) },
                  { "failed", JsonNumber(static_cast<long long>(snap.failed)) },
                  { "restored", JsonNumber(restoredCount) },
                  { "hashed", JsonNumber(hashedCount) },
                  { "kept", JsonNumber(static_cast<long long>(snap.kept)) },
                  { "discarded", JsonNumber(static_cast<long long>(snap.discarded)) },
                  { "suffixFixed", JsonNumber(static_cast<long long>(snap.suffixFixed)) },
                  { "mined", JsonNumber(static_cast<long long>(snap.mined)) },
                  { "pass1Rate",
                    snap.pass1Rate >= 0.0 ? JsonDouble(snap.pass1Rate) : std::string("null") },
                  { "finalRate",
                    restore.present ? JsonDouble(restore.ratePercent / 100.0) : std::string("null") },
              }) },
            { "mining",
              !snap.miningText.empty() ? JsonString(snap.miningText) : std::string("null") },
        }));
    }

    void NotifyToast(const wchar_t* level, const wchar_t* title, const wchar_t* body)
    {
        Emit(JsonObject({
            { "type", JsonString(L"toast") },
            { "level", JsonString(level ? level : L"info") },
            { "title", JsonString(title ? title : L"") },
            { "body", JsonString(body ? body : L"") },
        }));
    }

    void NotifyLog(Log::Level level, const std::wstring& text)
    {
        std::wstring source = L"YuaExtract";
        std::wstring message = text;
        if (message.size() > 2u && message[0] == L'[')
        {
            const size_t close = message.find(L']');
            if (close != std::wstring::npos && close > 1u && close < 32u)
            {
                source = message.substr(1, close - 1);
                message = message.substr(close + 1u);
                while (!message.empty() && (message.front() == L' ' || message.front() == L':'))
                {
                    message.erase(message.begin());
                }
            }
        }
        Emit(JsonObject({
            { "type", JsonString(L"log") },
            { "entry",
              JsonObject({
                  { "ts", JsonNumber(NowMilliseconds()) },
                  { "level", JsonString(LogLevelText(level)) },
                  { "source", JsonString(source) },
                  { "message", JsonString(message) },
              }) },
        }));
    }

    void NotifyPicked(const wchar_t* kind, const std::wstring& path)
    {
        if (!UsingWebView())
        {
            return;
        }
        Emit(JsonObject({
            { "type", JsonString(L"picked") },
            { "kind", JsonString(kind ? kind : L"exe") },
            { "path", JsonString(path) },
        }));
    }

    void NotifySelfCheck(UiContext& context)
    {
        if (!UsingWebView() || !context.HasSelfCheck)
        {
            return;
        }
        std::vector<std::string> items;
        int index = 0;
        for (const auto& item : context.SelfCheck)
        {
            // 内核的 Severity：0 = 通过，其余 = 有问题。
            items.push_back(JsonObject({
                { "id", JsonString(Host::Format(L"%d", index++)) },
                { "title", JsonString(item.Label) },
                { "ok", JsonBool(item.Severity == 0) },
                { "detail", JsonString(item.Detail) },
            }));
        }
        Emit(JsonObject({
            { "type", JsonString(L"selfCheck") },
            { "items", JsonArray(items) },
        }));
    }

    void NotifyNotes(UiContext& context)
    {
        if (!UsingWebView())
        {
            return;
        }
        // text 必须是 OnSetShowNote 拼好的完整中文留言（壳的 store.tsx 只读 ev.text）；
        // contributor / version / date / comment 是档案 META 的原始字段，给前端自行展示。
        Emit(JsonObject({
            { "type", JsonString(L"notes") },
            { "text", JsonString(context.NoteText) },
            { "contributor", JsonString(context.NoteContributor) },
            { "version", JsonString(context.NoteVersion) },
            { "date", JsonString(context.NoteDate) },
            { "comment", JsonString(context.NoteComment) },
        }));
    }

    void NotifyOverlay(const wchar_t* overlay, bool open)
    {
        if (!UsingWebView())
        {
            return;
        }
        Emit(JsonObject({
            { "type", JsonString(L"overlayHint") },
            { "overlay", JsonString(overlay ? overlay : L"settings") },
            { "open", JsonBool(open) },
        }));
    }

    void RequestConfirm(const wchar_t* action, const wchar_t* title, const std::wstring& body,
                        const wchar_t* okLabel, const wchar_t* cancelLabel, bool danger)
    {
        if (!UsingWebView())
        {
            return;
        }
        Emit(JsonObject({
            { "type", JsonString(L"hostConfirm") },
            { "action", JsonString(action ? action : L"") },
            { "title", JsonString(title ? title : L"确认") },
            { "body", JsonString(body) },
            { "ok", JsonString(okLabel ? okLabel : L"确认") },
            { "cancel", JsonString(cancelLabel ? cancelLabel : L"取消") },
            { "danger", JsonBool(danger) },
        }));
    }

    BOOL CALLBACK CancelChildCaptureProc(HWND child, LPARAM)
    {
        ::SendMessageTimeoutW(child, WM_LBUTTONUP, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, nullptr);
        ::SendMessageTimeoutW(child, WM_CANCELMODE, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, nullptr);
        const DWORD tidChild = ::GetWindowThreadProcessId(child, nullptr);
        const DWORD tidSelf = ::GetCurrentThreadId();
        if (tidChild != 0 && tidChild != tidSelf)
        {
            if (::AttachThreadInput(tidSelf, tidChild, TRUE))
            {
                ::ReleaseCapture();
                ::AttachThreadInput(tidSelf, tidChild, FALSE);
            }
        }
        return TRUE;
    }

    void ReleaseWebViewCapture()
    {
        ::ReleaseCapture();
        State& state = S();
        if (state.host != nullptr && ::IsWindow(state.host))
        {
            ::SendMessageTimeoutW(state.host, WM_CANCELMODE, 0, 0, SMTO_ABORTIFHUNG | SMTO_NORMAL, 50, nullptr);
            ::EnumChildWindows(state.host, CancelChildCaptureProc, 0);
        }
    }


    // ---------- 在线更新（后台线程） ----------

    std::wstring RemoteStatusText(Online::EntryState state)
    {
        switch (state)
        {
            case Online::EntryState::New: return L"new";
            case Online::EntryState::Update: return L"update";
            case Online::EntryState::LocalNewer: return L"local-richer";
            default: return L"same";
        }
    }

    const ExtensionSet::LibraryEntry* FindBestLocalMatch(const ExtensionSet::LibraryEntry& remote,
                                                           const ExtensionSet::LibraryCatalog& local)
    {
        const ExtensionSet::LibraryEntry* best = nullptr;
        const std::wstring remoteSlot = ExtensionSet::LibrarySlotKey(remote.publisher, remote.title);
        for (const ExtensionSet::LibraryEntry& candidate : local.entries)
        {
            const bool sameSlot =
                !remoteSlot.empty() &&
                ExtensionSet::LibrarySlotKey(candidate.publisher, candidate.title) == remoteSlot;
            const bool sameExe =
                !remote.exeDigest.empty() && !candidate.exeDigest.empty() &&
                _wcsicmp(candidate.exeDigest.c_str(), remote.exeDigest.c_str()) == 0;
            if (!sameSlot && !sameExe)
            {
                continue;
            }
            if (best == nullptr || candidate.entryCount > best->entryCount)
            {
                best = &candidate;
            }
        }
        return best;
    }

    std::string BuildRemoteIndexJson(const std::vector<ExtensionSet::LibraryEntry>& entries,
                                     const ExtensionSet::LibraryCatalog& catalog, const std::wstring& base)
    {
        std::vector<std::string> items;
        items.reserve(entries.size());
        for (const auto& entry : entries)
        {
            const Online::EntryState state = Online::Classify(entry, catalog);
            const ExtensionSet::LibraryEntry* localBest = FindBestLocalMatch(entry, catalog);
            items.push_back(JsonObject({
                { "id", JsonString(entry.publisher + L"/" + entry.title) },
                { "publisher", JsonString(entry.publisher) },
                { "title", JsonString(entry.title) },
                { "contributor", JsonString(entry.contributor) },
                { "version", JsonString(entry.version) },
                { "date", JsonString(entry.date) },
                { "comment", JsonString(entry.comment) },
                { "entryCount", JsonNumber(static_cast<long long>(entry.entryCount)) },
                { "localEntryCount",
                  JsonNumber(static_cast<long long>(localBest ? localBest->entryCount : 0u)) },
                { "dirCount", JsonNumber(static_cast<long long>(localBest ? localBest->directoryCount : 0u)) },
                { "fileCount", JsonNumber(static_cast<long long>(localBest ? localBest->fileCount : 0u)) },
                { "exceptions", JsonNumber(static_cast<long long>(localBest ? localBest->exceptionCount : 0u)) },
                { "archiveSha", JsonString(entry.archiveDigest) },
                { "targetSha", JsonString(entry.exeDigest) },
                { "siblingSha", JsonString(entry.siblingDigest) },
                { "saltSha", JsonString(entry.saltDigest) },
                { "generatedAt", JsonString(entry.generatedAt) },
                { "installedAt", JsonString(entry.installedAt) },
                { "source", JsonString(entry.source) },
                { "path", JsonString(entry.archivePath) },
                { "remoteEntryCount", JsonNumber(static_cast<long long>(entry.entryCount)) },
                { "remoteDirCount", JsonNumber(static_cast<long long>(entry.directoryCount)) },
                { "remoteFileCount", JsonNumber(static_cast<long long>(entry.fileCount)) },
                { "remoteSize", JsonNumber(static_cast<long long>(entry.remoteSize)) },
                { "remoteUrl", JsonString(entry.remoteUrl) },
                { "remoteSha", JsonString(entry.archiveDigest) },
                { "status", JsonString(RemoteStatusText(state)) },
            }));
        }
        return JsonObject({
            { "type", JsonString(L"remoteIndex") },
            { "items", JsonArray(items) },
            { "base", JsonString(base) },
        });
    }

    void EmitRemoteIndex(UiContext& context, const std::wstring& base)
    {
        Emit(BuildRemoteIndexJson(S().remoteEntries, context.Catalog, base));
    }

    void RunOnlineWork(OnlineWork* work)
    {
        const auto cancellationRequested = [work] { return work->lifecycle.Cancelled(); };
        Online::Request req;
        req.cancel = cancellationRequested;
        req.progress = [work](int percent, const std::wstring& stage)
        {
            if (work->lifecycle.Cancelled()) return;
            const int bounded = (std::max)(0, (std::min)(percent, 100));
            const int value = work->kind == OnlineWork::Kind::Download
                ? 5 + bounded * 75 / 100 : (std::max)(5, (std::min)(bounded, 95));
            work->lifecycle.Report(static_cast<unsigned int>(value), stage);
        };
        if (work->kind == OnlineWork::Kind::Index)
        {
            Online::IndexResult info;
            std::vector<ExtensionSet::LibraryEntry> entries;
            std::wstring error;
            work->ok = Online::FetchIndex(work->base, entries, info, error, req);
            work->error = error;
            work->usedSource = info.usedSource;
            work->entries = std::move(entries);
        }
        else
        {
            Online::DownloadResult download;
            std::wstring error;
            struct StagingCleanup
            {
                std::wstring directory;
                ~StagingCleanup()
                {
                    if (directory.empty())
                    {
                        return;
                    }
                    try
                    {
                        Online::CleanupStaging(directory);
                    }
                    catch (...)
                    {
                    }
                }
            } stagingCleanup;
            if (!Online::DownloadArchive(work->base, work->entry, std::wstring(), download, error, req))
            {
                work->ok = false;
                work->error = error;
            }
            else if (cancellationRequested())
            {
                stagingCleanup.directory = download.stagingDirectory;
                work->ok = false;
                work->error = L"在线更新已取消，未校验或安装下载内容。";
            }
            else
            {
                stagingCleanup.directory = download.stagingDirectory;
                work->lifecycle.Report(85, L"正在校验档案……");
                std::wstring detail;
                if (!Online::VerifyArchiveBytes(download.blob, work->entry, detail, error))
                {
                    work->ok = false;
                    work->error = error;
                }
                else if (cancellationRequested())
                {
                    work->ok = false;
                    work->error = L"在线更新已取消，未安装已校验的下载内容。";
                }
                else
                {
                    work->lifecycle.Report(92, L"正在写入本地扩展集库……");
                    std::wstring installError;
                    const std::wstring source = !work->entry.remoteUrl.empty()
                        ? work->entry.remoteUrl
                        : Online::ArchiveUrl(work->base, work->entry.publisher, work->entry.title);
                    // 会社 / 作品由档案自己的 META 决定（已在上一步与索引交叉校验过），
                    // 所以这里只给库根、字节与来源标签。
                    ExtensionSet::LibraryInstallPolicy installPolicy;
                    installPolicy.protectMoreComplete = true;
                    installPolicy.forceReplaceMoreComplete = work->force;
                    installPolicy.cancelRequested = cancellationRequested;
                    work->ok = ExtensionSet::InstallBytesToLibrary(
                        ExtensionSet::DefaultLibraryRoot(Host::LoaderDirectory()), download.blob,
                        installError, source, installPolicy);
                    if (!work->ok)
                    {
                        work->error = installError;
                    }
                    work->detail = detail;
                }
            }
        }
    }

    DWORD WINAPI OnlineThreadProc(LPVOID parameter)
    {
        auto* work = static_cast<OnlineWork*>(parameter);
        try
        {
            RunOnlineWork(work);
        }
        catch (const std::exception& exception)
        {
            work->ok = false;
            work->error = L"联网任务抛出异常：" + ExceptionText(exception.what());
        }
        catch (...)
        {
            work->ok = false;
            work->error = L"联网任务抛出未知异常。";
        }
        return 0;
    }

    void StartOnlineWork(UiContext& context, std::unique_ptr<OnlineWork> work, const wchar_t* startText)
    {
        if (RejectIfTargetChangeBusy(context, L"启动在线更新")) return;
        if (!work->lifecycle.Start(context.Window, OnlineThreadProc, work.get(), startText, 5))
        {
            Emit(JobJson(work->JobName(), L"error", 0.0, L"启动网络线程失败。", L"启动网络线程失败。"));
            NotifyToast(L"error", L"在线更新", L"启动网络线程失败。");
            return;
        }
        S().online = std::move(work);
        SetJobInteractionLocked(context, true);
        NotifyJob(context);
    }

    void HandleOnlineWork(UiContext& context, std::unique_ptr<OnlineWork> work)
    {
        const bool index = work->kind == OnlineWork::Kind::Index;
        // 下载已经成功提交时保留真实结果；取消索引或未提交的下载时保留旧列表。
        if (work->lifecycle.Cancelled() && (index || !work->ok))
        {
            Emit(JobJson(L"idle", L"idle", 0.0, L"在线更新已取消", {}));
            NotifyToast(L"info", L"已取消", L"在线更新已取消。");
            return;
        }
        if (!work->ok)
        {
            Emit(JobJson(index ? L"online-index" : L"online-download", L"error", 0.0,
                         index ? std::wstring(L"索引拉取失败") : std::wstring(L"下载失败"), work->error));
            // 仅索引失败才清空远端列表；下载失败只报 job + toast，不动界面已有列表。
            if (index)
            {
                Emit(JsonObject({
                    { "type", JsonString(L"remoteIndex") },
                    { "items", "[]" },
                    { "base", JsonString(Online::ResolveRepositoryBase()) },
                    { "error", JsonString(work->error) },
                }));
            }
            NotifyToast(L"error", index ? L"索引拉取失败" : L"下载失败", work->error.c_str());
            return;
        }

        if (index)
        {
            // 缓存落地（仅 UI 线程）：downloadRemote 只认这份远端索引；
            // 索引失败的提前 return 不经过这里，上一次成功的缓存得以保留。
            S().remoteEntries = work->entries;
            EmitRemoteIndex(context, work->base);
            Emit(JobJson(L"online-index", L"success", 1.0, L"索引拉取完成", std::wstring()));
            const std::wstring via = work->usedSource.empty()
                ? std::wstring()
                : (L"（" + work->usedSource + L"）");
            NotifyToast(L"info", L"索引已拉取",
                        Host::Format(L"共 %u 条远端扩展集%s。",
                                     static_cast<unsigned int>(work->entries.size()), via.c_str())
                            .c_str());
        }
        else
        {
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 在线更新：已安装 " + work->entry.publisher + L" / " +
                                               work->entry.title);
            RefreshLibrary(context);
            if (!S().remoteEntries.empty())
            {
                EmitRemoteIndex(context, work->base);
            }
            Emit(JobJson(L"online-download", L"success", 1.0, L"下载完成", std::wstring()));
            NotifyToast(L"info", L"已安装到扩展集库", work->detail.c_str());
        }
    }

    bool PollOnlineWork(UiContext& context, UINT_PTR timer)
    {
        auto& work = S().online;
        if (!work || !work->lifecycle.Matches(timer)) return false;
        if (context.Closing || context.ClosePending || AwaitingPage()) return true;
        if (work->lifecycle.TryFinish(timer))
        {
            if (context.LegacyReady)
            {
                SetTaskIdle(context);
                if (!work->ok && !work->lifecycle.Cancelled())
                    SetTaskText(context, L"在线更新失败：" + work->error);
            }
            HandleOnlineWork(context, std::move(work));
            SetJobInteractionLocked(context, TargetChangeBusy(context));
        }
        else
        {
            DesktopProgress progress;
            if (work->lifecycle.TakeProgress(progress))
            {
                if (context.LegacyReady)
                {
                    SetTaskProgress(context, progress.Percent);
                    SetTaskText(context, progress.Stage);
                }
                else
                {
                    Emit(JobJson(work->JobName(), L"running", progress.Percent / 100.0, progress.Stage, {}));
                }
            }
        }
        return true;
    }

    // ---------- 请求分发（UI 线程） ----------

#include "YuaBatchBridge.inl"

    std::wstring TrimWhitespace(std::wstring value)
    {
        auto blank = [](wchar_t ch) {
            return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
        };
        while (!value.empty() && blank(value.front()))
        {
            value.erase(value.begin());
        }
        while (!value.empty() && blank(value.back()))
        {
            value.pop_back();
        }
        return value;
    }

    // 采集控制台运行在注入模块里；主界面只报"是否已启动 + 空进度"，
    // 不复制一份假的计数。
    std::string CollectSnapshotJson(const UiContext& context, bool running)
    {
        return JsonObject({
            { "type", JsonString(L"collect") },
            { "running", JsonBool(running) },
            { "uptime", JsonNumber(0) },
            { "pid", JsonNumber(0) },
            { "dirHit", JsonNumber(static_cast<long long>(context.Workspace.Mapping.directoryEntries)) },
            { "dirTotal", JsonNumber(static_cast<long long>(context.Workspace.ExtractProbe.topLevelEntries)) },
            { "fileHit", JsonNumber(static_cast<long long>(context.Workspace.Mapping.fileNameEntries)) },
            { "fileTotal", JsonNumber(static_cast<long long>(context.Workspace.ExtractProbe.files)) },
            { "lines", JsonObject({ { "dir", "[]" }, { "file", "[]" } }) },
        });
    }

    void RunStep(UiContext& context, int step)
    {
        switch (step)
        {
            case 1:
                if (context.Mode == ActiveMode::SetExtract)
                {
                    OnMode1Step1(context);
                }
                else if (context.Mode == ActiveMode::SetCrack)
                {
                    NotifyToast(L"warn", L"二期预留", L"会社合集是二期预留功能。");
                }
                else
                {
                    OnStep1(context);
                }
                break;
            case 2:
                if (context.Mode == ActiveMode::SetExtract)
                {
                    OnStep1(context);
                }
                else if (context.Mode == ActiveMode::SetCrack)
                {
                    NotifyToast(L"warn", L"二期预留", L"会社合集是二期预留功能。");
                }
                else
                {
                    OnStep2(context);
                }
                break;
            case 3:
                if (context.Mode == ActiveMode::SetCrack)
                {
                    NotifyToast(L"warn", L"二期预留", L"会社合集是二期预留功能。");
                }
                else
                {
                    const bool staticHash = (context.Mode == ActiveMode::SetExtract);
                    const std::wstring& hashDirectory =
                        staticHash ? context.Workspace.StaticHashDir : context.Workspace.Paths.HashDir;
                    const std::wstring exe = RequireTarget(context);
                    if (exe.empty())
                    {
                        break;
                    }
                    if (!context.Workspace.ExtractProbe.exists)
                    {
                        NotifyToast(L"warn", L"尚未解包 XP3",
                                    ((staticHash ? L"请先执行步骤2（提取动态 XP3 资源）："
                                                 : L"请先执行步骤1（提取动态 XP3 资源）：") +
                                     context.Workspace.Paths.ExtractDir)
                                        .c_str());
                        break;
                    }
                    const MappingSummary mapping = LoadMappingSummary(hashDirectory);
                    if (!mapping.ok)
                    {
                        NotifyToast(L"warn", L"缺少 Hash 映射",
                                    ((staticHash ? L"请先执行步骤1（生成静态 Hash 表）："
                                                 : L"请先执行步骤2（动态收集 Hash）：") +
                                     hashDirectory)
                                        .c_str());
                        break;
                    }
                    NotifyRestore(context, Restore::kStateQueued, 0);
                    NotifyOverlay(L"restore", true);
                }
                break;
            default:
                NotifyToast(L"warn", L"步骤无效", L"runStep 只接受 1 / 2 / 3。");
                break;
        }
    }

    void HandleRequest(UiContext& context, const JsonValue& document,
                       const std::vector<std::wstring>& droppedFiles = {})
    {
        const std::wstring type = document.MemberText("type");

        const bool setMode = type == L"setMode";
        const bool selectExtension = type == L"selectExtension";
        if ((setMode || selectExtension) && TargetChangeBusy(context))
        {
            NotifyToast(L"warn", L"当前操作仍在运行", L"请等待操作结束后再切换模式或选择扩展集。");
            NotifyUi(context, setMode ? L"mode" : L"selection");
            if (context.Batch.Busy())
            {
                PollBatch(context, true);
            }
            return;
        }
        if (context.Batch.Busy() && BatchConflictingRequest(type))
        {
            NotifyToast(L"warn", L"批量提取仍在运行", L"请先停止并等待当前任务结束。");
            PollBatch(context, true);
            return;
        }
        if (context.Batch.Busy() && type == L"cancelJob")
        {
            context.Batch.Cancel();
            PollBatch(context, true);
            return;
        }
        if (type == L"ready")
        {
            auto& state = S();
            const bool firstReady = !state.ready;
            if (firstReady)
            {
                ::KillTimer(state.main, kHandshakeTimer);
                state.handshakeDeadline = 0;
                SetSubscriber(state.main);
                state.ready = true;
            }
            // 同页重复 ready 仍应重发快照，但不能清空尚未送达的回执。
            state.lastWorkspace.clear();
            state.lastLibrary.clear();
            Emit(HelloJson(context));
            PollBatch(context, true);
            NotifyWorkspace(context);
            NotifyLibrary(context);
            NotifyUi(context, nullptr);
            if (ActiveJob(context)) NotifyJob(context);
            else if (context.RestoreWindow && Restore::IsRestoreRunning(context.RestoreWindow))
                NotifyRestore(context, Restore::kStateRunning, 0);
            if (firstReady) Host::LogLine(Log::Level::Info, L"[desktop] web-ready");
            return;
        }
        if (type == L"failDemo")
        {
            // 生产构建里没有任何演示钩子：明确拒绝，不静默。
            Host::LogLine(Log::Level::Warn, L"[YuaExtract] 拒绝 failDemo：生产构建不提供演示失败注入");
            NotifyToast(L"warn", L"不可用", L"演示失败注入只在 demo/test 构建里存在。");
            return;
        }
        if (type == L"browseExe")
        {
            OnBrowseExe(context);
            NotifyPicked(L"exe", context.Workspace.Paths.GameExe);
            NotifyWorkspace(context);
            return;
        }
        if (type == L"setTarget")
        {
            if (RejectIfTargetChangeBusy(context, L"切换目标游戏"))
            {
                NotifyWorkspace(context);
                NotifyUi(context, L"meta");
                return;
            }
            std::wstring path = TrimWhitespace(document.MemberText("path"));
            if (path.empty())
            {
                ApplyTarget(context, std::wstring());
                return;
            }
            const DWORD attr = ::GetFileAttributesW(path.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                std::wstring searchPattern = JoinPath(path, L"*.exe");
                WIN32_FIND_DATAW fd{};
                HANDLE find = ::FindFirstFileW(searchPattern.c_str(), &fd);
                std::wstring candidate;
                if (find != INVALID_HANDLE_VALUE)
                {
                    do
                    {
                        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
                        const std::wstring name = fd.cFileName;
                        if (_wcsnicmp(name.c_str(), L"unins", 5) == 0 ||
                            _wcsnicmp(name.c_str(), L"UnityCrash", 10) == 0 ||
                            _wcsnicmp(name.c_str(), L"Cxdec", 5) == 0 ||
                            _wcsnicmp(name.c_str(), L"YuaExtract", 10) == 0)
                        {
                            continue;
                        }
                        const std::wstring full = JoinPath(path, name);
                        if (candidate.empty() ||
                            (candidate.size() > 10 && _wcsicmp(candidate.c_str() + candidate.size() - 10, L"_crack.exe") == 0))
                        {
                            candidate = full;
                        }
                    } while (::FindNextFileW(find, &fd));
                    ::FindClose(find);
                }
                if (!candidate.empty())
                {
                    path = candidate;
                }
            }
            if (!Host::ValidateGameExe(context.Window, path))
            {
                NotifyToast(L"error", L"目标无效", L"不是可用的 32 位游戏主程序。");
                return;
            }
            ApplyTarget(context, path);
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 目标游戏：" + path);
            return;
        }
        if (setMode)
        {
            const std::wstring mode = document.MemberText("mode");
            if (mode == L"extension")
            {
                ApplyMode(context, ActiveMode::SetExtract);
            }
            else if (mode == L"studio")
            {
                ApplyMode(context, ActiveMode::SetCrack);
            }
            else if (mode == L"classic")
            {
                ApplyMode(context, ActiveMode::Classic);
            }
            else
            {
                NotifyToast(L"error", L"模式无效", L"setMode 只接受 extension / studio / classic。");
                NotifyUi(context, L"mode");
            }
            return;
        }
        if (selectExtension)
        {
            const std::wstring publisher = document.MemberText("publisher");
            const std::wstring title = document.MemberText("title");
            context.SelectedPublisher = publisher;
            context.SelectedTitle = title;
            RefreshLibrary(context);
            context.RenderedOverview.clear();
            UpdateOverview(context);
            return;
        }
        if (type == L"runStep")
        {
            RunStep(context, static_cast<int>(document.MemberNumber("step", 0)));
            NotifyWorkspace(context);
            NotifyJob(context);
            return;
        }
        if (type == L"checkStatus")
        {
            OnAuxCheck(context);
            NotifyWorkspace(context);
            return;
        }
        if (type == L"openWorkspace") { OnAuxOpenWorkspace(context); return; }
        if (type == L"openRestoreDir") { OnAuxOpenRestoreDir(context); return; }
        if (type == L"openRestoreReport") { OnAuxOpenReport(context); return; }
        if (type == L"cleanDirs")
        {
            OnAuxClean(context);
            NotifyWorkspace(context);
            return;
        }
        if (type == L"cancelJob")
        {
            if (context.Job.Lifecycle.Active())
            {
                context.Job.Lifecycle.Cancel();
                SetTaskText(context, L"正在取消……（内核按条检查取消标志）");
                Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已请求取消后台任务");
                NotifyJob(context);
            }
            if (context.RestoreWindow != nullptr && ::IsWindow(context.RestoreWindow) &&
                Restore::IsRestoreRunning(context.RestoreWindow))
            {
                Restore::StopRestoreRun(context.RestoreWindow);
                Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已请求停止还原任务");
                Emit(JobJson(L"restore", L"cancelling", 0.0, L"正在停止还原……", std::wstring()));
            }
            if (OnlineWorkActive())
            {
                S().online->lifecycle.Cancel();
                Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已请求取消在线更新任务");
                NotifyJob(context);
            }
            return;
        }
        if (type == L"generateSet") { OnSetGenerate(context); NotifyJob(context); return; }
        if (type == L"dryRunSet") { OnSetTest(context); NotifyJob(context); return; }
        if (type == L"installSet")
        {
            OnSetInstall(context);
            NotifyLibrary(context);
            return;
        }
        if (type == L"saveMeta")
        {
            const auto& meta = *document.Member("meta");
            auto update = [&](const char* key, std::wstring& value, size_t maxLength) {
                if (!meta.HasMember(key)) return;
                value = TrimWhitespace(meta.MemberText(key));
                if (value.size() > maxLength)
                {
                    value.resize(maxLength);
                    if (value.back() >= 0xD800 && value.back() <= 0xDBFF) value.pop_back();
                }
            };
            update("publisher", context.Workspace.Meta.publisher, 128u);
            update("title", context.Workspace.Meta.title, 128u);
            if (context.Workspace.Meta.title.empty() && !context.Workspace.Paths.GameExe.empty())
            {
                context.Workspace.Meta.title = ExeStem(context.Workspace.Paths.GameExe);
            }
            update("contributor", context.Workspace.Meta.contributor, 128u);
            update("version", context.Workspace.Meta.version, 64u);
            update("date", context.Workspace.Meta.date, 64u);
            if (context.Workspace.Meta.date.empty())
            {
                context.Workspace.Meta.date = TodayText();
            }
            update("comment", context.Workspace.Meta.comment, 2048u);
            context.SetPageNote = L"已更新扩展集信息（生成时才会写进档案）。";
            context.RenderedOverview.clear();
            UpdateOverview(context);
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 扩展集信息已更新");
            NotifyToast(L"info", L"扩展集信息已更新", L"重新执行「生成」后新信息才会写进档案。");
            NotifyUi(context, L"meta");
            NotifyLibrary(context);
            return;
        }
        if (type == L"openDraftDir") { OnSetOpenDraft(context); return; }
        if (type == L"openLibraryRoot") { OnSetOpenLibraryRoot(context); return; }
        if (type == L"openSelectedSet") { OnSetOpenEntry(context); return; }
        if (type == L"pickSourceDir")
        {
            if (document.MemberBool("clear", false))
            {
                context.Workspace.SourceOverride.clear();
                context.RenderedOverview.clear();
                UpdateOverview(context);
                NotifyPicked(L"source", std::wstring());
                return;
            }
            OnSetPickSource(context);
            NotifyPicked(L"source", context.Workspace.SourceOverride);
            return;
        }
        if (type == L"pickTestDir")
        {
            if (document.MemberBool("clear", false))
            {
                context.Workspace.TestSourceOverride.clear();
                context.RenderedOverview.clear();
                UpdateOverview(context);
                NotifyPicked(L"test", std::wstring());
                return;
            }
            OnSetPickTest(context);
            NotifyPicked(L"test", context.Workspace.TestSourceOverride);
            return;
        }
        if (type == L"refreshLibrary")
        {
            OnSetRefresh(context);
            NotifyLibrary(context);
            return;
        }
        if (type == L"selfCheck")
        {
            OnSetSelfCheck(context);
            NotifySelfCheck(context);
            return;
        }
        if (type == L"readNotes")
        {
            // 只有真的读出档案才发 notes / 开留言层；失败时 OnSetShowNote 已把
            // Note* 字段清空并弹了提示，这里再把空留言推出去会把层挂成空白。
            if (OnSetShowNote(context))
            {
                NotifyNotes(context);
                NotifyOverlay(L"notes", true);
            }
            return;
        }
        if ((type == L"fetchIndex" || type == L"downloadRemote") &&
            RejectIfTargetChangeBusy(context, L"启动在线更新")) return;
        if (type == L"fetchIndex")
        {
            auto work = std::make_unique<OnlineWork>();
            work->kind = OnlineWork::Kind::Index;
            const std::wstring endpoint = document.MemberText("endpoint");
            if (!endpoint.empty())
            {
                const std::wstring currentBase = Online::ResolveRepositoryBase();
                const std::wstring normalized = Online::NormalizeBase(endpoint);
                if (normalized.empty() || normalized != currentBase)
                {
                    std::wstring error;
                    if (!Online::SetRepositoryBase(endpoint, error))
                    {
                        Emit(JobJson(L"online-index", L"error", 0.0, L"索引拉取失败", error));
                        Emit(JsonObject({
                            { "type", JsonString(L"remoteIndex") },
                            { "items", "[]" },
                            { "base", JsonString(currentBase) },
                            { "error", JsonString(error) },
                        }));
                        NotifyToast(L"error", L"仓库地址无效", error.c_str());
                        return;
                    }
                }
            }
            work->base = Online::ResolveRepositoryBase();
            StartOnlineWork(context, std::move(work), L"正在拉取远端索引……");
            return;
        }
        if (type == L"downloadRemote")
        {
            const std::wstring id = document.MemberText("entryId");
            const size_t slash = id.find(L'/');
            if (slash == std::wstring::npos)
            {
                NotifyToast(L"error", L"条目无效", L"downloadRemote 需要 publisher/title 形式的 entryId。");
                return;
            }
            const std::wstring publisher = id.substr(0, slash);
            const std::wstring title = id.substr(slash + 1);
            // 只认最近一次成功拉取的**远端索引**（S().remoteEntries，UI 线程内读写）。
            // 本地库清单不是查找来源：远端新增的条目本地根本没有。
            const State& state = S();
            ExtensionSet::LibraryEntry entry;
            bool found = false;
            for (const auto& candidate : state.remoteEntries)
            {
                if (candidate.publisher == publisher && candidate.title == title)
                {
                    entry = candidate;
                    found = true;
                    break;
                }
            }
            if (!found)
            {
                NotifyToast(L"error", L"远端条目不存在",
                            L"请先点「拉取索引」获取远端索引；若已拉取，说明索引里没有这一条"
                            L"（会社/作品需与索引完全一致）。");
                return;
            }
            // UI 先按当前库决定是否启动下载；安装器还会在写锁内重新读取清单，
            // 防止下载期间本地库变化后漏掉覆盖保护。
            const ExtensionSet::LibraryCatalog liveCatalog =
                ExtensionSet::EnumerateLibrary(context.LibraryRoot);
            if (!liveCatalog.ok)
            {
                NotifyToast(L"error", L"无法读取本地扩展集库", liveCatalog.error.c_str());
                return;
            }
            const Online::EntryState remoteState = Online::Classify(entry, liveCatalog);
            if (remoteState == Online::EntryState::Same)
            {
                const std::wstring text = entry.publisher + L" / " + entry.title +
                                          L" 本地已经是同一份（档案摘要相同），无需下载。";
                Host::LogLine(Log::Level::Info, L"[YuaExtract] 在线更新：" + text);
                NotifyToast(L"info", L"已是同一份", text.c_str());
                return;
            }
            if (remoteState == Online::EntryState::LocalNewer && !document.MemberBool("force", false))
            {
                NotifyToast(L"warn", L"本地更全，默认不覆盖", Online::DescribeState(remoteState));
                return;
            }
            auto work = std::make_unique<OnlineWork>();
            work->kind = OnlineWork::Kind::Download;
            work->entry = entry;
            work->force = document.MemberBool("force", false);
            work->base = Online::ResolveRepositoryBase();
            StartOnlineWork(context, std::move(work), L"正在下载并校验……");
            return;
        }
        if (type == L"saveDownloadSources")
        {
            const JsonValue* listVal = document.Member("sources");
            if (listVal == nullptr || listVal->kind != JsonValue::Kind::Array)
            {
                NotifyToast(L"error", L"下载源格式无效", L"请提交有效的下载源数组。");
                return;
            }
            std::vector<Online::DownloadSource> sources;
            sources.reserve(listVal->items.size());
            for (const auto& item : listVal->items)
            {
                if (item.kind != JsonValue::Kind::Object)
                {
                    NotifyToast(L"error", L"下载源格式无效", L"下载源列表每一项必须是对象。");
                    return;
                }
                Online::DownloadSource src;
                src.name = item.MemberText("name");
                src.prefix = item.MemberText("prefix");
                src.enabled = item.MemberBool("enabled", true);
                sources.push_back(std::move(src));
            }
            std::wstring error;
            if (!Online::SaveDownloadSources(sources, error))
            {
                NotifyToast(L"error", L"保存下载源失败", error.c_str());
                return;
            }
            const std::vector<Online::DownloadSource> saved = Online::LoadDownloadSources();
            Emit(JsonObject({
                { "type", JsonString(L"downloadSources") },
                { "sources", DownloadSourcesArrayJson(saved) },
            }));
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 在线更新：下载源列表已保存");
            NotifyToast(L"info", L"下载源已保存", L"将在拉取索引和下载扩展集时按顺序自动回退。");
            return;
        }
        if (type == L"resetDownloadSources")
        {
            std::wstring error;
            const std::vector<Online::DownloadSource> defaults = Online::DefaultDownloadSources();
            if (!Online::SaveDownloadSources(defaults, error))
            {
                NotifyToast(L"error", L"恢复默认下载源失败", error.c_str());
                return;
            }
            Emit(JsonObject({
                { "type", JsonString(L"downloadSources") },
                { "sources", DownloadSourcesArrayJson(defaults) },
            }));
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 在线更新：已恢复默认下载源");
            NotifyToast(L"info", L"已恢复默认下载源", L"gh-proxy.com → ghproxy.vip → GitHub 官方。");
            return;
        }
        if (type == L"startRestore")
        {
            if (RejectIfTargetChangeBusy(context, L"开始还原")) return;
            const bool staticHash = (context.Mode == ActiveMode::SetExtract);
            const std::wstring& hashDirectory =
                staticHash ? context.Workspace.StaticHashDir : context.Workspace.Paths.HashDir;
            const std::wstring exe = RequireTarget(context);
            if (exe.empty())
            {
                return;
            }
            if (!context.Workspace.ExtractProbe.exists)
            {
                NotifyToast(L"warn", L"尚未解包 XP3",
                            ((staticHash ? L"请先执行步骤2（提取动态 XP3 资源）："
                                         : L"请先执行步骤1（提取动态 XP3 资源）：") +
                             context.Workspace.Paths.ExtractDir)
                                .c_str());
                return;
            }
            const MappingSummary mapping = LoadMappingSummary(hashDirectory);
            if (!mapping.ok)
            {
                NotifyToast(L"warn", L"缺少 Hash 映射",
                            ((staticHash ? L"请先执行步骤1（生成静态 Hash 表）："
                                         : L"请先执行步骤2（动态收集 Hash）：") +
                             hashDirectory)
                                .c_str());
                return;
            }

            std::wstring outputDir = context.Workspace.Paths.RestoreDir;
            unsigned int threads = 4u;
            bool keepUnresolved = false;
            bool inferNames = false;
            if (const JsonValue* opts = document.Member("opts"))
            {
                const std::wstring rawOut = opts->MemberText("outputDir");
                if (!rawOut.empty())
                {
                    const bool isAbs = (rawOut.size() >= 2u && rawOut[1] == L':') ||
                                       (rawOut.size() >= 2u && (rawOut[0] == L'\\' || rawOut[0] == L'/'));
                    outputDir = isAbs ? rawOut : JoinPath(context.Workspace.Paths.GameDir, rawOut);
                }
                const int parsedThreads = static_cast<int>(opts->MemberNumber("threads", 4.0));
                if (parsedThreads >= 1 && parsedThreads <= 32)
                {
                    threads = static_cast<unsigned int>(parsedThreads);
                }
                keepUnresolved = opts->MemberBool("keepUnresolved", false);
                inferNames = opts->MemberBool("inferNames", false);
            }

            if (!context.RestoreWindow || !::IsWindow(context.RestoreWindow))
            {
                Restore::WindowOptions options;
                options.GameDirectory = context.Workspace.Paths.GameDir;
                options.SourceDirectory = context.Workspace.Paths.ExtractDir;
                options.HashDirectory = hashDirectory;
                options.DefaultOutputDirectory = outputDir;
                options.LogDirectory = Host::LogDirectory();
                options.Owner = context.Window;
                options.Hidden = true;
                context.RestoreWindow = Restore::ShowRestoreWindow(context.Instance, options);
            }

            std::wstring startError;
            if (!Restore::StartRestoreWithOptions(context.RestoreWindow, context.Workspace.Paths.GameDir,
                                                  context.Workspace.Paths.ExtractDir, hashDirectory, outputDir,
                                                  threads, keepUnresolved, inferNames, startError))
            {
                NotifyToast(L"error", L"无法启动还原", startError.c_str());
                Emit(JobJson(L"restore", L"error", 0.0, startError, startError));
                return;
            }
            NotifyRestore(context, Restore::kStateRunning, 0);
            NotifyWorkspace(context);
            return;
        }
        if (type == L"stopRestore")
        {
            if (context.RestoreWindow != nullptr && ::IsWindow(context.RestoreWindow))
            {
                Restore::StopRestoreRun(context.RestoreWindow);
                Emit(JobJson(L"restore", L"cancelling", 0.0, L"正在停止还原……", std::wstring()));
                NotifyToast(L"warn", L"已请求停止还原", L"正在通知还原线程安全停止（已写出文件保留）。");
            }
            return;
        }
        if (type == L"startCollectDemo")
        {
            // 真正的采集控制台是注入模块自己的窗口；这里走与原版「动态 Hash 收集」同一条路径。
            OnStep2(context);
            NotifyOverlay(L"collect", true);
            Emit(CollectSnapshotJson(context, context.Workspace.Stage >= 2));
            NotifyToast(L"info", L"已启动 Hash 收集",
                        L"游戏与收集面板由注入模块提供，本页显示的是宿主状态。");
            return;
        }
        if (type == L"openCollectDir")
        {
            if (context.Workspace.Paths.HashDir.empty() || ::GetFileAttributesW(context.Workspace.Paths.HashDir.c_str()) ==
                                                     INVALID_FILE_ATTRIBUTES)
            {
                NotifyToast(L"warn", L"目录不存在", L"还没有生成 Hash 输出目录。");
                return;
            }
            Host::OpenInExplorer(context.Window, context.Workspace.Paths.HashDir);
            return;
        }
        if (type == L"clearCollectFiles")
        {
            if (JobBusy(context) || (context.RestoreWindow && ::IsWindow(context.RestoreWindow) &&
                                     Restore::IsRestoreRunning(context.RestoreWindow)))
            {
                NotifyToast(L"warn", L"任务正在运行", L"请先等待当前任务结束后再清空采集文件。");
                return;
            }
            if (context.Workspace.Paths.HashDir.empty() ||
                ::GetFileAttributesW(context.Workspace.Paths.HashDir.c_str()) == INVALID_FILE_ATTRIBUTES)
            {
                NotifyToast(L"info", L"无需清空", L"Hash 输出目录尚不存在或已为空。");
                return;
            }
            std::wstring cleanErr;
            if (!::Yua::RemoveDirectoryTree(context.Workspace.Paths.HashDir, cleanErr))
            {
                NotifyToast(L"error", L"清空失败", cleanErr.c_str());
                return;
            }
            RefreshProbes(context, true);
            context.RenderedOverview.clear();
            UpdateOverview(context);
            Emit(CollectSnapshotJson(context, false));
            NotifyWorkspace(context);
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 已清空 Hash 采集目录：" + context.Workspace.Paths.HashDir);
            NotifyToast(L"info", L"已清空采集目录", context.Workspace.Paths.HashDir.c_str());
            return;
        }
        if (type == L"stopGame")
        {
            // 主界面不持有游戏进程句柄：进程由注入流程启动并随游戏自身退出。
            // 不做假的“已停止”，如实告诉用户去哪里操作。
            Host::LogLine(Log::Level::Warn,
                          L"[YuaExtract] stopGame / clearCollectFiles：主界面没有游戏进程句柄，请在那个窗口里操作");
            Emit(CollectSnapshotJson(context, false));
            NotifyToast(L"warn", L"请在收集窗口里操作",
                        L"主界面不持有游戏进程句柄，关闭游戏 / 清空文件请在注入的收集窗口里执行。");
            return;
        }
        if (type == L"enqueueXp3")
        {
            const JsonValue* fromDrop = document.Member("fromDrop");
            const bool dropped = fromDrop && fromDrop->kind == JsonValue::Kind::Bool && fromDrop->boolean;
            std::vector<std::wstring> paths = dropped ? droppedFiles : PickBatchFiles(context);
            if (paths.empty())
            {
                if (dropped) NotifyToast(L"warn", L"未取得文件路径", L"请点击选择封包，使用原生多选窗口。");
                return;
            }
            std::wstring error;
            if (!context.Batch.AddFiles(paths, error)) NotifyToast(L"error", L"无法加入封包", error.c_str());
            PollBatch(context, true);
            return;
        }
        if (type == L"startBatch")
        {
            StartBatch(context, TrimWhitespace(document.MemberText("outputDir")));
            return;
        }
        if (type == L"stopBatch")
        {
            context.Batch.Cancel();
            PollBatch(context, true);
            return;
        }
        if (type == L"openLegacy")
        {
            const std::wstring action = document.MemberText("action");
            if (action.empty())
            {
                Host::ShowLegacyFunctionsWindow(context.Window);
                return;
            }
            if (action == L"keyStatic")
            {
                const std::wstring exe = RequireTarget(context);
                if (exe.empty())
                {
                    return;
                }
                const bool confirmed = document.MemberBool("confirmed", false);
                if (!confirmed)
                {
                    const std::wstring staticOutput = JoinPath(context.Workspace.Paths.GameDir, L"ExtractKey_Output\\Static");
                    const std::wstring warning =
                        L"即将从目标游戏内嵌资源中提取静态 Key。\r\n\r\n"
                        L"目标 EXE：\r\n" + exe + L"\r\n\r\n"
                        L"输出目录：\r\n" + staticOutput + L"\r\n\r\n"
                        L"这一步会加载游戏内嵌的 bootstrap DLL，并在本工具进程里执行其中的原生代码。\r\n"
                        L"· 工具进程拥有当前用户权限；原生代码出错可能使工具崩溃。\r\n"
                        L"· 请只在你合法拥有、且信任来源的游戏副本上执行。\r\n"
                        L"· 这不是沙箱：工具无法隔离这段原生代码。";
                    RequestConfirm(L"legacy-key-static", L"确认执行游戏内嵌原生代码", warning,
                                   L"确认并执行", L"取消", true);
                    return;
                }
                Host::RunStaticKeyExtractionForTarget(context.Window, true);
                RefreshProbes(context, true);
                context.RenderedOverview.clear();
                UpdateOverview(context);
                NotifyWorkspace(context);
                return;
            }
            if (action == L"extractor")
            {
                OnStep1(context);
                NotifyWorkspace(context);
                NotifyJob(context);
                return;
            }
            std::wstring error;
            if (!Host::RunLegacyAction(context.Window, action, error))
            {
                NotifyToast(L"error", L"原版功能不可用", error.c_str());
                Host::LogLine(Log::Level::Error, L"[YuaExtract] 原版功能失败：" + error);
                return;
            }
            Host::LogLine(Log::Level::Info, L"[YuaExtract] 已打开原版功能：" + action);
            return;
        }
        if (type == L"confirmReply")
        {
            const std::wstring action = document.MemberText("action");
            const bool accepted = document.MemberBool("accepted", false);
            if (action == L"close-app")
            {
                State& state = S();
                if (!state.closeReplyDeadline) return;
                state.closeReplyDeadline = 0;
                if (accepted && ::IsWindow(context.Window))
                    state.closeConfirmed = ::PostMessageW(context.Window, WM_CLOSE, 0, 0) != FALSE;
                return;
            }
            if (action == L"legacy-key-static")
            {
                if (accepted)
                {
                    Host::RunStaticKeyExtractionForTarget(context.Window, true);
                    RefreshProbes(context, true);
                    context.RenderedOverview.clear();
                    UpdateOverview(context);
                    NotifyWorkspace(context);
                }
                return;
            }
            if (action == L"static-unverified-extract")
            {
                if (accepted)
                {
                    Host::LogLine(Log::Level::Info, L"[YuaExtract] 模式1 步骤1：先做静态 Key 提取，再重试加载扩展集");
                    context.Workspace.StageNote = L"正在提取静态 Key，随后自动重试加载扩展集……";
                    context.RenderedOverview.clear();
                    UpdateOverview(context);
                    if (!Host::RunStaticKeyExtractionForTarget(context.Window, true))
                    {
                        context.Workspace.StageNote = L"静态 Key 提取未执行或失败，已停止本次步骤1。";
                        context.RenderedOverview.clear();
                        UpdateOverview(context);
                        NotifyWorkspace(context);
                        return;
                    }
                    BeginStaticHashJob(context, false);
                    NotifyWorkspace(context);
                    NotifyJob(context);
                    return;
                }
                RequestConfirm(
                    L"static-unverified-force",
                    L"强行使用扩展集（未校验）",
                    L"不校验归属、强行使用这份扩展集？\r\n\r\n"
                    L"强行使用不会报错，但展开出的静态 Hash 表可能一条都不中"
                    L"（看起来有数据、实际静默失效）。\r\n\r\n"
                    L"点「强行使用」= 跳过校验直接展开（allowUnverified=true）；点「放弃」= 停止本次步骤1。",
                    L"强行使用",
                    L"放弃",
                    true);
                return;
            }
            if (action == L"static-unverified-force")
            {
                if (accepted)
                {
                    Host::LogLine(Log::Level::Warn, L"[YuaExtract] 模式1 步骤1：用户选择强行使用未校验的扩展集");
                    context.Workspace.StageNote = L"扩展集未能校验归属（用户已确认强行使用）";
                    BeginStaticHashJob(context, true);
                    NotifyWorkspace(context);
                    NotifyJob(context);
                }
                return;
            }
            if (action == L"static-structure-open-lib")
            {
                if (accepted)
                {
                    Host::OpenInExplorer(context.Window, context.LibraryRoot);
                }
                return;
            }
            if (action == L"static-salt-open-log")
            {
                if (accepted)
                {
                    Host::OpenInExplorer(context.Window, Host::LogDirectory());
                }
                return;
            }
            return;
        }
        if (type == L"windowControl")
        {
            const std::wstring action = document.MemberText("action");
            if (context.Window == nullptr || !::IsWindow(context.Window))
            {
                return;
            }
            if (action == L"minimize")
            {
                ::ShowWindow(context.Window, SW_MINIMIZE);
                return;
            }
            if (action == L"maximize")
            {
                if (::IsZoomed(context.Window))
                {
                    ::ShowWindow(context.Window, SW_RESTORE);
                }
                else
                {
                    ::ShowWindow(context.Window, SW_MAXIMIZE);
                }
                return;
            }
            if (action == L"close")
            {
                if (::PostMessageW(context.Window, WM_CLOSE, 0, 0) && document.MemberBool("force", false))
                    S().closeConfirmed = true;
                return;
            }
            if (action == L"drag")
            {
                if (!::IsZoomed(context.Window))
                {
                    ReleaseWebViewCapture();
                    ::PostMessageW(context.Window, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
                }
                return;
            }
            if (action == L"resize")
            {
                if (::IsZoomed(context.Window))
                {
                    return;
                }
                const std::wstring edge = document.MemberText("edge");
                WPARAM wmsz = 0;
                if (edge == L"w") wmsz = WMSZ_LEFT;
                else if (edge == L"e") wmsz = WMSZ_RIGHT;
                else if (edge == L"n") wmsz = WMSZ_TOP;
                else if (edge == L"nw") wmsz = WMSZ_TOPLEFT;
                else if (edge == L"ne") wmsz = WMSZ_TOPRIGHT;
                else if (edge == L"s") wmsz = WMSZ_BOTTOM;
                else if (edge == L"sw") wmsz = WMSZ_BOTTOMLEFT;
                else if (edge == L"se") wmsz = WMSZ_BOTTOMRIGHT;
                if (wmsz != 0)
                {
                    ReleaseWebViewCapture();
                    ::PostMessageW(context.Window, WM_SYSCOMMAND, SC_SIZE | wmsz, 0);
                }
                return;
            }
            return;
        }

        NotifyToast(L"warn", L"未处理的请求", L"宿主没有实现这个请求类型。");
    }

    // ---------- 安全校验 ----------

    bool IsTrustedOrigin(const std::wstring& uri)
    {
        const size_t length = ::wcslen(kOriginPrefix);
        if (uri.size() < length)
        {
            return false;
        }
        return ::_wcsnicmp(uri.c_str(), kOriginPrefix, length) == 0;
    }

    std::wstring TakeCoString(LPWSTR text)
    {
        if (text == nullptr)
        {
            return std::wstring();
        }
        std::wstring value(text);
        ::CoTaskMemFree(text);
        return value;
    }

    void RejectMessage(const wchar_t* reason)
    {
        Host::LogLine(Log::Level::Warn, std::wstring(L"[YuaExtract] 拒绝 WebView2 消息：") + reason);
    }

    // ---------- COM 回调基类 ----------

    struct RefCounted
    {
        volatile LONG Count = 1;
        ULONG Add() { return static_cast<ULONG>(::InterlockedIncrement(&Count)); }
    };

    template <typename TInterface, typename TSelf>
    class HandlerBase : public TInterface
    {
    public:
        ULONG STDMETHODCALLTYPE AddRef() override { return Refs.Add(); }

        ULONG STDMETHODCALLTYPE Release() override
        {
            const LONG now = ::InterlockedDecrement(&Refs.Count);
            if (now == 0)
            {
                delete static_cast<TSelf*>(this);
            }
            return static_cast<ULONG>(now);
        }

        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override
        {
            if (object == nullptr)
            {
                return E_POINTER;
            }
            if (riid == __uuidof(TInterface) || riid == IID_IUnknown)
            {
                *object = static_cast<TInterface*>(this);
                AddRef();
                return S_OK;
            }
            *object = nullptr;
            return E_NOINTERFACE;
        }

    private:
        RefCounted Refs;
    };

    // ---------- 窗口与初始化 ----------

    LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        switch (msg)
        {
            case WM_ERASEBKGND:
            {
                RECT client{};
                ::GetClientRect(hwnd, &client);
                HBRUSH brush = ::CreateSolidBrush(RGB(0xEE, 0xE3, 0xEB));
                ::FillRect(reinterpret_cast<HDC>(wParam), &client, brush);
                ::DeleteObject(brush);
                return 1;
            }
            case WM_SETFOCUS:
                if (S().controller != nullptr)
                {
                    S().controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
                }
                return 0;
            case WM_SIZE:
                if (S().controller != nullptr)
                {
                    RECT client{};
                    ::GetClientRect(hwnd, &client);
                    S().controller->put_Bounds(client);
                }
                return 0;
            default:
                break;
        }
        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    bool EnsureHostClass()
    {
        static bool registered = false;
        if (registered)
        {
            return true;
        }
        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW;
        windowClass.lpfnWndProc = HostWndProc;
        windowClass.hInstance = ::GetModuleHandleW(nullptr);
        windowClass.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        windowClass.lpszClassName = kHostClass;
        if (::RegisterClassExW(&windowClass) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        {
            return false;
        }
        registered = true;
        return true;
    }

    void ResizeHostWindow()
    {
        State& state = S();
        if (!state.hostCreated || state.host == nullptr || !::IsWindow(state.host))
        {
            return;
        }
        RECT client{};
        ::GetClientRect(state.main, &client);
        ::SetWindowPos(state.host, HWND_TOP, 0, 0, client.right, client.bottom,
                       SWP_NOACTIVATE | SWP_SHOWWINDOW);
        for (HWND child = ::GetWindow(state.host, GW_CHILD); child != nullptr; child = ::GetWindow(child, GW_HWNDNEXT))
        {
            if (!::IsWindowVisible(child))
            {
                ::ShowWindow(child, SW_SHOWNOACTIVATE);
            }
        }
        if (state.controller != nullptr)
        {
            RECT hostClient{};
            ::GetClientRect(state.host, &hostClient);
            state.controller->put_IsVisible(TRUE);
            state.controller->put_Bounds(hostClient);
            state.controller->NotifyParentWindowPositionChanged();
            UINT dpi = 96u;
            using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
            const auto dpiFn = reinterpret_cast<GetDpiForWindowFn>(
                ::GetProcAddress(::GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
            if (dpiFn != nullptr && state.main != nullptr)
            {
                dpi = dpiFn(state.main);
                if (dpi == 0u)
                {
                    dpi = 96u;
                }
            }
            ICoreWebView2Controller3* controller3 = nullptr;
            if (SUCCEEDED(state.controller->QueryInterface(IID_PPV_ARGS(&controller3))) && controller3 != nullptr)
            {
                controller3->put_ShouldDetectMonitorScaleChanges(TRUE);
                controller3->put_RasterizationScale(static_cast<double>(dpi) / 96.0);
                controller3->Release();
            }
        }
    }

    void SyncPosition()
    {
        State& state = S();
        if (state.controller == nullptr)
        {
            return;
        }
        state.controller->NotifyParentWindowPositionChanged();
    }

    void NoticeToShell(bool error, const wchar_t* text)
    {
        NotifyToast(error ? L"error" : L"info", error ? L"出错" : L"提示", text != nullptr ? text : L"");
    }

    void ApplyDwmFramelessShadow(HWND hwnd, bool frameless)
    {
        if (hwnd == nullptr || !::IsWindow(hwnd))
        {
            return;
        }
        struct DwmMargins
        {
            int cxLeftWidth;
            int cxRightWidth;
            int cyTopHeight;
            int cyBottomHeight;
        };
        HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll");
        if (dwm != nullptr)
        {
            using ExtendFn = HRESULT(WINAPI*)(HWND, const DwmMargins*);
            using SetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
            auto extendFn = reinterpret_cast<ExtendFn>(::GetProcAddress(dwm, "DwmExtendFrameIntoClientArea"));
            auto setAttrFn = reinterpret_cast<SetAttrFn>(::GetProcAddress(dwm, "DwmSetWindowAttribute"));
            if (extendFn != nullptr)
            {
                const DwmMargins margins = frameless ? DwmMargins{ 0, 0, 1, 0 } : DwmMargins{ 0, 0, 0, 0 };
                extendFn(hwnd, &margins);
            }
            if (setAttrFn != nullptr)
            {
                const DWORD cornerPref = 2u; // DWMWCP_ROUND
                setAttrFn(hwnd, 33u /* DWMWA_WINDOW_CORNER_PREFERENCE */, &cornerPref, sizeof(cornerPref));
            }
            ::FreeLibrary(dwm);
        }
        ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }

    // COM 完成回调里只记下原因，回到窗口消息循环后再关控制器和显示提示。
    void FailClosed(const wchar_t* reason, const wchar_t* title, const std::wstring& body, HRESULT hr)
    {
        State& state = S();
        if (!state.context || !state.fallback.empty()) return;
        state.fallback = std::wstring(title) + L"\r\n\r\n" + body;
        EndSubscription();
        state.handshakeDeadline = 0;
        ::KillTimer(state.main, kHandshakeTimer);
        const std::wstring detail = FAILED(hr) ? Host::Format(L" HRESULT=0x%08lX", static_cast<unsigned long>(hr)) : L"";
        Host::LogLine(Log::Level::Error, std::wstring(L"[desktop] fallback ") + reason + detail + L" " + title);
        ::PostMessageW(state.main, kFallbackMessage, 0, 0);
    }

    void OpenFallback(UiContext& context)
    {
        State& state = S();
        if (state.context != &context || state.fallback.empty() || context.InWebViewRequest || context.Closing) return;
        const auto message = std::move(state.fallback);
        Detach();
        ApplyDwmFramelessShadow(context.Window, false);
        OpenLegacyView(context);
        Host::ShowError(context.Window, message);
    }

    void CheckHandshake()
    {
        State& state = S();
        if (!state.context) return;
        if (state.handshakeDeadline && ::GetTickCount64() >= state.handshakeDeadline)
        {
            FailClosed(L"ready-timeout", L"WebView2 界面启动超时。",
                       L"15 秒内未收到页面就绪消息，已切换到 Win32 界面。请检查 shell 目录中的界面文件。");
        }
        if (!state.fallback.empty()) OpenFallback(*state.context);
    }

    // ---------- WebView2 回调 ----------

    class EnvironmentHandler final : public HandlerBase<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                                                       EnvironmentHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Environment* environment) override;
    };

    class ControllerHandler final
        : public HandlerBase<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, ControllerHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(HRESULT result, ICoreWebView2Controller* controller) override;
    };

    class ProcessFailedHandler final
        : public HandlerBase<ICoreWebView2ProcessFailedEventHandler, ProcessFailedHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args) override
        {
            if (sender != S().webview || !args) return S_OK;
            COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
            if (FAILED(args->get_ProcessFailedKind(&kind))) return S_OK;
            if (kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED ||
                kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED ||
                kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE)
            {
                FailClosed(L"process-failed", L"WebView2 界面已退出或无响应。", L"已切换到 Win32 界面。");
            }
            return S_OK;
        }
    };

    class NavigationHandler final
        : public HandlerBase<ICoreWebView2NavigationStartingEventHandler, NavigationHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) override
        {
            LPWSTR raw = nullptr;
            if (args == nullptr || FAILED(args->get_Uri(&raw)))
            {
                return S_OK;
            }
            const std::wstring uri = TakeCoString(raw);
            if (!IsTrustedOrigin(uri))
            {
                args->put_Cancel(TRUE);
                Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已阻止导航：" + uri);
            }
            else if (S().ready)
            {
                BeginHandshake();
            }
            return S_OK;
        }
    };

    class NewWindowHandler final
        : public HandlerBase<ICoreWebView2NewWindowRequestedEventHandler, NewWindowHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) override
        {
            if (args == nullptr)
            {
                return S_OK;
            }
            LPWSTR raw = nullptr;
            if (SUCCEEDED(args->get_Uri(&raw)))
            {
                const std::wstring uri = TakeCoString(raw);
                if (!IsTrustedOrigin(uri))
                {
                    Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已阻止新窗口：" + uri);
                }
            }
            // 无论 URL 是什么都不开新窗口：本界面没有多窗口语义。
            args->put_Handled(TRUE);
            return S_OK;
        }
    };

    class DownloadHandler final
        : public HandlerBase<ICoreWebView2DownloadStartingEventHandler, DownloadHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) override
        {
            if (args == nullptr)
            {
                return S_OK;
            }
            // 本界面没有任何下载语义：一律取消并吞掉默认下载 UI。
            args->put_Cancel(TRUE);
            args->put_Handled(TRUE);
            Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已阻止下载");
            return S_OK;
        }
    };

    class ResourceHandler final
        : public HandlerBase<ICoreWebView2WebResourceRequestedEventHandler, ResourceHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) override
        {
            if (args == nullptr || S().environment == nullptr)
            {
                return S_OK;
            }
            ICoreWebView2WebResourceRequest* request = nullptr;
            if (FAILED(args->get_Request(&request)) || request == nullptr)
            {
                return S_OK;
            }
            LPWSTR raw = nullptr;
            const bool hasUri = SUCCEEDED(request->get_Uri(&raw));
            const std::wstring uri = hasUri ? TakeCoString(raw) : std::wstring();
            request->Release();
            if (hasUri && IsTrustedOrigin(uri))
            {
                return S_OK;
            }
            // 非 yua.local 的请求一律 403：界面是自包含的，不该有任何外网资源。
            ICoreWebView2WebResourceResponse* response = nullptr;
            if (SUCCEEDED(S().environment->CreateWebResourceResponse(
                    nullptr, 403, L"Forbidden", L"Content-Type: text/plain", &response)) &&
                response != nullptr)
            {
                args->put_Response(response);
                response->Release();
            }
            Host::LogLine(Log::Level::Warn, L"[YuaExtract] 已阻止外部资源：" + uri);
            return S_OK;
        }
    };

    class MessageHandler final
        : public HandlerBase<ICoreWebView2WebMessageReceivedEventHandler, MessageHandler>
    {
    public:
        HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) override
        {
            State& state = S();
            if (!args || !state.context || !state.fallback.empty() || sender != state.webview)
            {
                return S_OK;
            }
            LPWSTR rawSource = nullptr;
            if (FAILED(args->get_Source(&rawSource)))
            {
                RejectMessage(L"无法读取消息来源");
                return S_OK;
            }
            const std::wstring source = TakeCoString(rawSource);
            if (!IsTrustedOrigin(source))
            {
                RejectMessage(L"来源不是 https://yua.local/");
                return S_OK;
            }

            LPWSTR rawJson = nullptr;
            if (FAILED(args->get_WebMessageAsJson(&rawJson)))
            {
                RejectMessage(L"无法读取消息体");
                return S_OK;
            }
            JsonValue document;
            if (const wchar_t* error = ReadRequest(ToUtf8(TakeCoString(rawJson)), document))
            {
                RejectMessage(error);
                return S_OK;
            }
            const std::wstring type = document.MemberText("type");

            if (!state.ready && type != L"ready")
            {
                RejectMessage(L"页面尚未握手");
                return S_OK;
            }

            // 到这一步已经是可信请求：分发到真实后端。异常不允许把 UI 线程带走。
            struct WebViewRequestScope
            {
                bool& Flag;
                bool Prev;
                explicit WebViewRequestScope(bool& flag) : Flag(flag), Prev(flag) { Flag = true; }
                ~WebViewRequestScope() { Flag = Prev; }
            } requestScope(state.context->InWebViewRequest);
            try
            {
                const auto droppedFiles = type == L"enqueueXp3" ? DroppedBatchFiles(args) : std::vector<std::wstring>();
                HandleRequest(*state.context, document, droppedFiles);
            }
            catch (...)
            {
                NotifyToast(L"error", L"宿主异常", L"处理请求时发生未捕获异常，详见日志。");
                Host::LogLine(Log::Level::Error, L"[YuaExtract] 处理 WebView2 请求时发生异常：" + type);
            }
            return S_OK;
        }
    };

    HRESULT STDMETHODCALLTYPE EnvironmentHandler::Invoke(HRESULT result, ICoreWebView2Environment* environment)
    {
        State& state = S();
        if (!state.attached || !state.fallback.empty()) return S_OK;
        if (FAILED(result) || !environment)
        {
            FailClosed(L"runtime", L"无法初始化 WebView2 运行时。",
                       L"请安装 Microsoft Edge WebView2 Runtime 后重新启动 YuaExtract。", result);
            return S_OK;
        }
        state.environment = environment;
        environment->AddRef();
        LPWSTR version = nullptr;
        if (SUCCEEDED(environment->get_BrowserVersionString(&version)))
            Host::LogLine(Log::Level::Info, L"[desktop] runtime " + TakeCoString(version));
        auto* handler = new ControllerHandler();
        const HRESULT created = environment->CreateCoreWebView2Controller(state.host, handler);
        handler->Release();
        if (FAILED(created))
        {
            FailClosed(L"controller", L"无法创建 WebView2 控制器。", L"已切换到 Win32 界面。", created);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ControllerHandler::Invoke(HRESULT result, ICoreWebView2Controller* controller)
    {
        State& state = S();
        if (!state.attached || !state.fallback.empty())
        {
            if (controller) controller->Close();
            return S_OK;
        }
        if (FAILED(result) || controller == nullptr)
        {
            FailClosed(L"controller", L"无法创建 WebView2 控制器。", L"已切换到 Win32 界面。", result);
            return S_OK;
        }
        state.controller = controller;
        controller->AddRef();
        ICoreWebView2Controller2* controller2 = nullptr;
        if (SUCCEEDED(controller->QueryInterface(IID_PPV_ARGS(&controller2))) && controller2 != nullptr)
        {
            COREWEBVIEW2_COLOR bg{ 255, 0xEE, 0xE3, 0xEB };
            controller2->put_DefaultBackgroundColor(bg);
            controller2->Release();
        }
        controller->put_IsVisible(TRUE);
        controller->put_ZoomFactor(1.0);

        ICoreWebView2* webview = nullptr;
        const HRESULT viewResult = controller->get_CoreWebView2(&webview);
        if (FAILED(viewResult) || !webview)
        {
            FailClosed(L"view", L"无法取得 WebView2 视图。", L"已切换到 Win32 界面。", viewResult);
            return S_OK;
        }
        state.webview = webview; // get_CoreWebView2 已交付一个引用。

        ICoreWebView2Settings* settings = nullptr;
        if (SUCCEEDED(webview->get_Settings(&settings)) && settings != nullptr)
        {
            settings->put_AreHostObjectsAllowed(FALSE);
            settings->put_AreDefaultContextMenusEnabled(FALSE);
            settings->put_IsStatusBarEnabled(FALSE);
            settings->put_IsZoomControlEnabled(FALSE);
            settings->put_AreDevToolsEnabled(FALSE);
            settings->put_IsBuiltInErrorPageEnabled(FALSE);
            settings->put_IsScriptEnabled(TRUE);
            ICoreWebView2Settings3* settings3 = nullptr;
            if (SUCCEEDED(settings->QueryInterface(IID_PPV_ARGS(&settings3))) && settings3 != nullptr)
            {
                settings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
                settings3->Release();
            }
            settings->Release();
        }

        EventRegistrationToken token{};
        ICoreWebView2NavigationStartingEventHandler* navigation = new NavigationHandler();
        const HRESULT navigationResult = webview->add_NavigationStarting(navigation, &token);
        navigation->Release();
        auto* failure = new ProcessFailedHandler();
        const HRESULT failureResult = webview->add_ProcessFailed(failure, &token);
        failure->Release();
        if (FAILED(navigationResult) || FAILED(failureResult))
        {
            FailClosed(L"view-events", L"无法订阅 WebView2 页面事件。", L"已切换到 Win32 界面。",
                       FAILED(navigationResult) ? navigationResult : failureResult);
            return S_OK;
        }
        ICoreWebView2NewWindowRequestedEventHandler* newWindow = new NewWindowHandler();
        webview->add_NewWindowRequested(newWindow, &token);
        newWindow->Release();
        ICoreWebView2WebMessageReceivedEventHandler* messages = new MessageHandler();
        const HRESULT subscribed = webview->add_WebMessageReceived(messages, &token);
        messages->Release();
        if (FAILED(subscribed))
        {
            FailClosed(L"messages", L"无法订阅 WebView2 界面消息。", L"已切换到 Win32 界面。", subscribed);
            return S_OK;
        }
        if (!state.resourceFilterAdded)
        {
            webview->AddWebResourceRequestedFilter(L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            state.resourceFilterAdded = true;
        }
        ICoreWebView2WebResourceRequestedEventHandler* resources = new ResourceHandler();
        webview->add_WebResourceRequested(resources, &token);
        resources->Release();
        ICoreWebView2_4* webview4 = nullptr;
        if (SUCCEEDED(webview->QueryInterface(IID_PPV_ARGS(&webview4))) && webview4 != nullptr)
        {
            ICoreWebView2DownloadStartingEventHandler* download = new DownloadHandler();
            webview4->add_DownloadStarting(download, &token);
            download->Release();
            webview4->Release();
        }

        // 虚拟源：https://yua.local/ → <LoaderDir>/shell/
        ICoreWebView2_3* webview3 = nullptr;
        HRESULT mapped = webview->QueryInterface(IID_PPV_ARGS(&webview3));
        if (SUCCEEDED(mapped))
        {
            const auto shellDirectory = JoinPath(Host::LoaderDirectory(), L"shell");
            mapped = webview3->SetVirtualHostNameToFolderMapping(
                kVirtualHost, shellDirectory.c_str(), COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
            webview3->Release();
        }
        if (FAILED(mapped))
        {
            FailClosed(L"mapping", L"无法映射本地界面目录。", L"请检查 WebView2 Runtime 版本。", mapped);
            return S_OK;
        }
        ResizeHostWindow();
        const std::wstring url = std::wstring(kOriginPrefix) + L"index.html";
        const HRESULT navigated = webview->Navigate(url.c_str());
        if (FAILED(navigated))
        {
            FailClosed(L"navigation", L"无法打开本地界面。", L"请检查 shell 目录中的界面文件。", navigated);
        }
        return S_OK;
    }

    // ---------- 公共入口 ----------

    void Attach(UiContext& context)
    {
        State& state = S();
        if (state.attached)
        {
            return;
        }
        state.main = context.Window;
        state.context = &context;

        const std::wstring shellDirectory = JoinPath(Host::LoaderDirectory(), L"shell");
        const std::wstring indexPath = JoinPath(shellDirectory, L"index.html");
        if (::GetFileAttributesW(indexPath.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            // fail-closed：缺外壳就明确报错并留在 Win32 界面，绝不假装成功。
            FailClosed(L"missing-shell", L"缺少 shell 界面资源。",
                       L"找不到：\r\n" + indexPath +
                           L"\r\n\r\n请确认发布结构为：YuaExtract.exe + shell\\（index.html / assets / brand）。\r\n"
                           L"在此之前界面会保持原生的 Win32 版本。");
            return;
        }

        const HRESULT com = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(com))
        {
            FailClosed(L"com", L"无法初始化 COM（STA）。", L"已切换到 Win32 界面。", com);
            return;
        }
        state.comInitialized = SUCCEEDED(com);

        if (!EnsureHostClass())
        {
            FailClosed(L"window-class", L"无法注册 WebView2 宿主窗口类。", L"界面会保持原生的 Win32 版本。");
            return;
        }

        RECT client{};
        ::GetClientRect(context.Window, &client);
        state.host = ::CreateWindowExW(0, kHostClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
                                       0, 0, client.right, client.bottom, context.Window, nullptr,
                                       ::GetModuleHandleW(nullptr), nullptr);
        if (state.host == nullptr)
        {
            FailClosed(L"host-window", L"无法创建 WebView2 宿主窗口。", L"界面会保持原生的 Win32 版本。");
            return;
        }

        state.attached = true;
        state.hostCreated = true;
        Host::SetLogSink(&NotifyLog);
        Host::SetNoticeSink(&NoticeToShell);
        ApplyDwmFramelessShadow(context.Window, true);
        ResizeHostWindow();

        const std::wstring userData = JoinPath(Host::LogDirectory(), L"WebView2Data");
        BeginHandshake();
        auto* handler = new EnvironmentHandler();
        const HRESULT created = ::CreateCoreWebView2EnvironmentWithOptions(nullptr, userData.c_str(), nullptr, handler);
        handler->Release();
        if (FAILED(created))
        {
            FailClosed(L"runtime", L"无法初始化 WebView2 运行时。",
                       L"请安装 Microsoft Edge WebView2 Runtime 后重新启动 YuaExtract。", created);
        }
    }

    void Resize(UiContext& context)
    {
        (void)context;
        ResizeHostWindow();
    }

    void Detach()
    {
        State& state = S();
        state.attached = false;
        state.context = nullptr;
        state.handshakeDeadline = 0;
        if (state.main) ::KillTimer(state.main, kHandshakeTimer);
        // 回退到 Win32 时任务仍归主窗口所有。关闭窗口由 TryStopJobForClose 负责取消。
        EndSubscription();
        Host::SetLogSink(nullptr);
        Host::SetNoticeSink(nullptr);
        if (state.webview != nullptr)
        {
            state.webview->Release();
            state.webview = nullptr;
        }
        if (state.controller != nullptr)
        {
            state.controller->Close();
            state.controller->Release();
            state.controller = nullptr;
        }
        if (state.environment != nullptr)
        {
            state.environment->Release();
            state.environment = nullptr;
        }
        if (state.host != nullptr && ::IsWindow(state.host))
        {
            ::DestroyWindow(state.host);
        }
        state.host = nullptr;
        state.hostCreated = false;
        if (state.comInitialized)
        {
            ::CoUninitialize();
            state.comInitialized = false;
        }
        state.fallback.clear();
        state.resourceFilterAdded = false;
        state.main = nullptr;
        state.lastWorkspace.clear();
        state.lastLibrary.clear();
    }
}
