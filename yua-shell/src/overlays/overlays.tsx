import { useEffect, useMemo, useRef, useState } from "react";
import { ArrowDown, ArrowUp, FileArchive, FileQuestion, FolderOpen, HelpCircle, Plus, RotateCcw, Settings2, Sparkles, Square, Trash2, X } from "lucide-react";
import { fmtDur, fmtInt, fmtPct, fmtTime, midTrunc } from "../lib/format";
import { isBatchActive, isBatchBusy } from "../lib/interaction";
import { VirtualList } from "../lib/virtualList";
import { Meter, PathLine, PetalBurst } from "../ui/widgets";
import { Ring } from "../ui/desk";
import { SettingsScreen } from "../screens/screens";
import { localizeText } from "../i18n";
import { useStore } from "../store";
import type { DownloadSource, OverlayId, RestoreOptions } from "../types";

export function OverlayRoot() {
  const s = useStore();
  return (
    <>
      {s.overlays.restore && <RestoreOverlay />}
      {s.overlays.collect && <CollectOverlay />}
      {s.overlays.batch && <BatchOverlay />}
      {s.overlays.online && <OnlineOverlay />}
      {s.overlays.meta && <MetaOverlay />}
      {s.overlays.legacy && <LegacyOverlay />}
      {s.overlays.notes && <NotesOverlay />}
      {s.overlays.settings && <SettingsOverlay />}
      {s.palette && <Palette />}
      {s.confirm && <ConfirmDialog />}
      <Toasts />
    </>
  );
}

function useFocusTrap(active: boolean) {
  const ref = useRef<HTMLDivElement>(null);
  useEffect(() => {
    if (!active) return;
    const root = ref.current;
    if (!root) return;
    const sel = "a[href],button:not([disabled]),input:not([disabled]),textarea:not([disabled]),select:not([disabled]),[tabindex]:not([tabindex=\"-1\"])";
    const list = () => [...root.querySelectorAll<HTMLElement>(sel)];
    const first = list()[0];
    first?.focus();
    const onKey = (e: KeyboardEvent) => {
      if (e.key !== "Tab") return;
      const items = list();
      if (!items.length) return;
      const i = items.indexOf(document.activeElement as HTMLElement);
      if (e.shiftKey && i <= 0) { e.preventDefault(); items[items.length - 1].focus(); }
      else if (!e.shiftKey && (i === items.length - 1 || i < 0)) { e.preventDefault(); items[0].focus(); }
    };
    root.addEventListener("keydown", onKey);
    return () => root.removeEventListener("keydown", onKey);
  }, [active]);
  return ref;
}

function Frame({
  id, title, children, footer, narrow,
}: {
  id: OverlayId;
  title: string;
  children: React.ReactNode;
  footer?: React.ReactNode;
  narrow?: boolean;
}) {
  const s = useStore();
  const ref = useFocusTrap(true);
  return (
    <div className="scrim" onMouseDown={(e) => { if (e.target === e.currentTarget) s.openOverlay(id, false); }}>
      <div ref={ref} className={`dialog ${narrow ? "narrow" : ""}`} role="dialog" aria-modal="true" aria-labelledby={`${id}-title`}>
        <header>
          <h3 id={`${id}-title`}>{title}</h3>
          <button className="icon-btn" aria-label={s.t.close} onClick={() => s.openOverlay(id, false)}><X size={16} /></button>
        </header>
        <div className="body-pad">{children}</div>
        {footer && <footer>{footer}</footer>}
      </div>
    </div>
  );
}

