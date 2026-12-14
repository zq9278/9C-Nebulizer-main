import { useEffect, useMemo, useRef, useState } from "react";
import {
  Play,
  Square,
  FolderOpen,
  Download,
  Copy,
  Check,
  Sparkles,
  Activity,
  SlidersHorizontal,
} from "lucide-react";
import { parseSamplesCsv, samplesCsv, SampleBuffer } from "@workbench/core";
import {
  api,
  batch,
  canControl,
  getWorkbenchState,
  log,
  samples,
  shallowEqual,
  subscribeSnapshot,
  useWorkbenchSelector,
} from "../../core/store";
import {
  channels,
  cmd,
  faultLabel,
  u16,
  type Snapshot,
} from "../../projects/nebulizer";
import {
  computeCascadePid,
  formatAppConfigSnippet,
  identifyThermalSystem,
  isStageSettled,
  samplesToAutoTunePoints,
  type AutoTunePoint,
  type IdentificationResult,
  type TuningStyle,
} from "../../projects/nebulizer/autotune";
import {
  Alert,
  Badge,
  Field,
  NumberInput,
  Panel,
  errorMessage,
} from "../../components/ui";
import { useParameters } from "../parameters/model";
import { Trends } from "../trends/Trends";

type RunStage =
  | "idle"
  | "prepare"
  | "pot_heat"
  | "pot_cool"
  | "load_preheat"
  | "load_low"
  | "load_mid"
  | "load_high"
  | "load_m1a1"
  | "load_m1a3"
  | "load_m3a1"
  | "load_m3a3"
  | "done"
  | "aborted";

interface LoadStepDef {
  stage:
    | "load_low"
    | "load_mid"
    | "load_high"
    | "load_m1a1"
    | "load_m1a3"
    | "load_m3a1"
    | "load_m3a3";
  label: string;
  mist: number;
  air: number;
}

const STAGE_LABELS: Record<RunStage, string> = {
  idle: "待辨识",
  prepare: "初始化与安全检查",
  pot_heat: "1/3 干锅阶跃升温（维护模式）",
  pot_cool: "2/3 干锅自然冷却",
  load_preheat: "3/3 热雾预热等待进入控温",
  load_low: "3/3 气道稳态采样 · 低雾/低风",
  load_mid: "3/3 气道稳态采样 · 中雾/中风",
  load_high: "3/3 气道稳态采样 · 高雾/高风",
  load_m3a1: "3/3 四角标定 (1/4) · 高雾/低风",
  load_m3a3: "3/3 四角标定 (2/4) · 高雾/高风",
  load_m1a1: "3/3 四角标定 (3/4) · 低雾/低风",
  load_m1a3: "3/3 四角标定 (4/4) · 低雾/高风",
  done: "辨识完成",
  aborted: "已中止",
};

const STYLE_OPTIONS: Array<{
  id: TuningStyle;
  label: string;
  desc: string;
}> = [
  {
    id: "fast_no_overshoot",
    label: "极速无超调（推荐）",
    desc: "内环快跟 + 临界阻尼上升沿刹车，最快到温且基本无超调",
  },
  {
    id: "balanced",
    label: "均衡稳态",
    desc: "标准 SIMC 响应，兼顾提速与抗干扰裕量",
  },
  {
    id: "conservative",
    label: "极致平缓",
    desc: "温和升温，适合对温度波动极敏感的药液",
  },
];

function snapshotToPoint(
  snap: Snapshot,
  stage: RunStage,
  mistLevel?: number,
  airLevel?: number,
): AutoTunePoint {
  const r = snap.runtime;
  return {
    time: snap.uptime_ms / 1000,
    outlet: r.temperatures[0] / 10,
    kettle: r.temperatures[3] / 10,
    potBottom: r.temperatures[1] / 10,
    protection: r.temperatures[2] / 10,
    potTarget: (r.pot_target ?? 0) / 10,
    target: r.heat_target / 10,
    heat: r.heat_output / 10,
    fan: r.fan_output,
    fanRpm: r.fan_rpm ?? 0,
    heatI: r.heat_integral / 10000,
    mistLevel: mistLevel ?? snap.config.mist_level,
    airLevel: airLevel ?? snap.config.air_level,
    stage,
  };
}

