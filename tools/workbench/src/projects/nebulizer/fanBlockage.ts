import { csvCell } from "@workbench/core";

export type FanPosture = "open" | "eyecup" | "blocked";
export type FanLevel = 1 | 2 | 3;

export interface FanLevelSpec {
  level: FanLevel;
  pct: number;
  label: string;
}

export const FAN_LEVELS: readonly FanLevelSpec[] = [
  { level: 1, pct: 30, label: "低档 (30%)" },
  { level: 2, pct: 35, label: "中档 (35%)" },
  { level: 3, pct: 40, label: "高档 (40%)" },
] as const;

export const POSTURE_META: Record<
  FanPosture,
  {
    label: string;
    shortLabel: string;
    actionTitle: string;
    waitInstruction: string;
    holdInstruction: string;
    confirmLabel: string;
  }
> = {
  open: {
    label: "放开（空吹）",
    shortLabel: "空吹",
    actionTitle: "请【完全放开】出雾口",
    waitInstruction:
      "出雾口悬空不要遮挡，保持风道畅通。准备好后点击下方按钮，程序会自动依次扫过 低(30%) / 中(35%) / 高(40%) 三档风速。",
    holdInstruction: "请保持出雾口【完全放开】，不要遮挡，等待自动扫档完成…",
    confirmLabel: "我已放开，开始采样",
  },
  eyecup: {
    label: "贴眼（半挡）",
    shortLabel: "贴眼",
    actionTitle: "请按平时方式【贴眼 / 半挡】出雾口",
    waitInstruction:
      "按正常熏蒸使用姿态轻贴眼部（或用眼罩模拟日常留缝），用于测定正常工作风阻，避免后续固件在正常贴眼时误报堵水。",
    holdInstruction: "请保持正常【贴眼 / 半挡】姿态不要移动，等待自动扫档完成…",
    confirmLabel: "我已贴好，开始采样",
  },
  blocked: {
    label: "堵死（模拟积水）",
    shortLabel: "堵死",
    actionTitle: "请用手掌或湿纸巾【完全堵死】出雾口",
    waitInstruction:
      "用手掌或折厚的湿纸巾紧压封死出雾口，模拟冷凝水积满堵口状态。全程加热 0% 且雾化关闭，常温安全无烫伤风险。",
    holdInstruction: "请继续【完全堵死】出雾口不要松手，等待自动扫档完成…",
    confirmLabel: "我已堵死，开始采样",
  },
};

export interface FanSamplePoint {
  time: number;
  posture: FanPosture;
  level: FanLevel;
  fanPct: number;
  rpm: number;
  outletC: number;
  kettleC: number;
  phase?: "settle" | "sample";
}

export interface FanCellStats {
  meanRpm: number;
  minRpm: number;
  maxRpm: number;
  spreadRpm: number;
  count: number;
}

export interface FanLevelComparison {
  level: FanLevel;
  pct: number;
  label: string;
  open: FanCellStats | null;
  eyecup: FanCellStats | null;
  blocked: FanCellStats | null;
  deltaBlockedVsOpenPct: number | null;
  deltaBlockedVsEyecupPct: number | null;
  deltaEyecupVsOpenPct: number | null;
  baselinePosture: "eyecup" | "open" | null;
  baselineDeltaPct: number | null;
  thresholdRpm: number | null;
  direction: "up" | "down" | "flat";
  separated: boolean;
  verdict: string;
}

export interface FanBlockageReport {
  levels: FanLevelComparison[];
  direction: "up" | "down" | "flat" | "mixed";
  canUseRpmOnly: boolean;
  hasZeroRpmAnomaly: boolean;
  avgAbsDeltaPct: number;
  baselineUsed: "eyecup" | "open";
  headline: string;
  recommendation: string;
  warnings: string[];
  firmwareSnippet: string;
}

function round1(value: number): number {
  return Math.round(value * 10) / 10;
}

export function computeCellStats(rpms: number[]): FanCellStats | null {
  const valid = rpms.filter((v) => Number.isFinite(v) && v >= 0);
  if (valid.length === 0) return null;
  const sorted = [...valid].sort((a, b) => a - b);
  const trim = sorted.length >= 10 ? Math.floor(sorted.length * 0.1) : 0;
  const core = sorted.slice(trim, sorted.length - trim);
  const mean = core.reduce((acc, v) => acc + v, 0) / core.length;
  const minRpm = Math.round(core[0]);
  const maxRpm = Math.round(core[core.length - 1]);
  return {
    meanRpm: Math.round(mean),
    minRpm,
    maxRpm,
    spreadRpm: maxRpm - minRpm,
    count: valid.length,
  };
}

function pctDelta(target: FanCellStats | null, base: FanCellStats | null): number | null {
  if (!target || !base || base.meanRpm <= 0) return null;
  return round1(((target.meanRpm - base.meanRpm) / base.meanRpm) * 100);
}