function RestoreOverlay() {
  const s = useStore();
  const t = s.t;
  const [opts, setOpts] = useState<RestoreOptions>({
    outputDir: s.workspace.restoreDir || "Restored_Extractor_Output",
    threads: 4,
    keepUnresolved: false,
    inferNames: false,
  });
  const running = s.restoreTasks.some((x) => x.status === "running" || x.status === "mining" || x.status === "queued")
    || (s.job.kind === "restore" && (s.job.status === "running" || s.job.status === "cancelling"));
  useEffect(() => {
    if (!running && s.workspace.restoreDir) {
      setOpts((prev) => ({ ...prev, outputDir: s.workspace.restoreDir! }));
    }
  }, [s.workspace.restoreDir, running]);
  const done = s.job.kind === "restore" && s.job.status === "success" && !s.restoreTasks.some((x) => x.status === "running" || x.status === "mining" || x.status === "queued");
  const failed = !!s.restoreError || (s.job.kind === "restore" && s.job.status === "error");
  const errorText = useRef<HTMLTextAreaElement>(null);
  const copyError = async () => {
    if (!s.restoreError) return;
    try {
      await navigator.clipboard.writeText(s.restoreError);
    } catch {
      const field = errorText.current;
      if (!field) return;
      field.focus();
      field.select();
      let copied = false;
      try { copied = document.execCommand("copy"); } catch { /* Leave the text selected. */ }
      if (!copied) {
        s.notify(t.restoreErrorCopyFailed, undefined, "warn");
        return;
      }
    }
    s.notify(t.restoreErrorCopied);
  };
  const [burst, setBurst] = useState(0);
  const [optHelp, setOptHelp] = useState(false);
  useEffect(() => {
    if (done) setBurst((n) => n + 1);
  }, [done]);
  const total = s.restoreStats.hashed || s.restoreStats.total || 0;
  const processed = s.restoreStats.restored + s.restoreStats.kept + s.restoreStats.discarded;
  const overall = done && s.restoreStats.finalRate != null
    ? s.restoreStats.finalRate
    : s.restoreTasks.length
      ? s.restoreTasks.reduce((a, task) => a + task.progress, 0) / s.restoreTasks.length
      : (running ? s.job.progress : 0);
  return (
    <>
      <PetalBurst fire={burst} />
      <Frame
        id="restore"
        title={t.restoreTitle}
        footer={
          <>
            <span className="note num">
              {t.statTotal} {fmtInt(s.restoreStats.total)} · {t.statRunning} {fmtInt(s.restoreStats.running)} · {t.statQueued} {fmtInt(s.restoreStats.queued)} · {t.statDone} {fmtInt(s.restoreStats.done)} · {t.statFailed} {fmtInt(s.restoreStats.failed)}
            </span>
            <div className="row">
              <button className="btn" onClick={() => s.send({ type: "openRestoreDir" })}>{t.openRestore}</button>
              {(done || s.workspace.reportReady) && (
                <button className="btn" onClick={() => s.send({ type: "openRestoreReport" })}>{t.viewReport}</button>
              )}
              {running ? (
                <button className="btn-danger" onClick={() => s.send({ type: "stopRestore" })}>{t.stopRestore}</button>
              ) : (
                <button className="btn-primary" onClick={() => s.send({ type: "startRestore", opts })}>
                  <span>{t.start}</span>
                </button>
              )}
              <button className="btn" onClick={() => { if (running) s.send({ type: "stopRestore" }); s.openOverlay("restore", false); }}>{t.back}</button>
            </div>
          </>
        }
      >
        <div className="restore-top">
          <div className="restore-opts">
            <div className="field-row">
              <label className="grow">{t.outputDir}<input className="field" value={opts.outputDir} onChange={(e) => setOpts({ ...opts, outputDir: e.target.value })} /></label>
              <label className="threads">{t.threads}<input className="field" type="number" min={1} max={32} value={opts.threads} onChange={(e) => setOpts({ ...opts, threads: Math.max(1, Math.min(32, Number(e.target.value) || 1)) })} /></label>
            </div>
            <div className="opt-toggles">
              <button type="button" className="chip" aria-pressed={opts.keepUnresolved} onClick={() => setOpts({ ...opts, keepUnresolved: !opts.keepUnresolved })}>
                <FileQuestion size={14} /><span>{s.locale === "zh" ? "保留未还原" : t.keepUnresolved}</span>
              </button>
              <button type="button" className="chip" aria-pressed={opts.inferNames} onClick={() => setOpts({ ...opts, inferNames: !opts.inferNames })}>
                <Sparkles size={14} /><span>{s.locale === "zh" ? "推测文件名" : t.infer}</span>
              </button>
              <button type="button" className="icon-btn" aria-expanded={optHelp} aria-controls="restore-opt-help" onClick={() => setOptHelp((v) => !v)}>
                <HelpCircle size={15} />
                <span className="note">{s.locale === "zh" ? "说明" : "Help"}</span>
              </button>
            </div>
            {optHelp && (
              <p className="opt-help note" id="restore-opt-help" tabIndex={0}>
                {t.keepUnresolved} {t.infer}
              </p>
            )}
          </div>
          <div className="restore-hero">
            <Ring
              value={overall}
              label={t.result}
              sub={failed ? t.failed : done && s.restoreStats.finalRate != null
                ? `${fmtPct(s.restoreStats.finalRate)} · ${fmtInt(s.restoreStats.restored)} / ${fmtInt(s.restoreStats.hashed)}`
                : `${fmtInt(Math.max(processed, s.restoreStats.done))} / ${fmtInt(total || s.restoreStats.total)}`}
            />
            {s.mining && <p className="note">{localizeText(s.mining, s.locale)}</p>}
          </div>
        </div>
        {s.restoreError && (
          <section className="restore-error" aria-labelledby="restore-error-title">
            <div className="restore-error-head">
              <h2 className="section-h" id="restore-error-title">{t.restoreErrorDetails}</h2>
              <button type="button" className="btn compact-btn" onClick={() => void copyError()}>{t.restoreErrorCopy}</button>
            </div>
            <textarea ref={errorText} className="field" aria-labelledby="restore-error-title" readOnly rows={4} value={s.restoreError} />
          </section>
        )}
        <div className="split-lib restore-split">
          <div>
            <h2 className="section-h">{t.taskOverview}</h2>
            <div className="pack-list">
              {s.restoreTasks.map((task) => (
                <div key={task.id} className="pack-row" data-status={task.status}>
                  <span className="pack-ico" aria-hidden><FileArchive size={15} /></span>
                  <div>
                    <b title={task.pack}>{task.pack}</b>
                    <small title={task.current}>{statusLabel(t, task.status)} · {midTrunc(task.current, 28)}</small>
                    <Meter value={task.progress} good={task.status === "done"} />
                  </div>
                  <span className="num">{Math.round(task.progress * 100)}%</span>
                </div>
              ))}
              {!s.restoreTasks.length && <div className="empty">{s.locale === "zh" ? "点「开始」后出现分包进度。" : "Packs appear after you start."}</div>}
            </div>
          </div>
          <div>
            <h2 className="section-h">{t.detailLog}</h2>
            <VirtualList
              className="log-list"
              items={s.logs.filter((l) => l.source === "Restore" || l.source === "YuaExtract").slice(-400)}
              rowHeight={22}
              empty={<div className="empty">{t.emptyLogs}</div>}
              render={(l) => {
                const message = localizeText(l.message, s.locale);
                return (
                  <div className="log-row">
                    <span>{fmtTime(l.ts)}</span>
                    <span className={`lvl-${l.level}`}>{l.level}</span>
                    <span title={message}>{message}</span>
                  </div>
                );
              }}
            />
          </div>
        </div>
      </Frame>
    </>
  );
}

