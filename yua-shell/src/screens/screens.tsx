import { useEffect, useId, useMemo, useRef, useState } from "react";
import { AnimatePresence, motion } from "motion/react";
import {
  Activity, ArchiveRestore, ArrowUpRight, Check, ChevronRight, Database, FileTerminal,
  FolderOpen, FolderOutput, HelpCircle, Library, LoaderCircle, Lock, MoreHorizontal, RefreshCw, Search,
  Trash2, Upload, Wrench, X, CloudDownload, Pencil, FlaskConical, Download,
} from "lucide-react";
import { fmtInt, fmtPct, midTrunc } from "../lib/format";
import { DEFAULT_ACCENT_HEX, INK_LIGHT, effectiveInk } from "../lib/color";
import { targetInteractionBusy } from "../lib/interaction";
import { localizeText, type Messages } from "../i18n";
import { ChipFilter, Meter, ModeSeg, NeoToggle, PageFrame, PathLine, StatusWord, reduced } from "../ui/widgets";
import { DropArt, Ring } from "../ui/desk";
import { useStore } from "../store";
import type { ExtensionEntry, ExtractMode } from "../types";

const LOGO = "./brand/ameto.png";

function formatExtensionCount(entry: ExtensionEntry, t: Messages) {
  if (entry.dirCount === 0 && entry.fileCount === 0 && (entry.entryCount ?? 0) > 0) {
    return `${fmtInt(entry.entryCount!)} ${t.entriesUnit}`;
  }
  return `${fmtInt(entry.fileCount)} ${t.filesUnit}`;
}

export function nextAction(s: ReturnType<typeof useStore>) {
  const t = s.t;
  const w = s.workspace;
  if (s.job.status === "running" || s.job.status === "cancelling") {
    return { label: s.job.status === "cancelling" ? t.cancelling : t.cancel, run: () => s.send({ type: "cancelJob" }), cancel: true };
  }
  if (!w.exe) return { label: t.pickGame, run: () => s.send({ type: "browseExe" }) };
  if (s.mode === "studio") return { label: t.studioSoon, run: () => s.notify(t.studioSoon), disabled: true };
  if (s.mode === "extension") {
    if (!s.selectedTitle) return { label: t.pickSet, run: () => s.notify(t.pickSet) };
    if (!w.staticReady) return { label: t.startStatic, run: () => s.send({ type: "runStep", step: 1 }) };
    if (!w.extractReady) return { label: t.startXp3, run: () => s.send({ type: "runStep", step: 2 }) };
    if (!w.restoreReady) return { label: t.startRestore, run: () => s.send({ type: "runStep", step: 3 }) };
    return { label: t.startRestore, run: () => s.send({ type: "runStep", step: 3 }) };
  }
  if (!w.extractReady) return { label: t.startXp3, run: () => s.send({ type: "runStep", step: 1 }) };
  if (!w.hashReady) return { label: t.startHash, run: () => s.send({ type: "runStep", step: 2 }) };
  return { label: t.startRestore, run: () => s.send({ type: "runStep", step: 3 }) };
}