export function analyzeFanBlockage(points: FanSamplePoint[]): FanBlockageReport {
  const samplePoints = points.filter((p) => p.phase !== "settle");
  const source = samplePoints.length > 0 ? samplePoints : points;
  const hasEyecup = source.some((p) => p.posture === "eyecup");
  const baselineUsed: "eyecup" | "open" = hasEyecup ? "eyecup" : "open";
  const warnings: string[] = [];

  let hasZeroRpmAnomaly = false;
  const levels: FanLevelComparison[] = FAN_LEVELS.map((spec) => {
    const byPosture = (posture: FanPosture) =>
      computeCellStats(
        source
          .filter((p) => p.level === spec.level && p.posture === posture)
          .map((p) => p.rpm),
      );
    const open = byPosture("open");
    const eyecup = byPosture("eyecup");
    const blocked = byPosture("blocked");

    if (open && open.meanRpm === 0) {
      hasZeroRpmAnomaly = true;
    }

    const deltaBlockedVsOpenPct = pctDelta(blocked, open);
    const deltaBlockedVsEyecupPct = pctDelta(blocked, eyecup);
    const deltaEyecupVsOpenPct = pctDelta(eyecup, open);

    const baselinePosture: "eyecup" | "open" | null = eyecup
      ? "eyecup"
      : open
        ? "open"
        : null;
    const baseStats = baselinePosture === "eyecup" ? eyecup : open;
    const baselineDeltaPct = pctDelta(blocked, baseStats);

    let direction: "up" | "down" | "flat" = "flat";
    let separated = false;
    let thresholdRpm: number | null = null;
    let verdict = "数据不全";

    if (baseStats && blocked && baselineDeltaPct !== null) {
      const diffRpm = blocked.meanRpm - baseStats.meanRpm;
      const absDiff = Math.abs(diffRpm);
      const absPct = Math.abs(baselineDeltaPct);
      const maxSpread = Math.max(baseStats.spreadRpm, blocked.spreadRpm);
      const nonOverlapping =
        diffRpm > 0
          ? blocked.minRpm > baseStats.maxRpm
          : diffRpm < 0
            ? blocked.maxRpm < baseStats.minRpm
            : false;

      if (absPct >= 5) {
        direction = diffRpm > 0 ? "up" : "down";
      }

      const marginRequired = Math.max(120, Math.round(1.4 * maxSpread));
      if (absPct >= 8 && absDiff >= marginRequired && nonOverlapping) {
        separated = true;
        // Bias slightly toward blocked (60%) so normal eye-cup jitter won't false-alarm.
        thresholdRpm = Math.round(baseStats.meanRpm + diffRpm * 0.6);
        verdict =
          direction === "up"
            ? `可区分（堵死升高 +${absPct.toFixed(1)}%）`
            : `可区分（堵死下降 -${absPct.toFixed(1)}%）`;
      } else if (absPct >= 5 && nonOverlapping) {
        thresholdRpm = Math.round(baseStats.meanRpm + diffRpm * 0.6);
        verdict = `变化偏小（${baselineDeltaPct > 0 ? "+" : ""}${baselineDeltaPct.toFixed(1)}%），建议与温度融合`;
      } else {
        verdict = `区分度不足（${baselineDeltaPct > 0 ? "+" : ""}${baselineDeltaPct.toFixed(1)}%）`;
      }
    }

    return {
      level: spec.level,
      pct: spec.pct,
      label: spec.label,
      open,
      eyecup,
      blocked,
      deltaBlockedVsOpenPct,
      deltaBlockedVsEyecupPct,
      deltaEyecupVsOpenPct,
      baselinePosture,
      baselineDeltaPct,
      thresholdRpm,
      direction,
      separated,
      verdict,
    };
  });

  if (hasZeroRpmAnomaly) {
    warnings.push(
      "空吹状态下检测到 0 RPM，请确认风扇供电、PA4 测速上拉电阻及固件已更新。",
    );
  }

  const compared = levels.filter(
    (l) => l.baselineDeltaPct !== null && l.blocked !== null,
  );
  const avgAbsDeltaPct = compared.length
    ? round1(
        compared.reduce((s, l) => s + Math.abs(l.baselineDeltaPct ?? 0), 0) /
          compared.length,
      )
    : 0;

  const nonFlatDirs = new Set(
    compared.map((l) => l.direction).filter((d) => d !== "flat"),
  );
  let direction: FanBlockageReport["direction"] = "flat";
  if (nonFlatDirs.size === 1) {
    direction = [...nonFlatDirs][0];
  } else if (nonFlatDirs.size > 1) {
    direction = "mixed";
  }

  if (hasEyecup) {
    for (const l of levels) {
      if (
        l.deltaEyecupVsOpenPct !== null &&
        Math.abs(l.deltaEyecupVsOpenPct) >= 6
      ) {
        warnings.push(
          `${l.label} 正常贴眼相对空吹已有 ${l.deltaEyecupVsOpenPct > 0 ? "+" : ""}${l.deltaEyecupVsOpenPct.toFixed(1)}% 转速变化，固件阈值必须以「贴眼」为基准而非空吹。`,
        );
      }
    }
  } else if (compared.length > 0) {
    warnings.push(
      "本次未采集「贴眼（半挡）」姿态；实际烧录固件阈值前建议补测一次贴眼，防止正常使用时误报警。",
    );
  }

  const canUseRpmOnly =
    !hasZeroRpmAnomaly &&
    compared.length >= 2 &&
    (direction === "up" || direction === "down") &&
    compared.every((l) => l.separated);

  let headline = "等待完成三姿态采集";
  let recommendation =
    "请先按页面引导依次完成【放开】、【贴眼】和【堵死】采样，程序会自动判定该风机是否适合用纯转速判堵。";

  if (hasZeroRpmAnomaly) {
    headline = "测速信号异常（空吹读到 0 RPM）";
    recommendation =
      "请先排查 PA4 测速脚硬件信号，确保维护模式下风机低/中/高档都能稳定读出非零转速后再重测。";
  } else if (compared.length === 0) {
    headline = "尚缺少可对比数据";
    recommendation =
      "至少需要完成【放开（或贴眼）】与【堵死】两组采样后才能计算堵口特征。";
  } else if (canUseRpmOnly) {
    const dirLabel = direction === "up" ? "明显升高（离心涡轮卸荷特性）" : "明显下降（轴流背压加载特性）";
    headline = `可直接用转速判堵 · 堵死转速${dirLabel}（均值 ${avgAbsDeltaPct.toFixed(1)}%）`;
    recommendation =
      `三档均出现稳定、无重叠的转速偏移，建议固件采用「PA4 转速偏移 + 持续 5~8 秒防抖」实现快速堵口报警，同时叠加「PA5/PB11 温差双保险」避免极端水膜半堵漏报。`;
  } else if (avgAbsDeltaPct >= 5 && (direction === "up" || direction === "down")) {
    const dirWord = direction === "up" ? "小幅上升" : "小幅下降";
    headline = `转速${dirWord}（均值 ${avgAbsDeltaPct.toFixed(1)}%），建议「温差主判 + 转速辅助」`;
    recommendation =
      "堵死后转速变化幅度有限，单靠转速容易与正常贴眼重叠；建议固件以「热力学堵水判据（PA5 高温 + PB11 停滞低传热效率）」为主判，把 PA4 转速作为加速触发条件及风扇停转保护。";
  } else {
    headline = `堵死前后转速基本不变（均值 ${avgAbsDeltaPct.toFixed(1)}%），应以热力学判堵为主`;
    recommendation =
      "该风机在 30%~40% PWM 区间对气道堵死转速不敏感；建议把 PA4 转速用于「风机堵转/断线/未转故障保护（< 300 RPM）」，堵水检测直接采用固件「PA5 锅壁 vs PB11 出口热效率判据」（实测零误报、提前 45 秒检出）。";
  }

  const firmwareSnippet = formatFanBlockageSnippet(
    levels,
    direction,
    canUseRpmOnly,
    baselineUsed,
  );

  return {
    levels,
    direction,
    canUseRpmOnly,
    hasZeroRpmAnomaly,
    avgAbsDeltaPct,
    baselineUsed,
    headline,
    recommendation,
    warnings,
    firmwareSnippet,
  };
}