function statusLabel(t: ReturnType<typeof useStore>["t"], st: string) {
  if (st === "queued") return t.queued;
  if (st === "running") return t.running;
  if (st === "done") return t.done;
  if (st === "failed") return t.failed;
  if (st === "cancelled") return t.batchCancelled;
  if (st === "mining") return t.mining;
  return st;
}

function CollectOverlay() {
  const s = useStore();
  const t = s.t;
  const c = s.collect;
  const rate = c.fileTotal ? c.fileHit / c.fileTotal : 0;
  const [tab, setTab] = useState<"file" | "dir">("file");
  const lines = tab === "file" ? c.lines.file : c.lines.dir;
  return (
    <Frame
      id="collect"
      title={t.collectTitle}
      footer={
        <>
          <span className="note">{c.running ? `${t.running} · PID ${c.pid}` : t.idle}</span>
          <div className="row">
            <button className="btn-danger" onClick={() => s.send({ type: "stopGame" })} title={t.stopGame} aria-label={t.stopGame}><Square size={14} /><span>{s.locale === "zh" ? "关闭" : "Stop"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "clearCollectFiles" })} title={t.clearFiles} aria-label={t.clearFiles}><Trash2 size={14} /><span>{s.locale === "zh" ? "清空" : "Clear"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "openCollectDir" })} title={t.openOut} aria-label={t.openOut}><FolderOpen size={14} /><span>{s.locale === "zh" ? "打开" : "Open"}</span></button>
            <button className="btn" onClick={() => s.openOverlay("collect", false)}>{t.back}</button>
          </div>
        </>
      }
    >
      <div className="split-lib collect-grid">
        <div className="sketch">
          <dl className="kv">
            <dt>{t.game}</dt><dd><PathLine path={s.workspace.exe} /></dd>
            <dt>{t.workspace}</dt><dd><PathLine path={s.workspace.workspace} /></dd>
            <dt>{t.pid}</dt><dd className="num">{c.pid || "—"}</dd>
            <dt>{t.uptime}</dt><dd className="num">{fmtDur(c.uptime)}</dd>
            <dt>{t.denom}</dt><dd><PathLine path={s.workspace.extractDir} /></dd>
          </dl>
        </div>
        <div className="sketch collect-stat">
          <p>DirectoryHash <span className="num">{fmtInt(c.dirHit)} / {fmtInt(c.dirTotal)} · {fmtPct(c.dirTotal ? c.dirHit / c.dirTotal : 0, 0)}</span></p>
          <Meter value={c.dirTotal ? c.dirHit / c.dirTotal : 0} />
          <p>FileNameHash <span className="num">{fmtInt(c.fileHit)} / {fmtInt(c.fileTotal)} · {fmtPct(rate, 0)}</span></p>
          <Meter value={rate} />
          <p className="collect-rate">{t.rate}<span className="num">{fmtPct(rate, 1)}</span></p>
        </div>
      </div>
      <div className="row">
        <button className="chip" aria-pressed={tab === "file"} onClick={() => setTab("file")}>FileNameHash {t.liveLog}</button>
        <button className="chip" aria-pressed={tab === "dir"} onClick={() => setTab("dir")}>DirectoryHash {t.liveLog}</button>
      </div>
      <VirtualList
        className="log-list collect-log"
        items={lines}
        rowHeight={22}
        empty={<div className="empty">{t.collectReady}</div>}
        render={(line) => <div className="path" title={line}>{line}</div>}
      />
    </Frame>
  );
}