function pipeItems(s: ReturnType<typeof useStore>) {
  const w = s.workspace;
  const t = s.t;
  const running = s.job.status === "running" || s.job.status === "cancelling";
  const live = `${t.inProgress} · ${Math.round(s.job.progress * 100)}%`;
  const extractJob = running && (s.job.kind === "extract" || s.job.kind === "precheck");
  const staticJob = running && s.job.kind === "static-table";
  const restoreJob = running && s.job.kind === "restore";
  if (s.mode === "extension") {
    const s1 = w.staticReady ? t.generated : staticJob ? live : t.nextStep;
    const s2 = w.extractReady ? t.generated : !w.staticReady ? t.prereq : extractJob ? live : t.nextStep;
    const s3 = w.restoreRate != null ? fmtPct(w.restoreRate) : restoreJob ? live : t.prereq;
    return [
      { n: 1 as const, label: t.pipeStatic, ready: w.staticReady, hint: s1, stat: w.staticReady ? t.generated : staticJob ? live : t.waiting, p: w.staticReady ? 1 : 0, live: !w.staticReady && staticJob },
      { n: 2 as const, label: t.pipeXp3, ready: w.extractReady, hint: s2, stat: w.extractReady ? midTrunc(w.extractDir, 36) : extractJob ? live : t.waiting, p: w.extractReady ? 1 : 0, live: !w.extractReady && w.staticReady && extractJob },
      { n: 3 as const, label: t.pipeRestore, ready: w.restoreReady, hint: s3, stat: w.restoreRate != null ? `${fmtPct(w.restoreRate)} · ${fmtInt(w.restoredCount)} / ${fmtInt(w.hashedCount)}` : restoreJob ? live : t.waiting, p: w.restoreRate ?? 0, live: w.restoreRate == null && restoreJob },
    ];
  }
  if (s.mode === "studio") {
    return [1, 2, 3].map((n) => ({ n: n as 1 | 2 | 3, label: t.stepStudio.replace("{n}", String(n)), ready: false, hint: t.modeStudioFull, stat: t.prereq, p: 0, live: false }));
  }
  const h1 = w.extractReady ? t.generated : extractJob ? live : t.nextStep;
  const h2 = w.hashReady ? `${fmtInt(w.hashDirEntries)} / ${fmtInt(w.hashFileEntries)}` : !w.extractReady ? t.prereq : t.nextStep;
  const h3 = w.restoreRate != null ? fmtPct(w.restoreRate) : restoreJob ? live : t.prereq;
  return [
    { n: 1 as const, label: t.pipeXp3, ready: w.extractReady, hint: h1, stat: w.extractReady ? midTrunc(w.extractDir, 36) : extractJob ? live : t.waiting, p: w.extractReady ? 1 : 0, live: !w.extractReady && extractJob },
    { n: 2 as const, label: t.pipeHash, ready: w.hashReady, hint: h2, stat: w.hashReady ? `${fmtInt(w.hashDirEntries)} / ${fmtInt(w.hashFileEntries)}` : t.waiting, p: w.hashReady ? 1 : 0, live: false },
    { n: 3 as const, label: t.pipeRestore, ready: w.restoreReady, hint: h3, stat: w.restoreRate != null ? `${fmtPct(w.restoreRate)} · ${fmtInt(w.restoredCount)} / ${fmtInt(w.hashedCount)}` : restoreJob ? live : t.waiting, p: w.restoreRate ?? 0, live: w.restoreRate == null && restoreJob },
  ];
}

function nextIndex(s: ReturnType<typeof useStore>) {
  const items = pipeItems(s);
  const i = items.findIndex((x) => !x.ready);
  return i < 0 ? items.length - 1 : i;
}