function formatFanBlockageSnippet(
  levels: FanLevelComparison[],
  direction: FanBlockageReport["direction"],
  canUseRpmOnly: boolean,
  baselineUsed: "eyecup" | "open",
): string {
  const byLv = (lv: FanLevel) => levels.find((x) => x.level === lv);
  const low = byLv(1);
  const mid = byLv(2);
  const high = byLv(3);
  const baseLabel = baselineUsed === "eyecup" ? "eyecup" : "open";
  const baseVal = (l?: FanLevelComparison) =>
    (baselineUsed === "eyecup" ? l?.eyecup?.meanRpm : l?.open?.meanRpm) ??
    l?.open?.meanRpm ??
    0;
  const blkVal = (l?: FanLevelComparison) => l?.blocked?.meanRpm ?? 0;
  const thrVal = (l?: FanLevelComparison) => l?.thresholdRpm ?? 0;

  if (!canUseRpmOnly) {
    return [
      `/* 实测结论：堵死转速变化不显著 (direction=${direction})，建议 PA4 用于风扇停转保护，堵水用热力学判据 */`,
      `#define APP_FAN_STALL_MIN_RPM            300U   /* 风机开启后低于此转速判堵转/断线 */`,
      `#define APP_FAN_STALL_DEBOUNCE_MS        3000U`,
      `/* 实测参考均值 (${baseLabel} -> blocked): L1=${baseVal(low)}->${blkVal(low)} RPM, L2=${baseVal(mid)}->${blkVal(mid)} RPM, L3=${baseVal(high)}->${blkVal(high)} RPM */`,
    ].join("\n");
  }

  const dirMacro = direction === "up" ? "1U /* 堵死转速升高 */" : "0U /* 堵死转速降低 */";
  return [
    `/* 实测结论：PA4 转速可独立判堵 (基准=${baseLabel}, 方向=${direction === "up" ? "升高" : "降低"}) */`,
    `#define APP_FAN_BLOCK_DETECT_ENABLED     1U`,
    `#define APP_FAN_BLOCK_RPM_RISES          ${dirMacro}`,
    `#define APP_FAN_BLOCK_RPM_DEBOUNCE_MS    8000U  /* 连续满足 8 秒判出雾口堵塞 */`,
    `#define APP_FAN_BLOCK_LOW_THR_RPM        ${thrVal(low)}U   /* 低档 30%: ${baseVal(low)} -> ${blkVal(low)} RPM */`,
    `#define APP_FAN_BLOCK_MID_THR_RPM        ${thrVal(mid)}U   /* 中档 35%: ${baseVal(mid)} -> ${blkVal(mid)} RPM */`,
    `#define APP_FAN_BLOCK_HIGH_THR_RPM       ${thrVal(high)}U   /* 高档 40%: ${baseVal(high)} -> ${blkVal(high)} RPM */`,
    `#define APP_FAN_STALL_MIN_RPM            300U   /* 停转/断线保护 */`,
  ].join("\n");
}