function BatchOverlay() {
  const s = useStore();
  const t = s.t;
  const [hot, setHot] = useState(false);
  const { error, outputDir, state, stats, tasks } = s.batch;
  const batchBusy = isBatchBusy(s.batch);
  const canCancel = batchBusy && isBatchActive(state);
  const busy = s.interactionBusy;
  const canStart = !busy && tasks.length > 0;
  const batchStatus = {
    idle: t.idle,
    preparing: t.batchPreparing,
    running: t.running,
    cancelling: t.cancelling,
    completed: t.done,
    failed: t.failed,
    cancelled: t.batchCancelled,
    interrupted: t.batchInterrupted,
  }[state];
  return (
    <Frame
      id="batch"
      title={t.batchTitle}
      footer={
        <>
          <span className="note num">{t.statTotal} {fmtInt(stats.total)} · {t.statRunning} {fmtInt(stats.running)} · {t.statDone} {fmtInt(stats.done)} · {t.statFailed} {fmtInt(stats.failed)}</span>
          <div className="row">
            {canCancel ? (
              <button className="btn-danger" disabled={state === "cancelling"} onClick={() => s.send({ type: "stopBatch" })}>{state === "cancelling" ? t.cancelling : t.cancel}</button>
            ) : (
              <button className="btn-primary" disabled={!canStart} onClick={() => s.send({ type: "startBatch", outputDir: s.batchOutputOverride.trim() })}>{t.start}</button>
            )}
            <button className="btn" onClick={() => s.openOverlay("batch", false)}>{t.back}</button>
          </div>
        </>
      }
    >
      <button
        type="button"
        className="sketch drop-stage empty batch-drop"
        data-hot={hot}
        aria-disabled={busy}
        onDragOver={(e) => { e.preventDefault(); e.stopPropagation(); if (!busy) setHot(true); }}
        onDragLeave={(e) => { e.stopPropagation(); setHot(false); }}
        onDrop={(e) => {
          e.preventDefault();
          e.stopPropagation();
          setHot(false);
          s.set({ dropping: false });
          if (busy) return;
          const files = [...e.dataTransfer.files].filter((file) => /\.xp3$/i.test(file.name));
          if (files.length) s.send({ type: "enqueueXp3", names: files.map((file) => file.name), fromDrop: true }, files);
        }}
        onClick={() => { if (!busy) s.send({ type: "enqueueXp3", names: [] }); }}
      >
        <span className="drop-ico" aria-hidden><FileArchive size={18} /></span>
        <strong>{t.dropXp3}</strong>
      </button>
      <div className="field-row">
        <label className="grow">{t.output}<input className="field" value={s.batchOutputOverride} placeholder={s.workspace.extractDir || "Extractor_Output"} disabled={batchBusy} onChange={(e) => s.set({ batchOutputOverride: e.target.value })} /></label>
      </div>
      <p className="note">{t.batchOutputHint}</p>
      <p className="note">{t.batchSingleThread}</p>
      {!s.workspace.exe && <p className="note">{t.batchNeedsTarget}</p>}
      <p className="note" role="status">{batchStatus}{error && ` · ${localizeText(error, s.locale)}`}</p>
      {outputDir && <p className="note">{t.batchOutputUsed} <PathLine path={outputDir} /></p>}
      <div className="pack-list batch-list">
        {tasks.map((task) => (
          <div key={task.id} className="pack-row" data-status={task.status}>
            <span className="pack-ico" aria-hidden><FileArchive size={15} /></span>
            <div>
              <b title={task.file}>{task.file}</b>
              <small title={task.detail}>{[statusLabel(t, task.status), localizeText(task.detail, s.locale), task.size].filter(Boolean).join(" · ")}</small>
              <Meter value={task.progress} good={task.status === "done"} />
            </div>
            <span className="num">{Math.round(task.progress * 100)}%</span>
          </div>
        ))}
        {!tasks.length && <p className="note">{t.noXp3}</p>}
      </div>
    </Frame>
  );
}