export function HomeScreen() {
  const s = useStore();
  const w = s.workspace;
  const t = s.t;
  const next = nextAction(s);
  const items = pipeItems(s);
  const ni = nextIndex(s);
  const [open, setOpen] = useState<number>(ni + 1);
  const [help, setHelp] = useState(false);
  const helpRef = useRef<HTMLDivElement>(null);
  const [q, setQ] = useState("");
  useEffect(() => {
    setOpen(ni + 1);
  }, [ni]);
  useEffect(() => {
    if (!help) return;
    const onDocDown = (e: MouseEvent) => {
      if (helpRef.current && !helpRef.current.contains(e.target as Node)) setHelp(false);
    };
    document.addEventListener("mousedown", onDocDown);
    return () => document.removeEventListener("mousedown", onDocDown);
  }, [help]);
  const pubs = useMemo(() => {
    const map = new Map<string, number>();
    for (const e of s.library) map.set(e.publisher, (map.get(e.publisher) || 0) + 1);
    return [...map.entries()].map(([id, count]) => ({ id, label: id, count }));
  }, [s.library]);
  const titles = s.library.filter((e) => {
    const pubOk = !s.selectedPublisher || e.publisher === s.selectedPublisher;
    const qq = q.trim().toLowerCase();
    const textOk = !qq || e.title.toLowerCase().includes(qq) || e.publisher.toLowerCase().includes(qq);
    return pubOk && textOk;
  });
  const setMode = (mode: ExtractMode) => { s.set({ mode }); s.send({ type: "setMode", mode }); };
  const helpText = s.mode === "extension"
    ? t.helpExt
    : s.mode === "studio"
      ? t.studioSoon
      : t.helpClassic;
  const interactionBusy = targetInteractionBusy({
    jobStatus: s.job.status,
    restoreTasks: s.restoreTasks,
  });
  const jobLive = s.job.status === "running" || s.job.status === "cancelling";

  return (
    <>
      <div className="col-main">
        <div
          className={`sketch drop-stage${w.exe ? "" : " empty"}`}
          data-hot={s.dropping}
          onClick={() => { if (!w.exe && !interactionBusy) s.send({ type: "browseExe" }); }}
          onDragOver={(e) => { e.preventDefault(); if (!interactionBusy) s.set({ dropping: true }); }}
          onDragLeave={() => s.set({ dropping: false })}
          onDrop={(e) => {
            e.preventDefault();
            s.set({ dropping: false });
            if (interactionBusy) return;
            const file = [...e.dataTransfer.files][0];
            const path = (file as File & { path?: string })?.path || file?.name;
            if (path) s.send({ type: "setTarget", path: path.toLowerCase().endsWith(".exe") ? path : `${path}` });
          }}
          role="button"
          tabIndex={interactionBusy ? -1 : 0}
          aria-disabled={interactionBusy}
          aria-label={w.exe ? t.target : t.dropStrong}
          onKeyDown={(e) => { if (!interactionBusy && !w.exe && (e.key === "Enter" || e.key === " ")) { e.preventDefault(); s.send({ type: "browseExe" }); } }}
        >
          {!w.exe ? (
            <>
              <div className="drop-ico"><Upload size={24} /></div>
              <h2>{t.dropStrong}</h2>
              <p>{t.dropSub}</p>
            </>
          ) : (
            <>
              <div className="card-actions">
                <button className="icon-btn" aria-label={t.browse} title={t.browse} disabled={interactionBusy} onClick={(e) => { e.stopPropagation(); s.send({ type: "browseExe" }); }}><FolderOpen size={15} /></button>
                <button className="icon-btn" aria-label={t.clearGame} title={t.clearGame} disabled={interactionBusy} onClick={(e) => { e.stopPropagation(); s.send({ type: "setTarget", path: "" }); }}><X size={15} /></button>
              </div>
              <div className="file-row">
                <div className="file-ico"><FileTerminal size={20} /></div>
                <div className="grow">
                  <div className="file-title">
                    <h2 title={w.exe}>{w.exe.split(/[/\\]/).pop()}</h2>
                    <span className="badge good">{t.loaded}</span>
                  </div>
                  <PathLine path={w.exe} max={64} />
                </div>
              </div>
              <ModeSeg value={s.mode} onChange={setMode} />
            </>
          )}
        </div>

        {w.exe && s.mode === "extension" && (
          <div className="sketch picker">
            <div className="picker-h">
              <b><Library size={15} /> {t.pickSet}</b>
              <label className="search">
                <Search size={14} />
                <input value={q} onChange={(e) => setQ(e.target.value)} placeholder={t.searchSet} />
              </label>
            </div>
            <ChipFilter
              items={pubs}
              selected={s.selectedPublisher}
              onSelect={(id) => {
                const first = s.library.find((e) => e.publisher === id);
                s.set({ selectedPublisher: id, selectedTitle: first?.title ?? null });
                s.send({ type: "selectExtension", publisher: id, title: first?.title ?? null });
              }}
            />
            <ul className="title-list">
              <AnimatePresence initial={false}>
                {titles.map((e) => (
                  <motion.li key={e.id} initial={reduced() ? false : { opacity: 0, y: 6 }} animate={{ opacity: 1, y: 0 }} exit={{ opacity: 0 }} transition={{ duration: 0.16 }}>
                    <button
                      className="title-item"
                      aria-selected={e.title === s.selectedTitle && e.publisher === s.selectedPublisher}
                      onClick={() => {
                        s.set({ selectedPublisher: e.publisher, selectedTitle: e.title });
                        s.send({ type: "selectExtension", publisher: e.publisher, title: e.title });
                      }}
                    >
                      <span>
                        <b>{e.title}</b>
                        <small>{e.publisher}</small>
                      </span>
                      <span className="num">{formatExtensionCount(e, t)}</span>
                    </button>
                  </motion.li>
                ))}
              </AnimatePresence>
              {!titles.length && <li className="empty">{t.emptySel}</li>}
            </ul>
          </div>
        )}

        {w.exe && (
          <div className="sketch facts">
            <h3>{t.workspace}</h3>
            <dl className="kv">
              <dt>{t.title}</dt><dd>{w.title || w.exe.split(/[/\\]/).pop()?.replace(/\.exe$/i, "")}</dd>
              <dt>{t.publisher}</dt><dd>{w.publisher || s.selectedPublisher || t.unselected}</dd>
              <dt>{t.attribution}</dt>
              <dd>
                <span className={`badge ${w.attribution === "passed" ? "good" : w.attribution === "forced" ? "warn" : w.attribution === "rejected" ? "bad" : ""}`}>
                  {w.attribution === "passed" ? t.attrPass : w.attribution === "forced" ? t.attrForced : w.attribution === "rejected" ? t.attrReject : t.attrNone}
                </span>
              </dd>
              <dt>{t.workspace}</dt><dd><PathLine path={w.workspace} max={60} /></dd>
            </dl>
            <div className="stamps">
              {[
                { icon: <FolderOutput size={15} />, name: "Extractor", path: w.extractDir, act: () => s.send({ type: "openWorkspace" }) },
                { icon: <Database size={15} />, name: s.mode === "extension" ? "Static" : "Hash", path: s.mode === "extension" ? w.staticHashDir : w.hashDir, act: () => s.send({ type: s.mode === "extension" ? "openWorkspace" : "openCollectDir" }) },
                { icon: <ArchiveRestore size={15} />, name: "Restored", path: w.restoreDir, act: () => s.send({ type: "openRestoreDir" }) },
              ].map((d) => (
                <div
                  key={d.name}
                  className="stamp"
                  role="button"
                  tabIndex={0}
                  onClick={d.act}
                  onKeyDown={(e) => { if (e.key === "Enter" || e.key === " ") { e.preventDefault(); d.act(); } }}
                >
                  <i aria-hidden>{d.icon}</i>
                  <span>
                    <em>{d.name}</em>
                    <PathLine path={d.path} max={56} />
                  </span>
                  <span className="stamp-go" aria-hidden><ArrowUpRight size={14} /></span>
                </div>
              ))}
            </div>
          </div>
        )}
      </div>

      <aside className="col-side">
        <div className="sketch next-card" data-st={s.job.status} ref={helpRef}>
          <div className="stripe" aria-hidden />
          <div className="next-top">
            <span className="next-kicker">{jobLive ? t.current : t.nextStep}</span>
            <StatusWord status={s.job.status} />
          </div>
          <button className={`btn-primary${next.cancel ? " is-cancel" : ""}`} disabled={next.disabled} aria-busy={jobLive} onClick={next.run}>
            <span>{next.label}</span>
            {!next.cancel && <ChevronRight size={18} />}
          </button>
          {s.job.status === "error" && (
            <p className="next-error">{localizeText(s.job.error || s.job.text, s.locale)}</p>
          )}
          <div className="next-ring-wrap">
            {(() => {
              const running = jobLive;
              if (running && (s.job.kind === "extract" || s.job.kind === "precheck")) {
                return <Ring value={s.job.progress} label={s.locale === "zh" ? "解包进度" : "Extract"} sub={`${Math.round(s.job.progress * 100)}%`} />;
              }
              if (running && s.job.kind === "static-table") {
                return <Ring value={s.job.progress} label={s.locale === "zh" ? "静态表" : "Static table"} sub={`${Math.round(s.job.progress * 100)}%`} />;
              }
              if (running && s.job.kind === "restore") {
                return <Ring value={s.job.progress} label={t.result} sub={`${Math.round(s.job.progress * 100)}%`} />;
              }
              if (w.restoreRate != null) {
                return <Ring value={w.restoreRate} label={t.result} sub={`${fmtInt(w.restoredCount)} / ${fmtInt(w.hashedCount)}`} />;
              }
              if (running) {
                return <Ring value={s.job.progress} label={localizeText(s.job.text, s.locale) || t.current} sub={`${Math.round(s.job.progress * 100)}%`} />;
              }
              return <Ring value={0} label={s.locale === "zh" ? "还原尚未开始" : "Restore not started"} sub={t.notStarted} muted />;
            })()}
          </div>
          <div className="next-foot">
            <button className="ghost help" onClick={() => setHelp((v) => !v)} aria-expanded={help}>
              <HelpCircle size={14} /> {t.flowHelp}
            </button>
            <button className="ghost" onClick={() => s.send({ type: "checkStatus" })} title={t.check} aria-label={t.check}>
              <Activity size={14} /><span>{t.check}</span>
            </button>
          </div>
          {help && <div className="help-pop">{helpText}</div>}
        </div>
        <div className="sketch spine">
          <h3>{t.pipeline}</h3>
          <div className="stat-stack">
            {items.map((it, i) => {
              const expanded = open === it.n;
              const state = it.ready ? "ready" : i === ni ? "next" : "idle";
              return (
                <div key={it.n}>
                  <button className="stat-row" data-state={state} onClick={() => setOpen(expanded ? 0 : it.n)} aria-expanded={expanded}>
                    <span className="idx">{it.ready ? <Check size={13} strokeWidth={3} /> : it.n}</span>
                    <span>
                      <b title={it.label}>{it.label}</b>
                      <small>{it.hint}</small>
                      {expanded && it.stat !== it.hint && <small className="stat-extra" title={it.stat}>{it.stat}</small>}
                    </span>
                    <span className="spark" aria-hidden>
                      {it.live ? <LoaderCircle size={14} className="spin" /> : state === "idle" ? <Lock size={13} /> : null}
                    </span>
                  </button>
                </div>
              );
            })}
          </div>
        </div>
        <div className="side-dock">
          <button className="btn dock-btn" onClick={() => s.send({ type: "openWorkspace" })} title={t.openWs} aria-label={t.openWs}>
            <FolderOpen size={14} /><span>{t.workspace}</span>
          </button>
          <button className="btn dock-btn" onClick={async () => {
            const ok = await s.ask({ title: t.clean, body: t.cleanBody, ok: t.clean, cancel: t.cancel, danger: true });
            if (ok) s.send({ type: "cleanDirs" });
          }} title={t.clean} aria-label={t.clean}>
            <Trash2 size={14} /><span>{t.clean}</span>
          </button>
          <button className="btn dock-btn" onClick={() => s.openOverlay("legacy")} title={t.legacyTitle} aria-label={t.legacyTitle}>
            <Wrench size={14} /><span>{t.legacyShort}</span>
          </button>
        </div>
      </aside>
    </>
  );
}

