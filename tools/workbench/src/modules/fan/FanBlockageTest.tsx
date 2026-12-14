import { useEffect, useMemo, useRef, useState } from "react";
import {
  Play,
  Square,
  Download,
  FolderOpen,
  Copy,
  Check,
  Wind,
  Volume2,
  VolumeX,
  RotateCcw,
  SkipForward,
  Hand,
  Eye,
  CircleCheck,
} from "lucide-react";
import {
  api,
  batch,
  canControl,
  getWorkbenchState,
  log,
  shallowEqual,
  subscribeSnapshot,
  useWorkbenchSelector,
} from "../../core/store";
import {
  cmd,
  faultLabel,
  isActiveSessionState,
  u16,
  type Snapshot,
} from "../../projects/nebulizer";
import {
  FAN_LEVELS,
  POSTURE_META,
  analyzeFanBlockage,
  computeCellStats,
  fanBlockageCsv,
  parseFanBlockageCsv,
  type FanBlockageReport,
  type FanLevel,
  type FanPosture,
  type FanSamplePoint,
} from "../../projects/nebulizer/fanBlockage";
import {
  Alert,
  Badge,
  Field,
  NumberInput,
  Panel,
  errorMessage,
} from "../../components/ui";
import { Trends } from "../trends/Trends";

type RunStage =
  | "idle"
  | "wait_open"
  | "run_open"
  | "wait_eyecup"
  | "run_eyecup"
  | "wait_blocked"
  | "run_blocked"
  | "done"
  | "aborted";

function stagePosture(stage: RunStage): FanPosture | null {
  if (stage === "wait_open" || stage === "run_open") return "open";
  if (stage === "wait_eyecup" || stage === "run_eyecup") return "eyecup";
  if (stage === "wait_blocked" || stage === "run_blocked") return "blocked";
  return null;
}

function isWaitingStage(stage: RunStage): boolean {
  return (
    stage === "wait_open" ||
    stage === "wait_eyecup" ||
    stage === "wait_blocked"
  );
}

function isSweepingStage(stage: RunStage): boolean {
  return (
    stage === "run_open" || stage === "run_eyecup" || stage === "run_blocked"
  );
}

function isActiveStage(stage: RunStage): boolean {
  return isWaitingStage(stage) || isSweepingStage(stage);
}

function playCue(kind: "prompt" | "done" | "warn") {
  try {
    const AudioCtx =
      window.AudioContext ||
      (window as unknown as { webkitAudioContext?: typeof AudioContext })
        .webkitAudioContext;
    if (!AudioCtx) return;
    const ctx = new AudioCtx();
    const notes =
      kind === "done"
        ? [523.25, 659.25, 783.99]
        : kind === "warn"
          ? [330, 261.63]
          : [659.25, 880];
    notes.forEach((freq, idx) => {
      const osc = ctx.createOscillator();
      const gain = ctx.createGain();
      osc.type = "sine";
      osc.frequency.value = freq;
      const t0 = ctx.currentTime + idx * 0.14;
      gain.gain.setValueAtTime(0.0001, t0);
      gain.gain.exponentialRampToValueAtTime(0.11, t0 + 0.02);
      gain.gain.exponentialRampToValueAtTime(0.0001, t0 + 0.13);
      osc.connect(gain);
      gain.connect(ctx.destination);
      osc.start(t0);
      osc.stop(t0 + 0.14);
    });
    setTimeout(() => {
      ctx.close().catch(() => {});
    }, 800);
  } catch {
    // Ignore audio errors if system audio is muted/unavailable.
  }
}

interface RunnerState {
  stage: RunStage;
  includeEyecup: boolean;
  settleSec: number;
  sampleSec: number;
  soundEnabled: boolean;
  levelIndex: number;
  stepStartMs: number;
  lastSnapSeq: number;
  busy: boolean;
  points: FanSamplePoint[];
}