function OnlineOverlay() {
  const s = useStore();
  const t = s.t;
  const [endpoint, setEndpoint] = useState(s.remoteBase || s.info?.onlineBase || "");
  const endpointInitRef = useRef(Boolean(s.remoteBase || s.info?.onlineBase));
  const [sel, setSel] = useState<string | null>(null);
  const [sourcesOpen, setSourcesOpen] = useState(false);
  const [draftSources, setDraftSources] = useState<DownloadSource[]>(s.downloadSources);
  const [newName, setNewName] = useState("");
  const [newPrefix, setNewPrefix] = useState("");

  useEffect(() => {
    const initial = s.remoteBase || s.info?.onlineBase || "";
    if (!endpointInitRef.current && initial) {
      endpointInitRef.current = true;
      setEndpoint(initial);
    }
  }, [s.remoteBase, s.info?.onlineBase]);
  useEffect(() => {
    setDraftSources(s.downloadSources);
  }, [s.downloadSources]);
  useEffect(() => {
    if (s.remotes.length === 0) {
      if (sel !== null) setSel(null);
      return;
    }
    if (!sel || !s.remotes.some((r) => r.id === sel)) {
      setSel(s.remotes[0].id);
    }
  }, [s.remotes, sel]);

  const selected = s.remotes.find((r) => r.id === sel);
  const running = (s.job.status === "running" || s.job.status === "cancelling") && s.job.kind.startsWith("online");
  const defaultEndpoint = s.info?.defaultOnlineBase || "";
  const activeChain = s.downloadSources.filter((x) => x.enabled).map((x) => x.name).join(" → ") || "GitHub";

  const moveSource = (idx: number, delta: number) => {
    const nextIdx = idx + delta;
    if (nextIdx < 0 || nextIdx >= draftSources.length) return;
    const copy = [...draftSources];
    const [picked] = copy.splice(idx, 1);
    copy.splice(nextIdx, 0, picked);
    setDraftSources(copy);
  };

  return (
    <Frame
      id="online"
      title={t.onlineTitle}
      footer={
        <>
          <span className="note" title={s.remoteBase || endpoint}>
            {running
              ? localizeText(s.job.text, s.locale)
              : t.liveEndpoint.replace(
                  "{url}",
                  (() => {
                    const ep = s.remoteBase || endpoint;
                    return ep.length > 56 ? `${ep.slice(0, 34)}…${ep.slice(-20)}` : ep;
                  })(),
                )}
          </span>
          <div className="row">
            <button className="btn" disabled={running} onClick={() => s.send({ type: "fetchIndex", endpoint })}>{t.fetchIndex}</button>
            <button className="btn-primary" disabled={!selected || running} onClick={async () => {
              if (!selected) return;
              if (selected.status === "local-richer") {
                const localCount = selected.localEntryCount ?? selected.fileCount;
                const remoteCount = selected.remoteEntryCount ?? selected.remoteFileCount;
                const ok = await s.ask({
                  title: t.overwriteTitle,
                  body: t.overwriteBody.replace("{local}", fmtInt(localCount)).replace("{remote}", fmtInt(remoteCount)),
                  ok: t.overwriteOk,
                  cancel: t.cancel,
                  danger: true,
                });
                if (!ok) return;
                s.send({ type: "downloadRemote", entryId: selected.id, force: true });
              } else {
                s.send({ type: "downloadRemote", entryId: selected.id });
              }
            }}>{t.downloadSel}</button>
            <button className="btn" onClick={() => s.openOverlay("online", false)}>{t.close}</button>
          </div>
        </>
      }
    >
      <div className="endpoint-row">
        <label className="grow">{t.endpoint}<input className="field" value={endpoint} onChange={(e) => setEndpoint(e.target.value)} /></label>
        {defaultEndpoint && endpoint.trim() !== defaultEndpoint && (
          <button
            type="button"
            className="btn compact-btn"
            disabled={running}
            onClick={() => setEndpoint(defaultEndpoint)}
            title={defaultEndpoint}
          >
            <RotateCcw size={13} />{t.restoreDefaultUrl}
          </button>
        )}
      </div>
      <p className="note online-note">{t.onlineNote}</p>

      <div className="source-bar">
        <div className="source-bar-head">
          <span className="note source-summary" title={activeChain}>{t.sourceLabel} <b>{activeChain}</b></span>
          <button type="button" className="btn compact-btn" aria-expanded={sourcesOpen} onClick={() => setSourcesOpen((v) => !v)}>
            <Settings2 size={13} />{sourcesOpen ? t.collapseSources : t.manageSources}
          </button>
        </div>
        {sourcesOpen && (
          <div className="source-editor">
            <div className="source-list">
              {draftSources.map((src, idx) => (
                <div key={`${src.name}-${src.prefix}-${idx}`} className="source-item">
                  <label className="row grow">
                    <input
                      type="checkbox"
                      checked={src.enabled}
                      onChange={(e) => {
                        const copy = [...draftSources];
                        copy[idx] = { ...src, enabled: e.target.checked };
                        setDraftSources(copy);
                      }}
                    />
                    <span className="source-name" title={src.name}>{src.name}</span>
                    <span className="note source-prefix" title={src.prefix || t.sourceDirectTag}>
                      {src.prefix || t.sourceDirectTag}
                    </span>
                  </label>
                  <div className="row source-row-actions">
                    <button type="button" className="btn icon-mini" disabled={idx === 0} onClick={() => moveSource(idx, -1)} aria-label="Up"><ArrowUp size={12} /></button>
                    <button type="button" className="btn icon-mini" disabled={idx === draftSources.length - 1} onClick={() => moveSource(idx, 1)} aria-label="Down"><ArrowDown size={12} /></button>
                    {src.prefix !== "" && draftSources.length > 1 && (
                      <button
                        type="button"
                        className="btn icon-mini"
                        onClick={() => setDraftSources(draftSources.filter((_, j) => j !== idx))}
                        aria-label="Remove"
                      >
                        <Trash2 size={12} />
                      </button>
                    )}
                  </div>
                </div>
              ))}
            </div>
            <div className="source-add">
              <input className="field name" placeholder={t.sourceNamePh} aria-label={t.sourceNamePh} value={newName} onChange={(e) => setNewName(e.target.value)} />
              <input className="field grow" placeholder={t.sourcePrefixPh} aria-label={t.sourcePrefixPh} value={newPrefix} onChange={(e) => setNewPrefix(e.target.value)} />
              <button
                type="button"
                className="btn compact-btn"
                disabled={!newName.trim() || !newPrefix.trim()}
                onClick={() => {
                  const name = newName.trim();
                  const prefix = newPrefix.trim();
                  if (!name || !prefix) return;
                  setDraftSources([...draftSources, { name, prefix, enabled: true }]);
                  setNewName("");
                  setNewPrefix("");
                }}
              >
                <Plus size={13} />{t.sourceAdd}
              </button>
            </div>
            <div className="source-actions">
              <button type="button" className="btn compact-btn" onClick={() => s.send({ type: "resetDownloadSources" })}>
                <RotateCcw size={13} />{t.sourceReset}
              </button>
              <button type="button" className="btn-primary compact-btn" onClick={() => s.send({ type: "saveDownloadSources", sources: draftSources })}>
                {t.sourceSave}
              </button>
            </div>
          </div>
        )}
      </div>

      {s.remoteError && <p className="note online-error" role="alert">{s.remoteError}</p>}
      {running && <div className="online-meter"><Meter value={s.job.progress} /></div>}
      <table className="table">
        <thead><tr><th>{t.publisher}</th><th>{t.title}</th><th>{t.remoteCount}</th><th>{t.st}</th></tr></thead>
        <tbody>
          {s.remotes.map((r) => {
            const count = r.remoteEntryCount ?? (r.remoteDirCount + r.remoteFileCount);
            return (
              <tr key={r.id} onClick={() => setSel(r.id)} data-selected={sel === r.id}>
                <td>{r.publisher}</td>
                <td>
                  <button type="button" className="table-pick" aria-pressed={sel === r.id}>{r.title}</button>
                  {r.version && <small className="ver">v{r.version.replace(/^v/i, "")}</small>}
                </td>
                <td className="num" title={r.remoteDirCount > 0 || r.remoteFileCount > 0 ? `${fmtInt(r.remoteDirCount)} / ${fmtInt(r.remoteFileCount)}` : undefined}>
                  {count > 0 ? `${fmtInt(count)} ${t.entriesUnit}` : "0"}
                </td>
                <td>
                  <span className={`badge ${r.status === "new" ? "hi" : r.status === "update" ? "warn" : r.status === "local-richer" ? "bad" : "good"}`}>
                    {r.status === "new" ? t.remoteNew : r.status === "update" ? t.remoteUpdate : r.status === "local-richer" ? t.remoteRicher : t.remoteSame}
                  </span>
                </td>
              </tr>
            );
          })}
          {!s.remotes.length && <tr><td colSpan={4} className="note">{t.fetchIndexFirst}</td></tr>}
        </tbody>
      </table>
    </Frame>
  );
}