export function MakeScreen() {
  const s = useStore();
  const t = s.t;
  const busy = s.job.status === "running" && (s.job.kind === "generate-set" || s.job.kind === "dry-run");
  return (
    <PageFrame>
      <div className="split-lib">
        <div className="sketch make-main">
          <p className="note">{t.makeLead}</p>
          <button className="btn-primary btn-wide" disabled={busy} onClick={() => s.send({ type: "generateSet" })}>
            <span>{busy && s.job.kind === "generate-set" ? localizeText(s.job.text, s.locale) : t.generate}</span>
            <ChevronRight size={18} />
          </button>
          {busy && <Meter value={s.job.progress} />}
          <div className="grid-2 make-tools">
            <button className="btn" onClick={() => s.openOverlay("meta")} title={t.editInfo} aria-label={t.editInfo}><Pencil size={14} /><span>{s.locale === "zh" ? "信息" : "Meta"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "dryRunSet" })} title={t.testSet} aria-label={t.testSet}><FlaskConical size={14} /><span>{s.locale === "zh" ? "测试" : "Test"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "installSet" })} title={t.install} aria-label={t.install}><Download size={14} /><span>{s.locale === "zh" ? "安装" : "Install"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "openDraftDir" })} title={t.openDraft} aria-label={t.openDraft}><FolderOpen size={14} /><span>{s.locale === "zh" ? "草稿" : "Draft"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "openLibraryRoot" })} title={t.openLib} aria-label={t.openLib}><Library size={14} /><span>{s.locale === "zh" ? "打开库" : "Library"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "pickSourceDir" })} title={t.pickSource} aria-label={t.pickSource}><FolderOutput size={14} /><span>{s.locale === "zh" ? "来源" : "Source"}</span></button>
            <button className="btn" onClick={() => s.send({ type: "pickTestDir" })} title={t.pickTest} aria-label={t.pickTest}><FolderOutput size={14} /><span>{s.locale === "zh" ? "测试目录" : "Test dir"}</span></button>
          </div>
        </div>
        <div className="sketch detail">
          <div className="detail-sec">
            <h2 className="card-h">{t.recent}</h2>
            <p className="note">{["generate-set", "dry-run"].includes(s.job.kind) || /扩展集|干跑|安装|生成|Generate|Dry|Install/i.test(s.lastAction || "") ? (localizeText(s.lastAction, s.locale) || t.notStarted) : t.notStarted}</p>
          </div>
          <div className="detail-sec">
            <h2 className="card-h">{t.testResult}</h2>
            <p className="note">{localizeText(s.dryRunNote, s.locale) || t.noDry}</p>
          </div>
          <div className="detail-sec">
            <dl className="kv">
              <dt>{t.sourceDir}</dt>
              <dd className="kv-clear">
                <PathLine path={s.sourceOverride || s.workspace.restoreDir} fallback={`${t.default}`} />
                {s.sourceOverride && (
                  <button type="button" className="icon-btn" title={t.clearGame} aria-label={t.clearGame} onClick={() => s.send({ type: "pickSourceDir", clear: true })}>
                    <X size={12} />
                  </button>
                )}
              </dd>
              <dt>{t.testDir}</dt>
              <dd className="kv-clear">
                <PathLine path={s.testOverride} fallback={t.follow} />
                {s.testOverride && (
                  <button type="button" className="icon-btn" title={t.clearGame} aria-label={t.clearGame} onClick={() => s.send({ type: "pickTestDir", clear: true })}>
                    <X size={12} />
                  </button>
                )}
              </dd>
              <dt>{t.archivePath}</dt><dd><PathLine path={s.workspace.workspace ? `${s.workspace.workspace}\\ExtensionDraft\\rules.int` : null} /></dd>
            </dl>
          </div>
        </div>
      </div>
    </PageFrame>
  );
}