export function AutoTune({ visible = true }: { visible?: boolean }) {
  const s = useWorkbenchSelector(
    (state) => ({
      connected: state.connected,
      fresh: state.fresh,
      commandBusy: state.commandBusy,
      control: !!state.snapshot?.control,
      runtime: state.snapshot?.runtime ?? null,
      pids: state.snapshot?.pids ?? null,
    }),
    shallowEqual,
  );
  const paramModel = useParameters();

  // Test configuration (conservative pot step prevents heater thermal-coasting overshoot)
  const [stepPowerPct, setStepPowerPct] = useState(20);
  const [potTargetC, setPotTargetC] = useState(65);
  const [coolSec, setCoolSec] = useState(45);
  const [targetC, setTargetC] = useState(42);
  const [dwellSec, setDwellSec] = useState(210);
  const [levelPreset, setLevelPreset] = useState<"corners4" | "full3" | "quick2">("corners4");
  const [skipPotStep, setSkipPotStep] = useState(false);

  // Runner state
  const [stage, setStage] = useState<RunStage>("idle");
  const [elapsedSec, setElapsedSec] = useState(0);
  const [stageElapsedSec, setStageElapsedSec] = useState(0);
  const [capturedCount, setCapturedCount] = useState(0);
  const [statusNote, setStatusNote] = useState(
    "连接设备后即可一键自动辨识，也可直接分析当前曲线或导入历史 CSV。",
  );
  const [error, setError] = useState("");
  const [copied, setCopied] = useState(false);

  // Identification & tuning result
  const [idResult, setIdResult] = useState<IdentificationResult | null>(null);
  const [style, setStyle] = useState<TuningStyle>("fast_no_overshoot");

  const running =
    stage !== "idle" && stage !== "done" && stage !== "aborted";
  const controlled = canControl(s);
  const readyToStart = s.connected && s.fresh && !s.commandBusy && !running;

  const runnerRef = useRef({
    stage: "idle" as RunStage,
    runStartMs: 0,
    stageStartMs: 0,
    lastSeq: -1,
    potStartC: 25,
    loadSteps: [] as LoadStepDef[],
    loadIdx: 0,
    inFlight: false,
    points: [] as AutoTunePoint[],
  });

  const pidResult = useMemo(
    () => (idResult ? computeCascadePid(idResult, style) : null),
    [idResult, style],
  );

  const appConfigSnippet = useMemo(
    () =>
      idResult && pidResult ? formatAppConfigSnippet(idResult, pidResult) : "",
    [idResult, pidResult],
  );

  async function safeStopDevice(reason: string, isError = false) {
    const r = runnerRef.current;
    r.stage = "aborted";
    setStage("aborted");
    setStatusNote(reason);
    if (isError) setError(reason);
    log(`热控自动整定中止：${reason}`, isError ? "error" : "info");
    try {
      const cur = getWorkbenchState();
      if (cur.connected && cur.snapshot?.control) {
        const cmds = [];
        if (cur.snapshot.maintenance.active) {
          cmds.push(cmd(0x2f, u16(0)), cmd(0x2c));
        }
        cmds.push(cmd(0x15, [0]), cmd(0x23));
        await batch(cmds);
      }
    } catch {
      // Best-effort safety stop; firmware heartbeat & 95C/58C limits backstop it.
    }
  }

  async function startAutoTune() {
    setError("");
    let cur = getWorkbenchState();
    let snap = cur.snapshot;
    if (!cur.connected || !cur.fresh || !snap) {
      setError("请先在顶部连接设备");
      return;
    }
    if (!snap.control) {
      try {
        await batch([cmd(0xe0)]);
        cur = getWorkbenchState();
        snap = cur.snapshot;
      } catch (e) {
        setError(`自动获取控制权失败：${errorMessage(e)}`);
        return;
      }
    }
    if (!snap) return;
    if (snap.runtime.fault !== 0) {
      setError(`设备存在故障：${faultLabel(snap.runtime.fault)}，请先清除故障`);
      return;
    }
    if (!snap.runtime.cover) {
      setError("磁铁盖未关闭，无法启动自动辨识");
      return;
    }
    if (!snap.runtime.mist_online) {
      setError("雾化板离线，无法执行气道雾化辨识");
      return;
    }
    const initPa5 = snap.runtime.temperatures[3] / 10;
    if (initPa5 >= 85) {
      setError(
        `当前锅壁温度过高（PA5=${initPa5.toFixed(1)}°C），请等待自然降温至 65°C 以下再开始自动辨识`,
      );
      return;
    }

    const loadSteps: LoadStepDef[] =
      levelPreset === "corners4"
        ? [
            { stage: "load_m3a1", label: "高雾/低风", mist: 3, air: 1 },
            { stage: "load_m3a3", label: "高雾/高风", mist: 3, air: 3 },
            { stage: "load_m1a1", label: "低雾/低风", mist: 1, air: 1 },
            { stage: "load_m1a3", label: "低雾/高风", mist: 1, air: 3 },
          ]
        : levelPreset === "full3"
          ? [
              { stage: "load_low", label: "低雾/低风", mist: 1, air: 1 },
              { stage: "load_mid", label: "中雾/中风", mist: 2, air: 2 },
              { stage: "load_high", label: "高雾/高风", mist: 3, air: 3 },
            ]
          : [
              { stage: "load_mid", label: "中雾/中风", mist: 2, air: 2 },
              { stage: "load_high", label: "高雾/高风", mist: 3, air: 3 },
            ];

    const now = performance.now();
    runnerRef.current = {
      stage: "prepare",
      runStartMs: now,
      stageStartMs: now,
      lastSeq: snap.sequence,
      potStartC: snap.runtime.temperatures[3] / 10,
      loadSteps,
      loadIdx: 0,
      inFlight: true,
      points: [],
    };
    setStage("prepare");
    setElapsedSec(0);
    setStageElapsedSec(0);
    setCapturedCount(0);
    setIdResult(null);
    setStatusNote(
      skipPotStep
        ? "跳过干锅阶跃，直接启动 9 格热雾四角标定..."
        : "正在准备设备并进入维护模式干锅阶跃测试...",
    );
    log(
      skipPotStep
        ? "开始快速 4 角全 9 格前馈自动标定（跳过干锅阶跃）"
        : "开始一键热控自动辨识",
    );

    try {
      // Ensure clean idle before starting
      if (snap.runtime.state !== 2 && snap.runtime.state !== 7) {
        await batch([cmd(0x15, [0]), cmd(0x23)]);
      }
      if (snap.maintenance.active) {
        await batch([cmd(0x2c)]);
      }
      if (skipPotStep) {
        const first = loadSteps[0];
        await batch([
          cmd(0x15, [0]),
          cmd(0x10, [0]),
          cmd(0x11, u16(Math.round(targetC * 10))),
          cmd(0x12, u16(30)),
          cmd(0x13, [first.air]),
          cmd(0x14, [first.mist]),
          cmd(0x20),
        ]);
        const t0 = performance.now();
        runnerRef.current.stage = "load_preheat";
        runnerRef.current.stageStartMs = t0;
        runnerRef.current.inFlight = false;
        setStage("load_preheat");
        setStatusNote(
          `已跳过干锅阶跃，直接启动热雾 ${targetC.toFixed(1)}°C（${first.label}），等待进入正式控温...`,
        );
      } else {
        await batch([
          cmd(0x2b),
          cmd(0x2d, [0]),
          cmd(0x2e, [0]),
          cmd(0x2f, u16(Math.round(stepPowerPct * 10))),
        ]);
        const t0 = performance.now();
        runnerRef.current.stage = "pot_heat";
        runnerRef.current.stageStartMs = t0;
        runnerRef.current.inFlight = false;
        setStage("pot_heat");
        setStatusNote(
          `维护模式无风加热 ${stepPowerPct}%，等待 PA5 升至 ${potTargetC}°C...`,
        );
      }
    } catch (e) {
      runnerRef.current.inFlight = false;
      await safeStopDevice(`启动失败：${errorMessage(e)}`, true);
    }
  }

  useEffect(() => {
    if (!running) return;
    const tickRunner = () => {
      const r = runnerRef.current;
      if (r.stage === "idle" || r.stage === "done" || r.stage === "aborted") {
        return;
      }
      const now = performance.now();
      const totalSec = (now - r.runStartMs) / 1000;
      const inStageSec = (now - r.stageStartMs) / 1000;
      setElapsedSec(totalSec);
      setStageElapsedSec(inStageSec);

      const cur = getWorkbenchState();
      const snap = cur.snapshot;
      if (!cur.connected || !snap || !snap.control) {
        if (!r.inFlight) {
          r.inFlight = true;
          void safeStopDevice("设备断开或控制权丢失，已安全停止", true).finally(
            () => {
              r.inFlight = false;
            },
          );
        }
        return;
      }

      const rt = snap.runtime;
      const pb11 = rt.temperatures[0] / 10;
      const pb12 = rt.temperatures[2] / 10;
      const pa5 = rt.temperatures[3] / 10;

      // Continuous safety guardrails (stricter than firmware 95C / 58C walls)
      if (rt.fault !== 0) {
        if (!r.inFlight) {
          r.inFlight = true;
          void safeStopDevice(
            `设备触发故障：${faultLabel(rt.fault)}`,
            true,
          ).finally(() => {
            r.inFlight = false;
          });
        }
        return;
      }
      if (pa5 >= 94.5 || pb11 >= 54 || pb12 >= 54) {
        if (!r.inFlight) {
          r.inFlight = true;
          void safeStopDevice(
            `安全保护提前介入（PA5=${pa5.toFixed(1)}°C, PB11=${pb11.toFixed(1)}°C, PB12=${pb12.toFixed(1)}°C）`,
            true,
          ).finally(() => {
            r.inFlight = false;
          });
        }
        return;
      }

      // Record every fresh telemetry frame with its exact stage tag
      if (snap.sequence !== r.lastSeq) {
        r.lastSeq = snap.sequence;
        const activeLoad = r.loadSteps[r.loadIdx];
        const point = snapshotToPoint(
          snap,
          r.stage,
          r.stage.startsWith("load_") && activeLoad
            ? activeLoad.mist
            : 0,
          r.stage.startsWith("load_") && activeLoad
            ? activeLoad.air
            : 0,
        );
        r.points.push(point);
        setCapturedCount(r.points.length);
      }

      if (r.inFlight) return;

      // State transitions
      if (
        r.stage === "pot_heat" &&
        (pa5 >= potTargetC || (inStageSec >= 360 && pa5 >= r.potStartC + 8))
      ) {
        r.inFlight = true;
        void batch([cmd(0x2f, u16(0))])
          .then(() => {
            r.stage = "pot_cool";
            r.stageStartMs = performance.now();
            setStage("pot_cool");
            setStatusNote(`已关闭加热，自然冷却采样 ${coolSec} s 以测散热时间常数...`);
          })
          .catch((e) => safeStopDevice(`切入冷却阶段失败：${errorMessage(e)}`, true))
          .finally(() => {
            r.inFlight = false;
          });
        return;
      }

      if (r.stage === "pot_cool" && inStageSec >= coolSec) {
        const first = r.loadSteps[0];
        r.inFlight = true;
        void batch([
          cmd(0x2c),
          cmd(0x15, [0]),
          cmd(0x10, [0]),
          cmd(0x11, u16(Math.round(targetC * 10))),
          cmd(0x12, u16(30)),
          cmd(0x13, [first.air]),
          cmd(0x14, [first.mist]),
          cmd(0x20),
        ])
          .then(() => {
            r.stage = "load_preheat";
            r.stageStartMs = performance.now();
            setStage("load_preheat");
            setStatusNote(
              `已启动热雾 ${targetC.toFixed(1)}°C（${first.label}），等待进入正式控温...`,
            );
          })
          .catch((e) => safeStopDevice(`启动热雾阶段失败：${errorMessage(e)}`, true))
          .finally(() => {
            r.inFlight = false;
          });
        return;
      }

      if (r.stage === "load_preheat") {
        if (rt.state === 4) {
          const first = r.loadSteps[0];
          r.stage = first.stage;
          r.stageStartMs = performance.now();
          setStage(first.stage);
          setStatusNote(
            `已进入热雾控温，正在采样 ${first.label}（稳态自动切档，最长 ${dwellSec} s）...`,
          );
        } else if (inStageSec >= 360) {
          r.inFlight = true;
          void safeStopDevice("预热超时（360s 仍未进入热雾状态）", true).finally(
            () => {
              r.inFlight = false;
            },
          );
        }
        return;
      }

      if (
        r.stage.startsWith("load_") &&
        (inStageSec >= dwellSec ||
          (inStageSec >= 45 && isStageSettled(r.points, r.stage, 20, 0.3, 0.8)))
      ) {
        const nextIdx = r.loadIdx + 1;
        if (nextIdx < r.loadSteps.length) {
          const next = r.loadSteps[nextIdx];
          r.inFlight = true;
          void batch([cmd(0x13, [next.air]), cmd(0x14, [next.mist])])
            .then(() => {
              r.loadIdx = nextIdx;
              r.stage = next.stage;
              r.stageStartMs = performance.now();
              setStage(next.stage);
              setStatusNote(
                `上档已判稳，切换至 ${next.label}（稳态自动切档，最长 ${dwellSec} s）...`,
              );
            })
            .catch((e) =>
              safeStopDevice(`切换档位失败：${errorMessage(e)}`, true),
            )
            .finally(() => {
              r.inFlight = false;
            });
        } else {
          // All stages complete! Stop therapy and compute model.
          r.inFlight = true;
          void batch([cmd(0x23)])
            .catch(() => {})
            .finally(() => {
              r.stage = "done";
              r.inFlight = false;
              setStage("done");
              const res = identifyThermalSystem(r.points);
              setIdResult(res);
              setStatusNote(
                `自动辨识完成（共采集 ${r.points.length} 点），已按「极速无超调」算出推荐串级参数。`,
              );
              log(`热控自动辨识完成：共 ${r.points.length} 点`);
            });
        }
      }
    };
    const unsubscribe = subscribeSnapshot(() => {
      tickRunner();
    });
    const timer = window.setInterval(tickRunner, 200);
    return () => {
      unsubscribe();
      window.clearInterval(timer);
    };
  }, [running, potTargetC, coolSec, targetC, dwellSec]);

  function analyzeLiveBuffer() {
    setError("");
    const pts = samplesToAutoTunePoints(samples);
    if (pts.length < 15) {
      setError("当前内存曲线采样不足（少于 15 点），请先连接采集或导入 CSV");
      return;
    }
    const res = identifyThermalSystem(pts);
    setIdResult(res);
    setStatusNote(`已从当前缓存曲线（${pts.length} 点）完成离线辨识。`);
    log(`从当前曲线完成热控辨识（${pts.length} 点）`);
  }

  async function importCsvAndIdentify(file: File) {
    setError("");
    try {
      if (file.size > 50_000_000) throw Error("CSV 文件超过 50 MB");
      const buf = parseSamplesCsv(await file.text(), channels);
      const pts = samplesToAutoTunePoints(buf);
      const res = identifyThermalSystem(pts);
      setIdResult(res);
      setStatusNote(
        `已从离线 CSV「${file.name}」（${pts.length} 点）完成模型辨识与参数计算。`,
      );
      log(`从 CSV 完成热控辨识：${file.name}（${pts.length} 点）`);
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  async function exportCapturedCsv() {
    setError("");
    try {
      const pts = runnerRef.current.points;
      if (!pts.length) throw Error("尚未采集自动辨识数据");
      const buf = new SampleBuffer(pts.length + 10);
      for (const p of pts) {
        buf.push({
          time: p.time,
          values: {
            outlet: p.outlet,
            kettle: p.kettle,
            legacy: p.potBottom ?? 0,
            protection: p.protection ?? p.outlet,
            target: p.target,
            potTarget: p.potTarget ?? 0,
            heat: p.heat,
            fan: p.fan,
            fanRpm: p.fanRpm ?? 0,
            error: p.target - p.outlet,
            fanError: 0,
            heatI: p.heatI ?? 0,
            fanI: 0,
          },
        });
      }
      const saved = await api.saveFile(
        "nebulizer_autotune.csv",
        "\uFEFF" + samplesCsv(buf, channels),
      );
      if (saved) log("已导出辨识原始 CSV：" + saved);
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  async function applyToDevice() {
    if (!pidResult) return;
    setError("");
    try {
      await paramModel.applyPidBundle(pidResult);
      setStatusNote(
        "推荐串级 PID（外环 + 内环 + 风机）已写入设备并同步至参数页（EEPROM 1 秒后自动落盘）。",
      );
      log("一键写入自动整定串级 PID 到设备");
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  function stageToEditor() {
    if (!pidResult) return;
    paramModel.stagePids(pidResult);
    setStatusNote("已将推荐 PID 填入「参数调试」编辑区，尚未下发到设备。");
    log("推荐 PID 已填入参数编辑区");
  }

  async function exportReport() {
    if (!idResult || !pidResult) return;
    setError("");
    try {
      const lines = [
        "=== 9C Nebulizer 热控自动辨识与整定报告 ===",
        `环境参考温度：${idResult.ambientC} °C`,
        `整定风格：${STYLE_OPTIONS.find((o) => o.id === style)?.label ?? style}`,
        "",
        ...idResult.notes,
        ...(idResult.warnings.length
          ? ["", "注意事项：", ...idResult.warnings.map((w) => "- " + w)]
          : []),
        "",
        "推荐串级 PID：",
        `- 外环出口 PID (0x29): Kp=${pidResult.heat.kp}, Ki=${pidResult.heat.ki}, Kd=${pidResult.heat.kd}, I_limit=${pidResult.heat.i_limit_permille} (0.1°C)`,
        `- 内环干锅 PID (0x34): Kp=${pidResult.preheat.kp}, Ki=${pidResult.preheat.ki}, Kd=${pidResult.preheat.kd}, I_limit=${pidResult.preheat.i_limit_permille} (‰)`,
        `- 风机辅助 PID (0x32): Kp=${pidResult.fan.kp}, Ki=${pidResult.fan.ki}, Kd=${pidResult.fan.kd}, I_limit=${pidResult.fan.i_limit_permille} (‰)`,
        "",
        appConfigSnippet,
      ];
      const saved = await api.saveFile(
        "nebulizer_autotune_report.txt",
        "\uFEFF" + lines.join("\r\n"),
      );
      if (saved) log("已导出热控整定报告：" + saved);
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  async function copySnippet() {
    if (!appConfigSnippet) return;
    try {
      await navigator.clipboard.writeText(appConfigSnippet);
      setCopied(true);
      setTimeout(() => setCopied(false), 1800);
    } catch {
      setError("复制失败，请手动选中文本框内容复制");
    }
  }

  const loadCount =
    levelPreset === "corners4" ? 4 : levelPreset === "full3" ? 3 : 2;
  const estimatedTotalSec =
    (skipPotStep ? 0 : 80 + coolSec) + 35 + loadCount * Math.min(dwellSec, 130);
  const progressPct =
    stage === "done"
      ? 100
      : running
        ? Math.min(98, Math.round((elapsedSec / estimatedTotalSec) * 100))
        : 0;

  return (
    <div className="page-stack">
      <Alert>
        一键辨识自动依次完成：<strong>① 干锅阶跃升温与自然冷却</strong>（默认 20% 功率升至 65°C 后冷却 45 s，避免发热体余热冲顶）→{" "}
        <strong>② 热雾多档智能判稳采样</strong>（每档最少 45 s，检测到 PB11/PA5 连续 20 s 稳定即自动切下一档，适配快/慢热容设备）。全程由上位机（PA5 94.5°C / 出口 54°C）与固件（PA5 95°C / 双口 58°C）双重守护，切换页面不中断。
      </Alert>

      <Panel
        title="一键热控辨识与离线算参"
        description="连接设备后直接点「开始一键自动辨识」，也可分析当前曲线或导入历史 CSV"
        actions={
          <Badge
            tone={
              running
                ? "amber"
                : stage === "done"
                  ? "green"
                  : stage === "aborted"
                    ? "red"
                    : "neutral"
            }
          >
            {STAGE_LABELS[stage]}
          </Badge>
        }
      >
        <div className="control-row">
          <button
            className="primary"
            disabled={!readyToStart}
            onClick={() => void startAutoTune()}
          >
            <Play size={16} />
            开始一键自动辨识
          </button>
          <button
            disabled={!running}
            onClick={() => void safeStopDevice("用户手动停止辨识", false)}
          >
            <Square size={15} />
            紧急停止
          </button>
          <i className="divider" />
          <button disabled={running} onClick={analyzeLiveBuffer}>
            <Activity size={15} />
            分析当前曲线
          </button>
          <label className="file-button">
            <FolderOpen size={15} />
            导入 CSV 自动辨识
            <input
              type="file"
              accept=".csv"
              disabled={running}
              onChange={(e) => {
                const file = e.target.files?.[0];
                e.target.value = "";
                if (file) void importCsvAndIdentify(file);
              }}
            />
          </label>
          <button
            disabled={running || capturedCount === 0}
            onClick={() => void exportCapturedCsv()}
          >
            <Download size={15} />
            导出本次辨识 CSV
          </button>
        </div>

        <details className="collapsible-card" style={{ marginTop: 14 }}>
          <summary>
            <span>高级辨识参数</span>
            <small>
              默认：
              {skipPotStep
                ? "跳过干锅阶跃 · "
                : `${stepPowerPct}% 升至 ${potTargetC}°C · 冷却 ${coolSec}s · `}
              {levelPreset === "corners4"
                ? "4 角双线性全 9 格"
                : levelPreset === "quick2"
                  ? "两档(中/高)"
                  : "三档(低/中/高)"}{" "}
              自动判稳
            </small>
          </summary>
          <div className="form-grid autotune-form">
            <Field label="干锅阶跃功率 / %">
              <NumberInput
                disabled={running}
                value={stepPowerPct}
                min={10}
                max={60}
                step={5}
                onChange={(v) => setStepPowerPct(Math.round(v))}
              />
            </Field>
            <Field label="干锅升温终点 / °C">
              <NumberInput
                disabled={running}
                value={potTargetC}
                min={55}
                max={85}
                step={1}
                onChange={(v) => setPotTargetC(Math.round(v))}
              />
            </Field>
            <Field label="自然冷却时长 / s">
              <NumberInput
                disabled={running}
                value={coolSec}
                min={20}
                max={90}
                step={5}
                onChange={(v) => setCoolSec(Math.round(v))}
              />
            </Field>
            <Field label="热雾目标温度 / °C">
              <NumberInput
                disabled={running}
                value={targetC}
                min={35}
                max={44}
                step={0.5}
                onChange={(v) => setTargetC(v)}
              />
            </Field>
            <Field label="每档最长等待 / s">
              <NumberInput
                disabled={running}
                value={dwellSec}
                min={60}
                max={420}
                step={15}
                onChange={(v) => setDwellSec(Math.round(v))}
              />
            </Field>
            <Field label="负载辨识档位">
              <select
                disabled={running}
                value={levelPreset}
                onChange={(e) =>
                  setLevelPreset(
                    e.target.value as "corners4" | "full3" | "quick2",
                  )
                }
              >
                <option value="corners4">
                  4 角双线性拟合全 9 格（高低→高高→低低→低高 · 推荐）
                </option>
                <option value="full3">三档对角（低/中/高）</option>
                <option value="quick2">两档快速（中/高）</option>
              </select>
            </Field>
            <Field label="干锅阶跃段" hint="已标定过内环锅体模型时可跳过，直接省 3 分钟">
              <select
                disabled={running}
                value={skipPotStep ? "skip" : "full"}
                onChange={(e) => setSkipPotStep(e.target.value === "skip")}
              >
                <option value="full">完整辨识（干锅阶跃 + 热雾负载）</option>
                <option value="skip">跳过干锅阶跃（仅标定 9 格效率与功率表）</option>
              </select>
            </Field>
          </div>
        </details>

        {(running || stage === "done") && (
          <div className="autotune-progress">
            <div className="autotune-progress-head">
              <span>{STAGE_LABELS[stage]}</span>
              <span>
                总耗时 {elapsedSec.toFixed(0)} s · 本段{" "}
                {stageElapsedSec.toFixed(0)} s · 已采 {capturedCount} 点
                {s.runtime
                  ? ` · PB11 ${(s.runtime.temperatures[0] / 10).toFixed(1)}°C / PA5 ${(s.runtime.temperatures[3] / 10).toFixed(1)}°C / 加热 ${(s.runtime.heat_output / 10).toFixed(1)}%`
                  : ""}
              </span>
            </div>
            <div className="progress-track">
              <div style={{ width: `${progressPct}%` }} />
            </div>
          </div>
        )}

        {error && (
          <div className="error-text" style={{ marginTop: 10 }}>
            {error}
          </div>
        )}
        <p className="panel-note">{statusNote}</p>
      </Panel>

      {idResult && pidResult && (
        <Panel
          title="辨识结果与极速无超调推荐参数"
          description="切换整定风格会即时按实测热模型重算，无需再次上机采数"
          actions={
            <Badge tone="green">
              <Sparkles size={12} style={{ marginRight: 4 }} />
              {STYLE_OPTIONS.find((o) => o.id === style)?.label}
            </Badge>
          }
        >
          <div className="autotune-styles">
            {STYLE_OPTIONS.map((opt) => (
              <button
                key={opt.id}
                className={style === opt.id ? "primary" : ""}
                onClick={() => setStyle(opt.id)}
              >
                <strong>{opt.label}</strong>
                <span>{opt.desc}</span>
              </button>
            ))}
          </div>

          {idResult.warnings.length > 0 && (
            <Alert>
              {idResult.warnings.map((w, i) => (
                <div key={i}>• {w}</div>
              ))}
            </Alert>
          )}

          <div className="autotune-metrics">
            <div>
              <span>锅壁内环模型 (PA5 加热源)</span>
              <strong>
                {idResult.pot
                  ? `斜率 ${(idResult.pot.slopePerPct * 100).toFixed(2)} °C/s(满功) · τ₁=${idResult.pot.tauSec}s · L₁=${idResult.pot.deadTimeSec}s`
                  : "未检出阶跃段（使用保守内环）"}
              </strong>
              <small>
                {idResult.pot
                  ? `拟合 RMSE ${idResult.pot.rmseC}°C · 峰值 ${idResult.pot.peakPotC}°C · 闭环期望 τc1=${pidResult.innerClosedLoopSec}s`
                  : "建议运行含维护模式 35% 加热的完整辨识"}
              </small>
            </div>
            <div>
              <span>气道外环模型 (PA5 锅壁 → PB11 出口)</span>
              <strong>
                {idResult.duct
                  ? `换热效率 η=${idResult.duct.gainEta.toFixed(3)} · τ₂=${idResult.duct.tauSec}s · L₂=${idResult.duct.deadTimeSec}s`
                  : "未检出热雾稳态段（使用保守外环）"}
              </strong>
              <small>
                {idResult.duct
                  ? `拟合 RMSE ${idResult.duct.rmseC}°C · 环境基准 ${idResult.ambientC}°C · 闭环期望 τc2=${pidResult.outerClosedLoopSec}s`
                  : "需要热雾稳态数据以精确辨识前馈与外环"}
              </small>
            </div>
          </div>

          <div className="autotune-table-wrap">
            <table className="autotune-table">
              <thead>
                <tr>
                  <th>控制环路</th>
                  <th>Kp</th>
                  <th>Ki</th>
                  <th>Kd</th>
                  <th>积分限幅</th>
                  <th>当前设备值</th>
                </tr>
              </thead>
              <tbody>
                {(
                  [
                    [
                      "外环 · 出口控温 (0x29)",
                      pidResult.heat,
                      "0.1°C",
                      s.pids?.heat,
                    ],
                    [
                      "内环 · 锅壁控温 (0x34)",
                      pidResult.preheat,
                      "‰",
                      s.pids?.preheat,
                    ],
                    [
                      "风机辅助降温 (0x32)",
                      pidResult.fan,
                      "‰",
                      s.pids?.fan,
                    ],
                  ] as const
                ).map(([label, rec, unit, cur]) => (
                  <tr key={label}>
                    <td>
                      <strong>{label}</strong>
                    </td>
                    <td>{rec.kp.toFixed(3)}</td>
                    <td>{rec.ki.toFixed(3)}</td>
                    <td>{rec.kd.toFixed(3)}</td>
                    <td>
                      {rec.i_limit_permille} {unit}
                    </td>
                    <td>
                      {cur
                        ? `${(cur.kp_milli / 1000).toFixed(2)} / ${(cur.ki_milli / 1000).toFixed(3)} / ${(cur.kd_milli / 1000).toFixed(2)}`
                        : "未读取"}
                    </td>
                  </tr>
                ))}
              </tbody>
            </table>
          </div>

          <div className="control-row" style={{ marginTop: 14 }}>
            <button
              className="primary"
              disabled={!controlled || running}
              onClick={() => void applyToDevice()}
            >
              <Check size={15} />
              一键写入设备 PID
            </button>
            <button disabled={running} onClick={stageToEditor}>
              <SlidersHorizontal size={14} />
              填入参数编辑区
            </button>
            <button onClick={() => void exportReport()}>
              <Download size={14} />
              导出整定报告 & 前馈代码
            </button>
            <button onClick={() => void copySnippet()}>
              {copied ? <Check size={14} /> : <Copy size={14} />}
              {copied ? "已复制 C 宏" : "复制 app_config.h 宏"}
            </button>
          </div>

          {idResult.thermalMap && (
            <div className="thermal-map-section">
              <div className="thermal-map-head">
                <strong>
                  3×3 全 9 模式物理传热效率与功率前馈表（按室温 {idResult.thermalMap.ambientC}°C 预测 42°C 平衡锅壁温）
                </strong>
                <Badge
                  tone={
                    idResult.thermalMap.fitMode === "bilinear4"
                      ? "green"
                      : "neutral"
                  }
                >
                  {idResult.thermalMap.fitMode === "bilinear4"
                    ? "4 角双线性精确拟合"
                    : idResult.thermalMap.fitMode === "planar"
                      ? "3 点平面拟合"
                      : "对角推算"}
                </Badge>
              </div>
              <div className="autotune-table-wrap">
                <table className="autotune-table thermal-map-table">
                  <thead>
                    <tr>
                      <th>雾量 \ 风量</th>
                      <th>低风 (30%)</th>
                      <th>中风 (35%)</th>
                      <th>高风 (40%)</th>
                    </tr>
                  </thead>
                  <tbody>
                    {["低雾", "中雾", "高雾"].map((mistLabel, m) => (
                      <tr key={mistLabel}>
                        <td>
                          <strong>{mistLabel}</strong>
                        </td>
                        {[0, 1, 2].map((a) => {
                          const tm = idResult.thermalMap!;
                          const measured = tm.measuredMask[m][a];
                          return (
                            <td
                              key={a}
                              className={measured ? "thermal-cell-measured" : ""}
                            >
                              <div className="thermal-cell">
                                <strong>
                                  η = {(tm.etaPermille[m][a] / 1000).toFixed(3)}
                                </strong>
                                <span>
                                  42°C 锅壁 {tm.potFor42C[m][a].toFixed(1)}°C · 维持{" "}
                                  {(tm.powerFfPermille[m][a] / 10).toFixed(1)}%
                                </span>
                                <small>
                                  {measured ? "实测角点" : "双线性拟合"}
                                </small>
                              </div>
                            </td>
                          );
                        })}
                      </tr>
                    ))}
                  </tbody>
                </table>
              </div>
            </div>
          )}

          {idResult.operatingPoints.length > 0 && (
            <div className="autotune-table-wrap" style={{ marginTop: 16 }}>
              <table className="autotune-table">
                <thead>
                  <tr>
                    <th>实测工况</th>
                    <th>稳态 PB11 出口</th>
                    <th>稳态 PA5 锅壁</th>
                    <th>稳态加热</th>
                    <th>换热效率 η</th>
                    <th>42°C 理论锅壁温</th>
                    <th>42°C 理论功率</th>
                  </tr>
                </thead>
                <tbody>
                  {idResult.operatingPoints.map((op) => (
                    <tr key={op.label}>
                      <td>
                        <strong>{op.label}</strong>
                      </td>
                      <td>{op.steadyOutletC.toFixed(1)} °C</td>
                      <td>{op.steadyPotC.toFixed(1)} °C</td>
                      <td>
                        {op.steadyHeatPct.toFixed(1)} %
                        {op.powerSaturated ? " (顶满)" : ""}
                      </td>
                      <td>{op.efficiency.toFixed(3)}</td>
                      <td>{op.requiredPotFor42C.toFixed(1)} °C</td>
                      <td className={op.requiredPowerFor42Pct > 18 ? "error-text" : ""}>
                        {op.requiredPowerFor42Pct.toFixed(1)} %
                      </td>
                    </tr>
                  ))}
                </tbody>
              </table>
            </div>
          )}

          <details className="collapsible-card" style={{ marginTop: 14 }}>
            <summary>
              <span>查看 / 复制固件前馈宏定义（app_config.h）</span>
              <small>需要固化前馈到固件时展开</small>
            </summary>
            <pre className="task-output autotune-code">{appConfigSnippet}</pre>
          </details>
        </Panel>
      )}

      {visible && <Trends compact />}
    </div>
  );
}