function MetaOverlay() {
  const s = useStore();
  const t = s.t;
  const [meta, setMeta] = useState({
    publisher: s.draftMeta.publisher || s.selectedPublisher || "",
    title: s.draftMeta.title || s.workspace.title || s.selectedTitle || "",
    contributor: s.draftMeta.contributor || "",
    version: s.draftMeta.version || "1.0.0",
    date: s.draftMeta.date || new Date().toISOString().slice(0, 10),
    comment: s.draftMeta.comment || "",
  });
  useEffect(() => {
    setMeta((prev) => ({
      publisher: s.draftMeta.publisher || prev.publisher || s.selectedPublisher || "",
      title: s.draftMeta.title || prev.title || s.workspace.title || s.selectedTitle || "",
      contributor: s.draftMeta.contributor || prev.contributor || "",
      version: s.draftMeta.version || prev.version || "1.0.0",
      date: s.draftMeta.date || prev.date || new Date().toISOString().slice(0, 10),
      comment: s.draftMeta.comment || prev.comment || "",
    }));
  }, [s.draftMeta, s.selectedPublisher, s.selectedTitle, s.workspace.title]);
  return (
    <Frame
      id="meta"
      title={t.metaTitle}
      narrow
      footer={
        <>
          <span />
          <div className="row">
            <button className="btn" onClick={() => s.openOverlay("meta", false)}>{t.cancel}</button>
            <button className="btn-primary" disabled={s.interactionBusy} onClick={() => {
              s.send({ type: "saveMeta", meta });
              s.openOverlay("meta", false);
            }}>{t.ok}</button>
          </div>
        </>
      }
    >
      <div className="form-stack">
        {(["publisher", "title", "contributor", "version", "date"] as const).map((k) => (
          <label key={k}>
            {k === "publisher" ? t.publisher : k === "title" ? t.title : k === "contributor" ? t.contributor : k === "version" ? t.version : t.date}
            <input className="field" value={meta[k]} onChange={(e) => setMeta({ ...meta, [k]: e.target.value })} />
          </label>
        ))}
        <label>{t.comment}<textarea className="field" rows={4} value={meta.comment} onChange={(e) => setMeta({ ...meta, comment: e.target.value })} /></label>
      </div>
    </Frame>
  );
}