export function LibraryScreen() {
  const s = useStore();
  const t = s.t;
  const [q, setQ] = useState("");
  const [more, setMore] = useState(false);
  const moreRef = useRef<HTMLDivElement>(null);
  const checkRef = useRef<HTMLHeadingElement>(null);
  const asked = useRef(false);
  useEffect(() => {
    if (!more) return;
    const onDocDown = (e: MouseEvent) => {
      if (moreRef.current && !moreRef.current.contains(e.target as Node)) setMore(false);
    };
    document.addEventListener("mousedown", onDocDown);
    return () => document.removeEventListener("mousedown", onDocDown);
  }, [more]);
  useEffect(() => {
    if (s.selfCheck.length > 0) {
      checkRef.current?.scrollIntoView({ behavior: "smooth", block: "nearest" });
    }
  }, [s.selfCheck]);
  useEffect(() => {
    if (asked.current) return;
    asked.current = true;
    // 原生宿主里切页签只读本地状态：索引必须由「检查更新」显式触发，
    // 不在后台自动发网络请求；只有 demo/mock 构建才会自动拉一份演示索引。
    if (Boolean(window.__YUA_MOCK__) && !s.remotes.length) s.send({ type: "fetchIndex" });
  }, [s]);
  const updates = s.remotes.filter((r) => r.status === "update" || r.status === "new").length;
  const pubs = useMemo(() => {
    const map = new Map<string, number>();
    for (const e of s.library) map.set(e.publisher, (map.get(e.publisher) || 0) + 1);
    return [...map.entries()].map(([id, count]) => ({ id, label: id, count }));
  }, [s.library]);
  const titles = s.library.filter((e) => {
    const pubOk = !s.selectedPublisher || e.publisher === s.selectedPublisher;
    const qq = q.trim().toLowerCase();
    return pubOk && (!qq || e.title.toLowerCase().includes(qq) || e.publisher.toLowerCase().includes(qq));
  });
  const current = s.library.find((e) => e.publisher === s.selectedPublisher && e.title === s.selectedTitle);
  return (
    <PageFrame className="page-lib">
      <div className="toolbar">
        <label className="search grow">
          <Search size={14} />
          <input value={q} onChange={(e) => setQ(e.target.value)} placeholder={t.searchSet} />
        </label>
        <button className="btn" onClick={() => s.send({ type: "refreshLibrary" })} aria-label={t.refresh} title={t.refresh}><RefreshCw size={14} /><span>{t.refresh}</span></button>
        <button className="btn" onClick={() => s.send({ type: "openLibraryRoot" })} aria-label={t.openLibRoot} title={t.openLibRoot}><FolderOpen size={14} /><span>{t.openLibRoot}</span></button>
        <button className={`btn${updates ? "" : " ghost"}`} onClick={() => { s.openOverlay("online"); s.send({ type: "fetchIndex" }); }} aria-label={t.updates} title={t.updates}>
          <CloudDownload size={14} /><span>{t.updates}</span>{updates > 0 && <span className="badge hi">{updates}</span>}
        </button>
        <div className="more-wrap" ref={moreRef}>
          <button className="btn" aria-haspopup="menu" aria-expanded={more} aria-label={s.locale === "zh" ? "更多" : "More"} onClick={() => setMore((v) => !v)}>
            <MoreHorizontal size={16} />
          </button>
          {more && (
            <div className="more-menu" role="menu">
              <button role="menuitem" onClick={() => { setMore(false); s.send({ type: "openSelectedSet" }); }}>{t.openSelected}</button>
              <button role="menuitem" onClick={() => { setMore(false); s.send({ type: "selfCheck" }); }}>{t.selfCheck}</button>
              <button role="menuitem" onClick={() => { setMore(false); s.send({ type: "readNotes" }); }}>{t.notes}</button>
            </div>
          )}
        </div>
      </div>
      <ChipFilter
        items={pubs}
        selected={s.selectedPublisher}
        onSelect={(id) => {
          const first = s.library.find((e) => e.publisher === id);
          s.set({ selectedPublisher: id, selectedTitle: first?.title ?? null });
          s.send({ type: "selectExtension", publisher: id, title: first?.title ?? null });
        }}
      />
      <div className="split-lib lib-split">
        <div className="sketch lib-list">
          {!s.library.length && (
            <div className="empty">
              <DropArt />
              <p>{t.emptyLib}</p>
            </div>
          )}
          <ul className="title-list">
            {titles.map((e) => {
              const remote = s.remotes.find((r) => r.publisher === e.publisher && r.title === e.title);
              return (
                <li key={e.id}>
                  <button
                    className="title-item"
                    aria-selected={e.title === s.selectedTitle && e.publisher === s.selectedPublisher}
                    onClick={() => {
                      s.set({ selectedPublisher: e.publisher, selectedTitle: e.title });
                      s.send({ type: "selectExtension", publisher: e.publisher, title: e.title });
                    }}
                  >
                    <span>
                      <b>{e.title} {remote?.status === "update" && <span className="badge warn">{t.remoteUpdate}</span>}</b>
                      <small>{e.publisher}</small>
                    </span>
                    <span className="num">{formatExtensionCount(e, t)}</span>
                  </button>
                </li>
              );
            })}
          </ul>
        </div>
        <div className="sketch detail">
          <div className="detail-sec">
            <h2 className="card-h">{t.libDetail}</h2>
            {!current && <p className="note">{s.library.length ? t.emptySel : t.emptyLibHint}</p>}
            {current && (
              <dl className="kv">
                <dt>{t.publisher}</dt><dd>{current.publisher}</dd>
                <dt>{t.title}</dt><dd>{current.title}</dd>
                <dt>{t.labelEntries}</dt>
                <dd className="num">
                  {current.dirCount === 0 && current.fileCount === 0 && (current.entryCount ?? 0) > 0
                    ? `${fmtInt(current.entryCount!)} ${t.entriesUnit}`
                    : `${t.labelDir} ${fmtInt(current.dirCount)} / ${t.labelFile} ${fmtInt(current.fileCount)} / ${t.labelExceptions} ${current.exceptions}`}
                </dd>
                <dt>{t.labelArchiveSha}</dt><dd className="path" title={current.archiveSha}>{current.archiveSha}</dd>
                <dt>{t.labelTargetExe}</dt><dd className="path" title={current.targetSha}>{current.targetSha}</dd>
                <dt>{t.labelSaltSha}</dt><dd className="path" title={current.saltSha}>{current.saltSha}</dd>
                <dt>{t.labelGeneratedInstalled}</dt><dd>{current.generatedAt} · {current.installedAt}</dd>
                <dt>{t.labelSource}</dt><dd>{localizeText(current.source, s.locale)}</dd>
                <dt>{t.labelPath}</dt><dd><PathLine path={current.path} /></dd>
              </dl>
            )}
            <p className="note">{t.cannotVerify}</p>
          </div>
          <div className="detail-sec">
            <h2 ref={checkRef} className="card-h">{t.selfCheck}</h2>
            {!s.selfCheck.length && <p className="note">{t.selfCheckNever}</p>}
            {s.selfCheck.map((it) => (
              <div key={it.id} className="check-row">
                <span className={`badge ${it.ok ? "good" : "bad"}`}>{it.ok ? t.pass : t.fail}</span>
                <div>
                  <b>{localizeText(it.title, s.locale)}</b>
                  <div className="note">{localizeText(it.detail, s.locale)}</div>
                </div>
              </div>
            ))}
          </div>
        </div>
      </div>
    </PageFrame>
  );
}