export function fanBlockageCsv(points: FanSamplePoint[]): string {
  const header = [
    "time_s",
    "posture",
    "phase",
    "fan_level",
    "fan_pct",
    "fan_rpm",
    "outlet_c",
    "kettle_c",
  ];
  const rows = [header.map(csvCell).join(",")];
  for (const p of points) {
    rows.push(
      [
        p.time.toFixed(2),
        p.posture,
        p.phase ?? "sample",
        p.level,
        p.fanPct,
        Math.round(p.rpm),
        p.outletC.toFixed(1),
        p.kettleC.toFixed(1),
      ]
        .map(csvCell)
        .join(","),
    );
  }
  return rows.join("\r\n");
}

export function parseFanBlockageCsv(text: string): FanSamplePoint[] {
  const clean = text.replace(/^\uFEFF/, "").trim();
  if (!clean) throw Error("CSV 文件为空");
  const lines = clean.split(/\r?\n/).filter((l) => l.trim().length > 0);
  if (lines.length < 2) throw Error("CSV 数据不足");
  const header = lines[0].split(",").map((c) => c.trim().replace(/^"|"$/g, ""));
  const idx = (name: string) => header.indexOf(name);
  const iTime = idx("time_s");
  const iPosture = idx("posture");
  const iPhase = idx("phase");
  const iLevel = idx("fan_level");
  const iPct = idx("fan_pct");
  const iRpm = idx("fan_rpm");
  const iOutlet = idx("outlet_c");
  const iKettle = idx("kettle_c");
  if (iTime < 0 || iPosture < 0 || iLevel < 0 || iRpm < 0) {
    throw Error("不是有效的堵口转速标定 CSV（缺少 posture / fan_level / fan_rpm 列）");
  }
  const points: FanSamplePoint[] = [];
  for (let i = 1; i < lines.length; i++) {
    const cols = lines[i].split(",").map((c) => c.trim().replace(/^"|"$/g, ""));
    const posture = cols[iPosture] as FanPosture;
    const level = Number(cols[iLevel]) as FanLevel;
    const time = Number(cols[iTime]);
    const rpm = Number(cols[iRpm]);
    if (
      !["open", "eyecup", "blocked"].includes(posture) ||
      ![1, 2, 3].includes(level) ||
      !Number.isFinite(time) ||
      !Number.isFinite(rpm)
    ) {
      continue;
    }
    const phaseRaw = iPhase >= 0 ? cols[iPhase] : "sample";
    points.push({
      time,
      posture,
      level,
      fanPct: iPct >= 0 ? Number(cols[iPct]) || 0 : FAN_LEVELS[level - 1].pct,
      rpm,
      outletC: iOutlet >= 0 ? Number(cols[iOutlet]) || 0 : 0,
      kettleC: iKettle >= 0 ? Number(cols[iKettle]) || 0 : 0,
      phase: phaseRaw === "settle" ? "settle" : "sample",
    });
  }
  if (points.length === 0) throw Error("CSV 中未找到有效的堵口采样记录");
  return points;
}
