// Included inside Bridge, after JSON helpers and the native UI actions.
    std::string BatchSnapshotJson(const BatchHost::Snapshot& batch)
    {
        std::vector<std::string> tasks;
        long long running = 0, done = 0, failed = 0, cancelled = 0;
        for (size_t index = 0; index < batch.tasks.size(); ++index)
        {
            const auto& task = batch.tasks[index];
            const wchar_t* status = L"queued";
            switch (task.state)
            {
                case BatchIpc::TaskState::Running: status = L"running"; ++running; break;
                case BatchIpc::TaskState::Done: status = L"done"; ++done; break;
                case BatchIpc::TaskState::Failed: status = L"failed"; ++failed; break;
                case BatchIpc::TaskState::Cancelled: status = L"cancelled"; ++cancelled; break;
                default: break;
            }
            const double progress = task.state == BatchIpc::TaskState::Done ? 1.0 :
                task.total ? (std::min)(1.0, static_cast<double>(task.current) / task.total) : 0.0;
            tasks.push_back(JsonObject({
                {"id", JsonString(std::to_wstring(batch.batchId) + L"-" + std::to_wstring(index + 1))},
                {"file", JsonString(task.path)}, {"status", JsonString(status)},
                {"progress", JsonDouble(progress)}, {"detail", JsonString(task.detail)}, {"size", JsonString(L"")}
            }));
        }
        return JsonObject({
            {"type", JsonString(L"batch")}, {"sessionId", JsonString(batch.sessionId)},
            {"batchId", JsonString(std::to_wstring(batch.batchId))}, {"state", JsonString(batch.state)},
            {"busy", JsonBool(batch.busy)}, {"error", JsonString(batch.error)},
            {"outputDir", JsonString(batch.outputDir)}, {"tasks", JsonArray(tasks)},
            {"stats", JsonObject({{"total", JsonNumber(batch.tasks.size())},
                {"batch", JsonNumber(done + failed + cancelled)}, {"batchTotal", JsonNumber(batch.tasks.size())},
                {"running", JsonNumber(running)}, {"done", JsonNumber(done)}, {"failed", JsonNumber(failed)}})}
        });
    }

    void RenderLegacyBatch(UiContext& context, const BatchHost::Snapshot& batch)
    {
        if (!batch.busy)
        {
            SetTaskIdle(context);
            if (batch.state == L"interrupted") SetTaskText(context, L"批量任务已中断");
            else if (batch.state == L"failed")
                SetTaskText(context, batch.error.empty() ? L"批量任务失败" : L"批量任务失败  " + batch.error);
            return;
        }

        // 与网页的 stats.batch 一致，按已结束的任务数显示进度。
        const auto finished = std::count_if(batch.tasks.begin(), batch.tasks.end(), [](const auto& task) {
            using BatchIpc::TaskState;
            return task.state == TaskState::Done || task.state == TaskState::Failed || task.state == TaskState::Cancelled;
        });
        const auto total = batch.tasks.size();
        SetTaskProgress(context, total ? static_cast<unsigned int>(100ULL * finished / total) : 0);
        const bool cancelling = batch.state == L"cancelling";
        const bool interrupted = batch.state == L"interrupted";
        std::wstring stage = L"批量任务";
        if (cancelling) stage = L"正在取消批量任务";
        else if (interrupted) stage = L"批量任务已中断，正在等待退出";
        else if (batch.state == L"preparing") stage = L"正在准备批量任务";
        SetTaskText(context, stage + L"  " + std::to_wstring(finished) + L"/" + std::to_wstring(total));
        ::EnableWindow(::GetDlgItem(context.Window, IDC_YUA_TASK_CANCEL), !cancelling && !interrupted);
    }

    void PollBatch(UiContext& context, bool force)
    {
        const auto batch = context.Batch.Get();
        if (!force && batch.revision == context.BatchRevision) return;
        context.BatchRevision = batch.revision;
        if (!context.LegacyReady) Emit(BatchSnapshotJson(batch));
        else if ((batch.busy || context.BatchWasBusy) && !ActiveJob(context))
        {
            RenderLegacyBatch(context, batch);
            SetJobInteractionLocked(context, batch.busy);
        }
        if (context.BatchWasBusy && !batch.busy)
        {
            RefreshProbes(context, false);
            context.RenderedOverview.clear();
            UpdateOverview(context);
            NotifyWorkspace(context);
        }
        context.BatchWasBusy = batch.busy;
    }

    bool BatchConflictingRequest(const std::wstring& type)
    {
        static const wchar_t* commands[] = {
            L"browseExe", L"setTarget", L"setMode", L"selectExtension", L"runStep", L"cleanDirs",
            L"generateSet", L"dryRunSet", L"installSet", L"startRestore", L"startCollectDemo",
            L"clearCollectFiles", L"openLegacy", L"saveMeta", L"downloadRemote",
            L"pickSourceDir", L"pickTestDir", L"enqueueXp3", L"startBatch"
        };
        for (const auto command : commands) if (type == command) return true;
        return false;
    }

    std::vector<std::wstring> PickBatchFiles(UiContext& context)
    {
        std::vector<wchar_t> buffer(65536);
        OPENFILENAMEW picker{};
        picker.lStructSize = sizeof(picker);
        picker.hwndOwner = context.Window;
        picker.lpstrFilter = L"XP3 封包 (*.xp3)\0*.xp3\0\0";
        picker.lpstrFile = buffer.data();
        picker.nMaxFile = static_cast<DWORD>(buffer.size());
        picker.lpstrInitialDir = context.Workspace.Paths.GameDir.empty() ? nullptr : context.Workspace.Paths.GameDir.c_str();
        picker.Flags = OFN_EXPLORER | OFN_ALLOWMULTISELECT | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (!::GetOpenFileNameW(&picker))
        {
            if (::CommDlgExtendedError()) NotifyToast(L"error", L"文件选择失败", L"所选路径过多，请分批选择。");
            return {};
        }
        const std::wstring first = buffer.data();
        const wchar_t* name = buffer.data() + first.size() + 1;
        if (!*name) return {first};
        std::vector<std::wstring> paths;
        for (; *name; name += ::wcslen(name) + 1) paths.push_back(JoinPath(first, name));
        return paths;
    }

    void StartBatch(UiContext& context, const std::wstring& requestedOutput)
    {
        if (RejectIfTargetChangeBusy(context, L"开始批量提取")) return;
        if (context.Batch.Get().tasks.empty())
        { NotifyToast(L"warn", L"没有封包", L"请先选择 XP3 文件。"); return; }
        if (RequireTarget(context).empty()) { PollBatch(context, true); return; }
        if (!Host::ModuleExists(L"CxdecExtractorUI.dll"))
        { NotifyToast(L"error", L"缺少模块", Host::ModuleMissingHint(L"CxdecExtractorUI.dll").c_str()); return; }
        std::wstring output = requestedOutput.empty() ? context.Workspace.Paths.ExtractDir : requestedOutput;
        if (!BatchHost::AbsolutePath(output))
        {
            if (output.find(L':') != std::wstring::npos)
            { NotifyToast(L"error", L"输出目录无效", L"请使用绝对路径或相对于游戏目录的路径。"); return; }
            output = JoinPath(context.Workspace.Paths.GameDir, output);
        }
        output = BatchHost::FullPath(output);
        const DWORD attrs = output.empty() ? INVALID_FILE_ATTRIBUTES : ::GetFileAttributesW(output.c_str());
        if (output.empty() || (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)))
        { NotifyToast(L"error", L"输出目录无效", L"无法解析目录，或该路径已经是一个文件。"); return; }
        if (!EnsureTargetReadyForLaunch(context)) { PollBatch(context, true); return; }
        bool launch = false;
        std::wstring error;
        if (!context.Batch.Begin(context.Workspace.Paths.GameExe, output, launch, error))
        { NotifyToast(L"error", L"无法开始批量提取", error.c_str()); return; }
        ::SetTimer(context.Window, kBatchPollTimerId, 100, nullptr);
        PollBatch(context, true);
        NotifyOverlay(L"batch", true);
        if (launch)
        {
            // Responsive injection pumps timers. Keep close/target operations from destroying this stack.
            context.PrepareBusy = true;
            HANDLE process = nullptr;
            const bool launched = Host::LaunchGameWithModule(context.Window, L"CxdecExtractorUI.dll", L"", error,
                                                              context.Batch.PipeName(), &process);
            context.PrepareBusy = false;
            if (!launched) context.Batch.LaunchFailed(error);
            else context.Batch.AttachProcess(process);
        }
        PollBatch(context, true);
    }

    // The File objects come from the trusted WebView event, never from File.name or JS path guesses.
    std::vector<std::wstring> DroppedBatchFiles(ICoreWebView2WebMessageReceivedEventArgs* args)
    {
        std::vector<std::wstring> paths;
        ICoreWebView2WebMessageReceivedEventArgs2* extended = nullptr;
        if (!args || FAILED(args->QueryInterface(IID_PPV_ARGS(&extended)))) return paths;
        ICoreWebView2ObjectCollectionView* objects = nullptr;
        const HRESULT result = extended->get_AdditionalObjects(&objects);
        extended->Release();
        if (FAILED(result) || !objects) return paths;
        UINT32 count = 0;
        if (SUCCEEDED(objects->get_Count(&count)) && count <= BatchIpc::MaxFiles)
        {
            for (UINT32 index = 0; index < count; ++index)
            {
                IUnknown* object = nullptr;
                if (FAILED(objects->GetValueAtIndex(index, &object)) || !object) continue;
                ICoreWebView2File* file = nullptr;
                if (SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(&file))))
                {
                    LPWSTR path = nullptr;
                    if (SUCCEEDED(file->get_Path(&path)) && path) paths.emplace_back(path);
                    ::CoTaskMemFree(path);
                    file->Release();
                }
                object->Release();
            }
        }
        objects->Release();
        return paths;
    }