export function AboutScreen() {
  const s = useStore();
  const t = s.t;
  const f = s.info?.fingerprint;
  const mods = [
    ["CxdecExtractor.dll", t.mod1],
    ["CxdecExtractorUI.dll", t.mod2],
    ["CxdecStringDumper.dll", t.mod3],
    ["CxdecHashRestore.dll", t.mod4],
    ["CxdecKeyStatic.dll", t.mod5],
    ["CxdecRepacker.dll", t.mod6],
  ];
  return (
    <PageFrame>
      <section className="sketch about-hero">
        <img src={LOGO} alt="" width={44} height={44} />
        <div>
          <h2>{t.product}{s.info?.version && <span className="badge">v{s.info.version.replace(/^v/i, "")}</span>}</h2>
          <p className="note">{t.aboutLead}</p>
        </div>
      </section>
      <div className="split-lib about-split">
        <section className="sketch card-pad">
          <h2 className="card-h">{t.modules}</h2>
          <div className="about-mods">
            {mods.map(([n, d]) => (
              <div className="mod" key={n}><b className="mono" title={n}>{n}</b><span className="note">{d}</span></div>
            ))}
          </div>
        </section>
        <section className="sketch card-pad">
          <h2 className="card-h">{t.dirPolicy}</h2>
          <dl className="kv">
            <dt>{t.labelToolDir}</dt><dd><PathLine path={s.info?.loaderDir} /></dd>
            <dt>{t.labelLogDir}</dt><dd><PathLine path={s.info?.logDir} /></dd>
            <dt>{t.labelModuleDir}</dt><dd><PathLine path={s.info?.moduleDir} /></dd>
            <dt>{t.labelLibRoot}</dt><dd><PathLine path={s.info?.libraryRoot} /></dd>
          </dl>
          <h2 className="card-h">{t.fingerprint}</h2>
          <dl className="kv">
            <dt>{t.labelProgramFile}</dt><dd>{f?.fileName}</dd>
            <dt>{t.labelFileSize}</dt><dd className="num">{f ? `${fmtInt(f.size)} ${t.bytesUnit}` : "—"}</dd>
            <dt>{t.labelModified}</dt><dd>{f?.modified}</dd>
            <dt>SHA-256</dt><dd className="path" title={f?.sha256}>{f ? `${f.sha256.slice(0, 16)}…` : "—"}</dd>
          </dl>
        </section>
      </div>
      <section className="sketch card-pad stack">
        <h2 className="card-h">{t.disclaimer}</h2>
        <p className="note">{t.disclaimerBody}</p>
      </section>
    </PageFrame>
  );
}