export function FanBlockageTest({ visible = true }: { visible?: boolean }) {
  const s = useWorkbenchSelector(
    (state) => ({
      connected: state.connected,
      fresh: state.fresh,
      commandBusy: state.commandBusy,
      runtime: state.snapshot?.runtime ?? null,
      maintenanceActive: !!state.snapshot?.maintenance.active,
    }),
    shallowEqual,
  );

  const [includeEyecup, setIncludeEyecup] = useState(true);
  const [settleSec, setSettleSec] = useState(4);
  const [sampleSec, setSampleSec] = useState(5);
  const [soundEnabled, setSoundEnabled] = useState(true);

  const [stage, setStage] = useState<RunStage>("idle");
  const [levelIndex, setLevelIndex] = useState(0);
  const [stepElapsedSec, setStepElapsedSec] = useState(0);
  const [capturedCount, setCapturedCount] = useState(0);
  const [liveMeans, setLiveMeans] = useState<
    Partial<Record<`${FanPosture}:${FanLevel}`, number>>
  >({});
  const [statusNote, setStatusNote] = useState("");
  const [error, setError] = useState("");
  const [report, setReport] = useState<FanBlockageReport | null>(null);
  const [copied, setCopied] = useState(false);

  const runnerRef = useRef<RunnerState>({
    stage: "idle",
    includeEyecup: true,
    settleSec: 4,
    sampleSec: 5,
    soundEnabled: true,
    levelIndex: 0,
    stepStartMs: 0,
    lastSnapSeq: -1,
    busy: false,
    points: [],
  });

  useEffect(() => {
    runnerRef.current.soundEnabled = soundEnabled;
  }, [soundEnabled]);

  function refreshLiveStats(points: FanSamplePoint[]) {
    const next: Partial<Record<`${FanPosture}:${FanLevel}`, number>> = {};
    for (const posture of ["open", "eyecup", "blocked"] as const) {
      for (const spec of FAN_LEVELS) {
        const vals = points
          .filter(
            (p) =>
              p.posture === posture &&
              p.level === spec.level &&
              p.phase === "sample",
          )
          .map((p) => p.rpm);
        const st = computeCellStats(vals);
        if (st) next[`${posture}:${spec.level}`] = st.meanRpm;
      }
    }
    setLiveMeans(next);
  }

  async function safeStop(reason: string, isComplete: boolean) {
    const r = runnerRef.current;
    const prevStage = r.stage;
    r.stage = isComplete ? "done" : "aborted";
    r.busy = false;
    setStage(r.stage);
    setStatusNote(reason);

    if (isComplete) {
      const rep = analyzeFanBlockage(r.points);
      setReport(rep);
      if (r.soundEnabled) playCue("done");
      log(`堵口转速标定完成：${rep.headline}`);
    } else {
      if (r.points.length > 0) {
        setReport(analyzeFanBlockage(r.points));
      }
      if (prevStage !== "idle" && r.soundEnabled) playCue("warn");
      log(`堵口转速标定中止：${reason}`, "error");
    }

    const cur = getWorkbenchState();
    if (cur.connected) {
      try {
        await batch([
          cmd(0x2d, [0]),
          cmd(0x2e, [0]),
          cmd(0x2f, u16(0)),
          cmd(0x2c),
        ]);
      } catch {
        // Best-effort safe shutdown even if disconnect caused abort.
      }
    }
  }

  async function sendMaintenanceFan(level: number) {
    const cur = getWorkbenchState();
    const active = !!cur.snapshot?.maintenance.active;
    const cmds = active
      ? [cmd(0x2f, u16(0)), cmd(0x2e, [0]), cmd(0x2d, [level])]
      : [cmd(0x2b), cmd(0x2f, u16(0)), cmd(0x2e, [0]), cmd(0x2d, [level])];
    await batch(cmds);
  }

  async function startGuidedFlow() {
    setError("");
    const cur = getWorkbenchState();
    const snap = cur.snapshot;
    if (!cur.connected || !cur.fresh || !snap) {
      setError("请先连接主控板并确认实时数据在线");
      return;
    }
    if (snap.runtime.fault !== 0) {
      setError(
        `设备当前存在故障（${faultLabel(snap.runtime.fault)}），请先清除故障后再测`,
      );
      return;
    }
    if (snap.runtime.cover === 0) {
      setError("设备处于开盖状态，请盖好后再开始标定");
      return;
    }
    if (isActiveSessionState(snap.runtime.state)) {
      setError("设备正在执行治疗，请先停止治疗再进入堵口转速标定");
      return;
    }

    const r = runnerRef.current;
    r.includeEyecup = includeEyecup;
    r.settleSec = Math.max(2, Math.min(10, settleSec));
    r.sampleSec = Math.max(3, Math.min(15, sampleSec));
    r.soundEnabled = soundEnabled;
    r.points = [];
    r.levelIndex = 0;
    r.lastSnapSeq = snap.sequence;
    r.busy = true;

    setReport(null);
    setLiveMeans({});
    setCapturedCount(0);
    setLevelIndex(0);
    setStepElapsedSec(0);
    setStatusNote("正在进入维护安全模式（加热 0% · 雾化关闭 · 风机 0%）…");

    try {
      await sendMaintenanceFan(0);
      r.stage = "wait_open";
      r.busy = false;
      setStage("wait_open");
      setStatusNote(
        "已进入安全维护模式。请先【完全放开】出雾口，准备好后点击下方绿色按钮开始采样。",
      );
      log("启动自动堵口转速标定引导流程");
    } catch (e) {
      r.stage = "idle";
      r.busy = false;
      setStage("idle");
      setError(errorMessage(e));
    }
  }

  async function confirmCurrentPosture() {
    const r = runnerRef.current;
    if (r.busy || !isWaitingStage(r.stage)) return;
    const posture = stagePosture(r.stage);
    if (!posture) return;

    setError("");
    r.busy = true;
    // Drop any previous points for this posture in case of redo
    r.points = r.points.filter((p) => p.posture !== posture);
    refreshLiveStats(r.points);
    setCapturedCount(r.points.length);

    const runStage: RunStage =
      posture === "open"
        ? "run_open"
        : posture === "eyecup"
          ? "run_eyecup"
          : "run_blocked";
    try {
      await sendMaintenanceFan(FAN_LEVELS[0].level);
      r.stage = runStage;
      r.levelIndex = 0;
      r.stepStartMs = Date.now();
      r.lastSnapSeq = getWorkbenchState().snapshot?.sequence ?? -1;
      r.busy = false;
      setStage(runStage);
      setLevelIndex(0);
      setStepElapsedSec(0);
      setStatusNote(
        `正在自动采集【${POSTURE_META[posture].label}】· ${FAN_LEVELS[0].label}…`,
      );
      log(`堵口标定开始采样：${POSTURE_META[posture].label}`);
    } catch (e) {
      r.busy = false;
      setError(errorMessage(e));
    }
  }

  function skipEyecup() {
    const r = runnerRef.current;
    if (r.busy || r.stage !== "wait_eyecup") return;
    r.includeEyecup = false;
    r.stage = "wait_blocked";
    setStage("wait_blocked");
    setStatusNote("已跳过贴眼姿态。请【完全堵死】出雾口后点击下方按钮开始采样。");
    log("堵口标定跳过贴眼姿态，进入堵死步骤");
  }

  function redoPreviousPosture() {
    const r = runnerRef.current;
    if (r.busy || !isWaitingStage(r.stage)) return;
    const prev: RunStage | null =
      r.stage === "wait_eyecup"
        ? "wait_open"
        : r.stage === "wait_blocked"
          ? r.includeEyecup
            ? "wait_eyecup"
            : "wait_open"
          : null;
    if (!prev) return;
    const prevPosture = stagePosture(prev)!;
    r.points = r.points.filter((p) => p.posture !== prevPosture);
    refreshLiveStats(r.points);
    setCapturedCount(r.points.length);
    r.stage = prev;
    setStage(prev);
    setStatusNote(`已清除【${POSTURE_META[prevPosture].label}】数据，请重新就位后开始采样。`);
  }

  // Synchronous snapshot + 200ms background-proof state machine
  useEffect(() => {
    async function stepMachine(incomingSnap?: Snapshot) {
      const r = runnerRef.current;
      if (!isActiveStage(r.stage)) return;

      const cur = getWorkbenchState();
      const snap = incomingSnap ?? cur.snapshot;

      // Safety checks during both wait & run stages
      if (!cur.connected || !cur.fresh || !snap) {
        if (!r.busy) {
          void safeStop("设备连接断开或数据超时，测试已自动安全中止", false);
        }
        return;
      }
      if (snap.runtime.fault !== 0) {
        if (!r.busy) {
          void safeStop(
            `检测到设备故障（${faultLabel(snap.runtime.fault)}），已安全停止`,
            false,
          );
        }
        return;
      }
      if (snap.runtime.cover === 0) {
        if (!r.busy) {
          void safeStop("检测到开盖保护触发，已安全停止", false);
        }
        return;
      }

      if (!isSweepingStage(r.stage)) return;

      const posture = stagePosture(r.stage)!;
      const spec = FAN_LEVELS[r.levelIndex];
      const elapsedSec = (Date.now() - r.stepStartMs) / 1000;
      const totalStepSec = r.settleSec + r.sampleSec;
      const phase: "settle" | "sample" =
        elapsedSec < r.settleSec ? "settle" : "sample";

      setStepElapsedSec(Math.min(elapsedSec, totalStepSec));

      // Record each new snapshot
      if (snap.sequence !== r.lastSnapSeq) {
        r.lastSnapSeq = snap.sequence;
        r.points.push({
          time: snap.uptime_ms / 1000,
          posture,
          level: spec.level,
          fanPct: snap.runtime.fan_output,
          rpm: snap.runtime.fan_rpm ?? 0,
          outletC: snap.runtime.temperatures[0] / 10,
          kettleC: snap.runtime.temperatures[3] / 10,
          phase,
        });
        setCapturedCount(r.points.length);
        if (phase === "sample" && r.points.length % 4 === 0) {
          refreshLiveStats(r.points);
        }
      }

      if (elapsedSec < totalStepSec || r.busy || cur.commandBusy) return;

      // Step finished: finalize stats for current level
      refreshLiveStats(r.points);

      // Advance to next level or next posture
      if (r.levelIndex < FAN_LEVELS.length - 1) {
        const nextIdx = r.levelIndex + 1;
        const nextSpec = FAN_LEVELS[nextIdx];
        r.busy = true;
        try {
          await sendMaintenanceFan(nextSpec.level);
          if (!isSweepingStage(r.stage)) return;
          r.levelIndex = nextIdx;
          r.stepStartMs = Date.now();
          r.busy = false;
          setLevelIndex(nextIdx);
          setStepElapsedSec(0);
          setStatusNote(
            `正在自动采集【${POSTURE_META[posture].label}】· ${nextSpec.label}…`,
          );
        } catch (e) {
          r.busy = false;
          void safeStop(`切换风机档位失败：${errorMessage(e)}`, false);
        }
        return;
      }

      // Finished all 3 levels for this posture!
      r.busy = true;
      if (posture === "blocked") {
        await safeStop(
          "全部姿态与三档风速采集完成！已自动退出维护模式并停转风机。",
          true,
        );
        return;
      }

      // Stop fan while prompting user for next posture
      const nextStage: RunStage =
        posture === "open"
          ? r.includeEyecup
            ? "wait_eyecup"
            : "wait_blocked"
          : "wait_blocked";
      const nextPosture = stagePosture(nextStage)!;
      try {
        await sendMaintenanceFan(0);
        if (!isSweepingStage(r.stage)) return;
        r.stage = nextStage;
        r.levelIndex = 0;
        r.busy = false;
        setStage(nextStage);
        setLevelIndex(0);
        setStepElapsedSec(0);
        setStatusNote(
          `【${POSTURE_META[posture].label}】采集完成，风机已暂停。${POSTURE_META[nextPosture].actionTitle}，就位后点击下方按钮。`,
        );
        if (r.soundEnabled) playCue("prompt");
        log(
          `堵口标定完成【${POSTURE_META[posture].label}】，等待用户切换至【${POSTURE_META[nextPosture].label}】`,
        );
      } catch (e) {
        r.busy = false;
        void safeStop(`暂停风机失败：${errorMessage(e)}`, false);
      }
    }

    const unsub = subscribeSnapshot((snap) => {
      void stepMachine(snap);
    });
    const timer = setInterval(() => {
      void stepMachine();
    }, 200);
    return () => {
      unsub();
      clearInterval(timer);
    };
  }, []);

  // Safe cleanup if component ever unmounts while active
  useEffect(() => {
    return () => {
      if (isActiveStage(runnerRef.current.stage)) {
        runnerRef.current.stage = "aborted";
        if (getWorkbenchState().connected) {
          batch([
            cmd(0x2d, [0]),
            cmd(0x2e, [0]),
            cmd(0x2f, u16(0)),
            cmd(0x2c),
          ]).catch(() => {});
        }
      }
    };
  }, []);

  async function exportCsv() {
    setError("");
    try {
      const pts = runnerRef.current.points;
      if (!pts.length) throw Error("尚未采集堵口测试数据");
      const saved = await api.saveFile(
        "nebulizer_fan_blockage.csv",
        "\uFEFF" + fanBlockageCsv(pts),
      );
      if (saved) log("已导出堵口转速标定 CSV：" + saved);
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  async function importCsv(file: File) {
    setError("");
    try {
      const pts = parseFanBlockageCsv(await file.text());
      runnerRef.current.points = pts;
      setCapturedCount(pts.length);
      refreshLiveStats(pts);
      const rep = analyzeFanBlockage(pts);
      setReport(rep);
      setStage("done");
      setStatusNote(`已从离线 CSV「${file.name}」（${pts.length} 点）重新生成分析报告。`);
      log(`导入堵口测试 CSV：${file.name}（${pts.length} 点）`);
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  async function copySnippet() {
    if (!report) return;
    try {
      await navigator.clipboard.writeText(report.firmwareSnippet);
      setCopied(true);
      setTimeout(() => setCopied(false), 1800);
    } catch {
      setError("复制失败，请手动选中代码框复制");
    }
  }

  const active = isActiveStage(stage);
  const waiting = isWaitingStage(stage);
  const sweeping = isSweepingStage(stage);
  const currentPosture = stagePosture(stage);
  const readyToStart = canControl(s) && !active;

  const postureOrder: FanPosture[] = useMemo(
    () =>
      (active ? runnerRef.current.includeEyecup : includeEyecup)
        ? ["open", "eyecup", "blocked"]
        : ["open", "blocked"],
    [active, includeEyecup, stage],
  );

  const perLevelTotalSec =
    (active ? runnerRef.current.settleSec : settleSec) +
    (active ? runnerRef.current.sampleSec : sampleSec);
  const perPostureTotalSec = perLevelTotalSec * FAN_LEVELS.length;
  const currentPostureElapsedSec = sweeping
    ? levelIndex * perLevelTotalSec + stepElapsedSec
    : 0;
  const currentPostureRemainingSec = Math.max(
    0,
    Math.ceil(perPostureTotalSec - currentPostureElapsedSec),
  );
  const currentPosturePct = sweeping
    ? Math.min(100, (currentPostureElapsedSec / perPostureTotalSec) * 100)
    : 0;
  const inSamplePhase =
    sweeping &&
    stepElapsedSec >= (active ? runnerRef.current.settleSec : settleSec);

  const liveRpm = s.runtime?.fan_rpm ?? 0;
  const liveFanPct = s.runtime?.fan_output ?? 0;

  function postureStepState(p: FanPosture): "done" | "active" | "pending" {
    if (stage === "done") return "done";
    const hasAllLevels = FAN_LEVELS.every(
      (lv) => liveMeans[`${p}:${lv.level}`] !== undefined,
    );
    if (currentPosture === p) return "active";
    if (hasAllLevels) return "done";
    return "pending";
  }

  const stepIndexDisplay = currentPosture
    ? postureOrder.indexOf(currentPosture) + 1
    : 0;

  return (
    <div className="page-stack">
      <Alert>
        本向导全程在<strong>维护安全模式</strong>下运行（加热强制 0%、雾化关闭、常温无烫伤风险），自动依次扫过风机
        低(30%) / 中(35%) / 高(40%) 三档并记录 PA4 实测转速。
        每次切换姿态时风机自动停转，上位机用高亮提示和声音通知你<strong>放开 / 贴眼 / 堵死</strong>，测试结束自动给出固件判堵方案与阈值。
      </Alert>

      <Panel
        title="自动堵口转速标定向导"
        description="上位机自动切档与采样，按屏幕提示操作出雾口即可，单姿态约 27 秒"
        actions={
          <div className="control-row" style={{ gap: 8 }}>
            <button
              className="ghost-icon-btn"
              title={soundEnabled ? "已开启切换提示音" : "已静音"}
              onClick={() => setSoundEnabled((v) => !v)}
            >
              {soundEnabled ? <Volume2 size={15} /> : <VolumeX size={15} />}
              {soundEnabled ? "提示音开" : "已静音"}
            </button>
            <Badge
              tone={
                sweeping
                  ? "amber"
                  : waiting
                    ? "green"
                    : stage === "done"
                      ? "green"
                      : stage === "aborted"
                        ? "red"
                        : "neutral"
              }
            >
              {sweeping
                ? "自动扫档采集中"
                : waiting
                  ? "等待您调整出雾口"
                  : stage === "done"
                    ? "标定完成"
                    : stage === "aborted"
                      ? "已中止"
                      : "就绪"}
            </Badge>
          </div>
        }
      >
        <div className="control-row">
          <button
            className="primary"
            disabled={!readyToStart}
            onClick={() => void startGuidedFlow()}
          >
            <Play size={16} />
            {stage === "done" || stage === "aborted"
              ? "重新开始堵口标定"
              : "开始自动堵口标定"}
          </button>
          <button
            disabled={!active}
            onClick={() => void safeStop("用户手动紧急停止", false)}
          >
            <Square size={15} />
            紧急停止并退出维护
          </button>
          <i className="divider" />
          <label className="file-button">
            <FolderOpen size={15} />
            导入历史 CSV
            <input
              type="file"
              accept=".csv"
              disabled={active}
              onChange={(e) => {
                const file = e.target.files?.[0];
                e.target.value = "";
                if (file) void importCsv(file);
              }}
            />
          </label>
          <button
            disabled={active || capturedCount === 0}
            onClick={() => void exportCsv()}
          >
            <Download size={15} />
            导出堵口测试 CSV
          </button>
        </div>

        {/* 3-step posture stepper */}
        <div className="fan-stepper">
          {postureOrder.map((p, i) => {
            const st = postureStepState(p);
            const Icon =
              p === "open" ? Wind : p === "eyecup" ? Eye : Hand;
            return (
              <div
                key={p}
                className={`fan-step-pill ${st} posture-${p}`}
              >
                <span className="fan-step-num">
                  {st === "done" ? <CircleCheck size={16} /> : i + 1}
                </span>
                <div>
                  <strong>{POSTURE_META[p].label}</strong>
                  <small>
                    {st === "done"
                      ? FAN_LEVELS.map(
                          (lv) =>
                            `${liveMeans[`${p}:${lv.level}`] ?? "—"}`,
                        ).join(" / ") + " RPM"
                      : st === "active"
                        ? sweeping
                          ? `采集中 · 剩 ${currentPostureRemainingSec}s`
                          : "等待确认就位"
                        : "待采集"}
                  </small>
                </div>
                <Icon size={18} className="fan-step-icon" />
              </div>
            );
          })}
        </div>

        {/* Huge high-contrast guided action banner */}
        {currentPosture && (
          <div
            className={`fan-guide-banner posture-${currentPosture} ${
              sweeping ? "sweeping" : "waiting"
            }`}
          >
            <div className="fan-guide-main">
              <div className="fan-guide-kicker">
                步骤 {stepIndexDisplay} / {postureOrder.length} ·{" "}
                {POSTURE_META[currentPosture].label}
                {waiting ? " · 风机已停转，请安心操作" : " · 切勿松动"}
              </div>
              <h3>
                {waiting
                  ? POSTURE_META[currentPosture].actionTitle
                  : `正在采集【${POSTURE_META[currentPosture].shortLabel}】— ${
                      currentPosture === "blocked"
                        ? "请继续堵死不要松手！"
                        : currentPosture === "eyecup"
                          ? "请保持贴眼姿态不动！"
                          : "请保持完全放开！"
                    }`}
              </h3>
              <p>
                {waiting
                  ? POSTURE_META[currentPosture].waitInstruction
                  : POSTURE_META[currentPosture].holdInstruction}
              </p>

              {waiting && (
                <div className="fan-guide-actions">
                  <button
                    className={`fan-confirm-btn posture-${currentPosture}`}
                    disabled={s.commandBusy}
                    onClick={() => void confirmCurrentPosture()}
                  >
                    <Play size={17} />
                    {POSTURE_META[currentPosture].confirmLabel}（自动扫 3 档 · 约{" "}
                    {perPostureTotalSec} 秒）
                  </button>
                  {stage === "wait_eyecup" && (
                    <button
                      disabled={s.commandBusy}
                      onClick={skipEyecup}
                    >
                      <SkipForward size={15} />
                      跳过贴眼，直接测堵死
                    </button>
                  )}
                  {(stage === "wait_eyecup" || stage === "wait_blocked") && (
                    <button
                      disabled={s.commandBusy}
                      onClick={redoPreviousPosture}
                    >
                      <RotateCcw size={15} />
                      重测上一步
                    </button>
                  )}
                </div>
              )}

              {sweeping && (
                <div className="fan-sweep-progress">
                  <div className="fan-sweep-head">
                    <span>
                      当前档位：<strong>{FAN_LEVELS[levelIndex].label}</strong> ·{" "}
                      {inSamplePhase
                        ? "正在稳定记录转速…"
                        : "等待风机加速稳定…"}
                    </span>
                    <span>
                      本姿态剩余 <strong>{currentPostureRemainingSec} s</strong>
                    </span>
                  </div>
                  <div className="progress-track">
                    <div style={{ width: `${currentPosturePct}%` }} />
                  </div>
                  <div className="fan-level-chips">
                    {FAN_LEVELS.map((lv, idx) => {
                      const val = liveMeans[`${currentPosture}:${lv.level}`];
                      const done = idx < levelIndex;
                      const now = idx === levelIndex;
                      return (
                        <span
                          key={lv.level}
                          className={`fan-level-chip ${
                            done ? "done" : now ? "now" : ""
                          }`}
                        >
                          {lv.label}：
                          {done && val !== undefined
                            ? `${val} RPM ✓`
                            : now
                              ? inSamplePhase
                                ? `${liveRpm} RPM 采样中`
                                : "稳定中..."
                              : "待测"}
                        </span>
                      );
                    })}
                  </div>
                </div>
              )}
            </div>

            <div className="fan-live-telemetry">
              <span>PA4 实时转速</span>
              <strong className="fan-live-rpm">
                {s.runtime ? liveRpm : "—"}
                <small>RPM</small>
              </strong>
              <div className="fan-live-sub">
                <span>风机 PWM：{s.runtime ? `${liveFanPct}%` : "—"}</span>
                <span>
                  出口 PB11：
                  {s.runtime
                    ? `${(s.runtime.temperatures[0] / 10).toFixed(1)}°C`
                    : "—"}
                </span>
              </div>
            </div>
          </div>
        )}

        {/* Settings drawer */}
        <details className="collapsible-card" style={{ marginTop: 14 }}>
          <summary>
            <span>测试流程参数</span>
            <small>
              {includeEyecup ? "3 姿态完整（放开→贴眼→堵死）" : "2 姿态快速（放开→堵死）"}{" "}
              · 每档稳定 {settleSec}s + 采样 {sampleSec}s（单姿态 {perPostureTotalSec}s）
            </small>
          </summary>
          <div className="form-grid autotune-form">
            <Field label="标定模式">
              <select
                disabled={active}
                value={includeEyecup ? "3" : "2"}
                onChange={(e) => setIncludeEyecup(e.target.value === "3")}
              >
                <option value="3">
                  3 姿态完整（放开 → 贴眼 → 堵死 · 推荐）
                </option>
                <option value="2">2 姿态快速对比（放开 → 堵死）</option>
              </select>
            </Field>
            <Field label="切档稳定等待 / s" hint="等待风机加速平稳后再计入统计">
              <NumberInput
                disabled={active}
                value={settleSec}
                min={2}
                max={10}
                step={1}
                onChange={(v) => setSettleSec(Math.round(v))}
              />
            </Field>
            <Field label="每档有效采样 / s" hint="剔除首尾 10% 异常值取均值">
              <NumberInput
                disabled={active}
                value={sampleSec}
                min={3}
                max={15}
                step={1}
                onChange={(v) => setSampleSec(Math.round(v))}
              />
            </Field>
          </div>
        </details>

        {error && (
          <div className="error-text" style={{ marginTop: 10 }}>
            {error}
          </div>
        )}
        {statusNote && (
          <p className="panel-note" style={{ marginTop: 10 }}>
            {statusNote}
          </p>
        )}
      </Panel>

      {/* Analysis & Verdict Panel */}
      {report && (
        <Panel
          title="堵口转速实测分析与判堵结论"
          description={report.headline}
          actions={
            <Badge
              tone={
                report.hasZeroRpmAnomaly
                  ? "red"
                  : report.canUseRpmOnly
                    ? "green"
                    : "amber"
              }
            >
              {report.hasZeroRpmAnomaly
                ? "测速异常"
                : report.canUseRpmOnly
                  ? "转速可独立判堵"
                  : "建议温差主判 + 转速防停转"}
            </Badge>
          }
        >
          <div
            className={`fan-verdict-box ${
              report.hasZeroRpmAnomaly
                ? "tone-red"
                : report.canUseRpmOnly
                  ? "tone-green"
                  : "tone-amber"
            }`}
          >
            <strong>{report.headline}</strong>
            <p>{report.recommendation}</p>
          </div>

          <div className="autotune-table-wrap" style={{ marginTop: 14 }}>
            <table className="autotune-table">
              <thead>
                <tr>
                  <th>风机档位</th>
                  <th>放开空吹 (RPM)</th>
                  <th>贴眼半挡 (RPM)</th>
                  <th>堵死积水 (RPM)</th>
                  <th>堵死 vs 空吹</th>
                  <th>堵死 vs 贴眼</th>
                  <th>建议固件阈值</th>
                  <th>判定</th>
                </tr>
              </thead>
              <tbody>
                {report.levels.map((lv) => (
                  <tr key={lv.level}>
                    <td>
                      <strong>{lv.label}</strong>
                    </td>
                    <td>
                      {lv.open
                        ? `${lv.open.meanRpm} (${lv.open.minRpm}~${lv.open.maxRpm})`
                        : "—"}
                    </td>
                    <td>
                      {lv.eyecup
                        ? `${lv.eyecup.meanRpm} (${lv.eyecup.minRpm}~${lv.eyecup.maxRpm})`
                        : "未测"}
                    </td>
                    <td>
                      {lv.blocked ? (
                        <strong>
                          {lv.blocked.meanRpm} ({lv.blocked.minRpm}~
                          {lv.blocked.maxRpm})
                        </strong>
                      ) : (
                        "—"
                      )}
                    </td>
                    <td>
                      {lv.deltaBlockedVsOpenPct !== null
                        ? `${lv.deltaBlockedVsOpenPct > 0 ? "+" : ""}${lv.deltaBlockedVsOpenPct.toFixed(1)}%`
                        : "—"}
                    </td>
                    <td>
                      {lv.deltaBlockedVsEyecupPct !== null
                        ? `${lv.deltaBlockedVsEyecupPct > 0 ? "+" : ""}${lv.deltaBlockedVsEyecupPct.toFixed(1)}%`
                        : "—"}
                    </td>
                    <td>
                      {lv.thresholdRpm !== null
                        ? `${lv.direction === "up" ? ">" : "<"} ${lv.thresholdRpm} RPM`
                        : "不建议单靠转速"}
                    </td>
                    <td>
                      <Badge tone={lv.separated ? "green" : "neutral"}>
                        {lv.verdict}
                      </Badge>
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>

          {report.warnings.length > 0 && (
            <ul className="fan-warnings">
              {report.warnings.map((w, i) => (
                <li key={i}>{w}</li>
              ))}
            </ul>
          )}

          <div style={{ marginTop: 14 }}>
            <div className="fan-snippet-head">
              <strong>可直接写入主控固件的标定宏</strong>
              <button onClick={() => void copySnippet()}>
                {copied ? <Check size={14} /> : <Copy size={14} />}
                {copied ? "已复制" : "复制代码"}
              </button>
            </div>
            <pre className="code-block autotune-code">
              {report.firmwareSnippet}
            </pre>
          </div>
        </Panel>
      )}

      {visible && <Trends compact />}
    </div>
  );
}