function LegacyOverlay() {
  const s = useStore();
  const t = s.t;
  const actions = [
    ["extractor", t.extractor],
    ["dumper", t.dumper],
    ["hashRestore", t.hashRestore],
    ["keyStatic", t.keyStatic],
    ["repack", t.repack],
  ] as const;
  return (
    <Frame id="legacy" title={t.legacyTitle} narrow>
      <p className="note">{t.legacyNote}</p>
      <div className="stack legacy-actions">
        {actions.map(([id, label]) => (
          <button key={id} className="btn btn-wide" onClick={() => s.send({ type: "openLegacy", action: id })}>{label}</button>
        ))}
      </div>
      {s.job.kind === "static-key" && s.job.status === "running" && (
        <div className="legacy-progress"><Meter value={s.job.progress} /></div>
      )}
    </Frame>
  );
}

function NotesOverlay() {
  const s = useStore();
  return (
    <Frame id="notes" title={s.t.notes} narrow>
      <pre className="notes-pre">{s.notes}</pre>
    </Frame>
  );
}

function SettingsOverlay() {
  const s = useStore();
  return (
    <Frame id="settings" title={s.t.settings} narrow>
      <SettingsScreen />
    </Frame>
  );
}

function Palette() {
  const s = useStore();
  const trap = useFocusTrap(true);
  const [q, setQ] = useState("");
  const [i, setI] = useState(0);
  const cmds = useMemo(() => {
    const all = [
      { id: "home", label: s.t.tabs.home, run: () => s.set({ tab: "home", palette: false }) },
      { id: "make", label: s.t.tabs.make, run: () => s.set({ tab: "make", palette: false }) },
      { id: "lib", label: s.t.tabs.library, run: () => s.set({ tab: "library", palette: false }) },
      { id: "about", label: s.t.tabs.about, run: () => s.set({ tab: "about", palette: false }) },
      { id: "settings", label: s.t.settings, run: () => { s.set({ palette: false }); s.openOverlay("settings"); } },
      { id: "browse", label: s.t.browse, run: () => { s.send({ type: "browseExe" }); s.set({ palette: false }); } },
      { id: "s1", label: s.locale === "zh" ? "解包 XP3" : "Extract XP3", run: () => { s.send({ type: "runStep", step: 1 }); s.set({ palette: false }); } },
      { id: "batch", label: s.t.batchShort, run: () => { s.set({ palette: false }); s.openOverlay("batch"); } },
      { id: "s2", label: s.locale === "zh" ? "收集 Hash" : "Collect hashes", run: () => { s.send({ type: "runStep", step: 2 }); s.set({ palette: false }); } },
      { id: "s3", label: s.locale === "zh" ? "还原资源名" : "Restore names", run: () => { s.send({ type: "runStep", step: 3 }); s.set({ palette: false }); } },
      { id: "meta", label: s.t.editInfo, run: () => { s.set({ palette: false }); s.openOverlay("meta"); } },
      { id: "selfcheck", label: s.t.selfCheck, run: () => { s.set({ tab: "library", palette: false }); s.send({ type: "selfCheck" }); } },
      { id: "openws", label: s.t.openWs, run: () => { s.send({ type: "openWorkspace" }); s.set({ palette: false }); } },
      { id: "openrestore", label: s.t.openRestore, run: () => { s.send({ type: "openRestoreDir" }); s.set({ palette: false }); } },
      { id: "online", label: s.t.online, run: () => { s.openOverlay("online"); s.send({ type: "fetchIndex" }); s.set({ palette: false }); } },
      { id: "theme", label: s.theme === "dark" ? s.t.light : s.t.dark, run: () => s.set({ theme: s.theme === "dark" ? "light" : "dark", palette: false }) },
      { id: "lang", label: s.locale === "zh" ? "English" : "中文", run: () => s.set({ locale: s.locale === "zh" ? "en" : "zh", palette: false }) },
      { id: "log", label: s.logOpen ? s.t.hideLog : s.t.showLog, run: () => s.set({ logOpen: !s.logOpen, palette: false }) },
    ];
    // Demo failure injection exists only in a demo/test build with the mock backend
    // attached. The compile-time guard (raw expression) folds to `false` in a
    // production build, so the `failDemo` entry is stripped from the shipped bundle.
    if ((import.meta.env.DEV || import.meta.env.MODE === "demo" || import.meta.env.MODE === "test") && Boolean(window.__YUA_MOCK__)) {
      all.push({ id: "fail", label: s.t.demoFail, run: () => { s.send({ type: "failDemo" }); s.set({ palette: false, tab: "home" }); } });
    }
    const qq = q.trim().toLowerCase();
    return qq ? all.filter((c) => c.label.toLowerCase().includes(qq)) : all;
  }, [q, s]);
  return (
    <div className="scrim heavy" onMouseDown={(e) => { if (e.target === e.currentTarget) s.set({ palette: false }); }}>
      <div ref={trap} className="dialog narrow palette" role="dialog" aria-modal="true" aria-label={s.t.search}>
        <input autoFocus placeholder={s.t.search} value={q} onChange={(e) => { setQ(e.target.value); setI(0); }}
          onKeyDown={(e) => {
            if (e.key === "ArrowDown") { e.preventDefault(); setI((n) => Math.min(cmds.length - 1, n + 1)); }
            if (e.key === "ArrowUp") { e.preventDefault(); setI((n) => Math.max(0, n - 1)); }
            if (e.key === "Enter") cmds[i]?.run();
            if (e.key === "Escape") s.set({ palette: false });
          }} />
        <div className="body-pad">
          {cmds.map((c, idx) => (
            <button key={c.id} className="cmd" data-active={idx === i} onMouseEnter={() => setI(idx)} onClick={c.run}>
              {c.label}
            </button>
          ))}
          {!cmds.length && <div className="empty">{s.t.noMatch}</div>}
        </div>
      </div>
    </div>
  );
}