export function SettingsScreen() {
  const s = useStore();
  const zh = s.locale === "zh";
  const accentId = useId();
  const inkId = useId();
  const ink = effectiveInk(s.theme, s.ink);
  // Ink is "auto" (follows the theme) until the user picks a colour of their own.
  const customInk = ink !== effectiveInk(s.theme, INK_LIGHT);
  const customAccent = s.accent.trim().toLowerCase() !== DEFAULT_ACCENT_HEX;
  const resetLabel = zh ? "恢复默认" : "Reset";
  return (
    <div className="settings">
      <p className="note">{s.t.settingsLead}</p>
      <h3 className="set-h">{s.t.theme}</h3>
      <div className="set-card">
        <NeoToggle checked={s.theme === "dark"} onChange={(on) => s.set({ theme: on ? "dark" : "light" })} label={s.t.darkMode} />
        <div className="set-row">
          <label htmlFor={accentId}>{zh ? "强调色" : "Accent"}</label>
          <span className="row">
            {customAccent && <button type="button" className="ghost" onClick={() => s.set({ accent: DEFAULT_ACCENT_HEX })}>{resetLabel}</button>}
            <input id={accentId} type="color" value={s.accent} onChange={(e) => s.set({ accent: e.target.value })} />
          </span>
        </div>
        <div className="set-row">
          <label htmlFor={inkId}>{zh ? "正文颜色" : "Text"}</label>
          <span className="row">
            {customInk && <button type="button" className="ghost" onClick={() => s.set({ ink: INK_LIGHT })}>{resetLabel}</button>}
            <input id={inkId} type="color" value={ink} onChange={(e) => s.set({ ink: e.target.value })} />
          </span>
        </div>
      </div>
      <h3 className="set-h">{s.t.lang}</h3>
      <div className="set-card">
        <div className="set-row chips-row">
          <button className="chip" aria-pressed={s.locale === "zh"} onClick={() => s.set({ locale: "zh" })}>中文</button>
          <button className="chip" aria-pressed={s.locale === "en"} onClick={() => s.set({ locale: "en" })}>English</button>
        </div>
      </div>
    </div>
  );
}

export function HomeControls() {
  return null;
}