function ConfirmDialog() {
  const s = useStore();
  const c = s.confirm!;
  const ref = useFocusTrap(true);
  const pick = (ok: boolean) => {
    s.set({ confirm: null });
    c.resolve(ok);
  };
  return (
    <div className="scrim">
      <div ref={ref} className="dialog narrow" role="alertdialog" aria-modal="true" aria-labelledby="confirm-title">
        <header><h3 id="confirm-title">{c.title}</h3></header>
        <div className="body-pad"><p className="note confirm-body">{c.body}</p></div>
        <footer>
          <span />
          <div className="row">
            <button className="btn" onClick={() => pick(false)}>{c.cancel}</button>
            <button className={c.danger ? "btn-danger" : "btn-primary"} onClick={() => pick(true)}>{c.ok}</button>
          </div>
        </footer>
      </div>
    </div>
  );
}

function Toasts() {
  const s = useStore();
  const firstId = s.toasts[0]?.id;
  useEffect(() => {
    if (firstId == null) return;
    const timer = window.setTimeout(() => s.dismissToast(firstId), 3800);
    return () => window.clearTimeout(timer);
  }, [firstId, s.dismissToast]);
  const modalOpen = s.palette || !!s.confirm || Object.values(s.overlays).some(Boolean);
  return (
    <div className={`toasts${modalOpen ? " over-modal" : ""}`} aria-live="polite">
      {s.toasts.map((toast) => (
        <button key={toast.id} className="toast" data-level={toast.level} onClick={() => s.dismissToast(toast.id)}>
          <b>{toast.title}</b>
          {toast.body && <span className="note">{toast.body}</span>}
        </button>
      ))}
    </div>
  );
}

export function LogDrawer() {
  const s = useStore();
  const last = s.logs[s.logs.length - 1];
  const taskOpen = s.overlays.restore || s.overlays.collect || s.overlays.batch;
  const summary = taskOpen ? s.t.logInWindow : last ? localizeText(last.message, s.locale) : s.t.emptyLogs;
  return (
    <div className="log-drawer" style={{ height: s.logOpen ? s.logHeight : 32 }}>
      <button type="button" className="log-h" aria-expanded={s.logOpen} onClick={() => s.set({ logOpen: !s.logOpen })}>
        <span className="row">
          <span className="log-tag">&gt;_ {s.t.logLabel}</span>
          <span className="log-last" title={summary}>{summary}</span>
        </span>
        <span className="log-count">{s.logOpen ? "▾" : "▴"} · {s.logs.length}</span>
      </button>
      {s.logOpen && (
        <VirtualList
          className="log-body"
          items={s.logs}
          rowHeight={20}
          empty={<div className="empty">{s.t.emptyLogs}</div>}
          render={(l) => {
            const message = localizeText(l.message, s.locale);
            return (
              <div className="log-row">
                <span>{fmtTime(l.ts)}</span>
                <span className={`lvl-${l.level}`} title={l.source}>{l.source}</span>
                <span className={`lvl-${l.level}`} title={message}>{message}</span>
              </div>
            );
          }}
        />
      )}
    </div>
  );
}
