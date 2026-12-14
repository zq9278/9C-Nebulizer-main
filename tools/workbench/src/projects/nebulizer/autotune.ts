import type { Sample } from "@workbench/core";

export type TuningStyle =
  | "fast_no_overshoot"
  | "balanced"
  | "conservative";

export interface AutoTunePoint {
  time: number; // seconds
  outlet: number; // PB11 °C
  kettle: number; // PA5 °C
  potBottom?: number; // PB10 °C
  protection?: number; // PB12 °C
  potTarget?: number; // PA5 target °C
  target: number; // outlet target °C
  heat: number; // heater duty % (0..100)
  fan: number; // fan output % (0..100)
  fanRpm?: number; // PA4 fan tachometer RPM
  heatI?: number; // outer pot integral °C
  mistLevel?: number; // 0..3 when captured online
  airLevel?: number; // 0..3 when captured online
  stage?: string; // e.g. "pot_heat" | "pot_cool" | "load_low" | "load_mid" | "load_high"
}

export interface PotModel {
  ambientC: number;
  slopePerPct: number; // a_up: °C / (s * %)
  lossPerSec: number; // k_loss = 1 / tau1 (1/s)
  gainCPerPct: number; // K1 = a_up / k_loss (°C / %)
  tauSec: number; // tau1 (s)
  deadTimeSec: number; // L1 (s)
  rmseC: number;
  peakPotC: number;
  stepPowerPct: number;
  sampleCount: number;
}

export interface OperatingPointSummary {
  label: string;
  mistLevel: number;
  airLevel: number;
  targetC: number;
  steadyOutletC: number;
  steadyPotC: number;
  steadyHeatPct: number;
  steadyFanPct: number;
  efficiency: number; // eta = (PB11 - Tamb) / (PA5 - Tamb)
  requiredPotFor42C: number;
  requiredPowerFor42Pct: number;
  powerSaturated: boolean;
}

export interface DuctModel {
  ambientC: number;
  gainEta: number; // K2: °C_outlet / °C_pot
  tauSec: number; // tau2 (s)
  deadTimeSec: number; // L2 (s)
  rmseC: number;
  sampleCount: number;
}

export interface FeedforwardRecommendation {
  potBaseOffsetDeciC: number;
  potMistLowDeciC: number;
  potMistMidDeciC: number;
  potMistHighDeciC: number;
  potAirLowDeciC: number;
  potAirMidDeciC: number;
  potAirHighDeciC: number;
  powerBasePermille: number;
  powerMistLowPermille: number;
  powerMistMidPermille: number;
  powerMistHighPermille: number;
  powerAirLowPermille: number;
  powerAirMidPermille: number;
  powerAirHighPermille: number;
  recommendedMaxOutputPermille: number;
  powerHeadroomWarning: boolean;
}

export interface ThermalMap3x3 {
  etaPermille: number[][]; // [mist 0..2][air 0..2]
  powerFfPermille: number[][]; // [mist 0..2][air 0..2], conservative 85% holding power
  potFor42C: number[][]; // [mist 0..2][air 0..2], predicted PA5 °C for 42°C @ ambientC
  measuredMask: boolean[][]; // true if cell was directly sampled
  fitMode: "bilinear4" | "planar" | "diagonal" | "single";
  etaRefPermille: number;
  ambientC: number;
  maxPowerRequiredPct: number;
}

export interface CascadePidRecommendation {
  style: TuningStyle;
  heat: { kp: number; ki: number; kd: number; i_limit_permille: number };
  preheat: { kp: number; ki: number; kd: number; i_limit_permille: number };
  fan: { kp: number; ki: number; kd: number; i_limit_permille: number };
  innerClosedLoopSec: number;
  outerClosedLoopSec: number;
}

export interface IdentificationResult {
  ambientC: number;
  pot: PotModel | null;
  duct: DuctModel | null;
  operatingPoints: OperatingPointSummary[];
  feedforward: FeedforwardRecommendation | null;
  thermalMap: ThermalMap3x3 | null;
  warnings: string[];
  notes: string[];
}

function clamp(v: number, lo: number, hi: number): number {
  return Math.max(lo, Math.min(hi, v));
}

function roundTo(v: number, digits: number): number {
  const m = 10 ** digits;
  return Math.round(v * m) / m;
}

function median(values: number[]): number {
  if (!values.length) return 0;
  const sorted = [...values].sort((a, b) => a - b);
  const mid = sorted.length >> 1;
  return sorted.length % 2 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

function interpolateAt(
  points: AutoTunePoint[],
  targetTime: number,
  field: "heat" | "kettle",
): number {
  if (!points.length) return 0;
  if (targetTime <= points[0].time) return points[0][field];
  if (targetTime >= points[points.length - 1].time)
    return points[points.length - 1][field];
  let lo = 0;
  let hi = points.length - 1;
  while (lo + 1 < hi) {
    const mid = (lo + hi) >> 1;
    if (points[mid].time <= targetTime) lo = mid;
    else hi = mid;
  }
  const p0 = points[lo];
  const p1 = points[hi];
  const dt = p1.time - p0.time;
  if (dt <= 1e-6) return p0[field];
  const frac = (targetTime - p0.time) / dt;
  return p0[field] + frac * (p1[field] - p0[field]);
}

function solve2x2(
  s11: number,
  s12: number,
  s22: number,
  b1: number,
  b2: number,
): [number, number] | null {
  const det = s11 * s22 - s12 * s12;
  if (!Number.isFinite(det) || Math.abs(det) < 1e-9) return null;
  return [(s22 * b1 - s12 * b2) / det, (s11 * b2 - s12 * b1) / det];
}

export function samplesToAutoTunePoints(
  samples: Iterable<Sample>,
): AutoTunePoint[] {
  const out: AutoTunePoint[] = [];
  for (const s of samples) {
    const v = s.values;
    if (
      !Number.isFinite(s.time) ||
      !Number.isFinite(v.outlet) ||
      !Number.isFinite(v.kettle) ||
      !Number.isFinite(v.heat)
    ) {
      continue;
    }
    out.push({
      time: s.time,
      outlet: v.outlet,
      kettle: v.kettle,
      target: Number.isFinite(v.target) ? v.target : 0,
      heat: v.heat,
      fan: Number.isFinite(v.fan) ? v.fan : 0,
    });
  }
  return out;
}

/**
 * Identify the dry-pot first-order-plus-dead-time (FOPDT) model from a heat-up
 * (and optional cool-down) step using integral-equation least squares:
 *   T(t) - T(t0) = a_up * ∫ u(s - L1) ds - k_loss * ∫ (T(s) - Tamb) ds
 */
export function identifyPotModel(
  points: AutoTunePoint[],
  ambientHint?: number,
): PotModel | null {
  const tagged = points.filter(
    (p) => p.stage === "pot_heat" || p.stage === "pot_cool",
  );
  let segment: AutoTunePoint[] = tagged;

  if (segment.length < 15) {
    // Auto-detect an open-loop / maintenance pot step from an untagged CSV:
    // look for the longest contiguous window with fan < 5% and heat > 5% followed by heat <= 1%.
    let bestStart = -1;
    let bestEnd = -1;
    let i = 0;
    while (i < points.length) {
      if (points[i].fan < 5 && points[i].heat >= 5) {
        const start = Math.max(0, i - 5);
        let j = i;
        while (j < points.length && points[j].fan < 5 && points[j].heat >= 5) {
          j++;
        }
        const heatDuration =
          j > i ? points[j - 1].time - points[i].time : 0;
        if (heatDuration >= 12) {
          let end = j;
          const coolStartTime = j < points.length ? points[j].time : 0;
          while (
            end < points.length &&
            points[end].fan < 5 &&
            points[end].heat <= 1 &&
            points[end].time - coolStartTime <= 90
          ) {
            end++;
          }
          if (end - start > bestEnd - bestStart) {
            bestStart = start;
            bestEnd = end;
          }
        }
        i = j;
      } else {
        i++;
      }
    }
    if (bestStart >= 0 && bestEnd - bestStart >= 15) {
      segment = points.slice(bestStart, bestEnd);
    }
  }

  if (segment.length < 15) return null;

  const heated = segment.filter((p) => p.heat >= 5);
  if (heated.length < 10) return null;
  const peakPotC = Math.max(...segment.map((p) => p.kettle));
  const startPotC = segment[0].kettle;
  if (peakPotC - startPotC < 6) return null;

  const ambientC =
    ambientHint !== undefined && Number.isFinite(ambientHint)
      ? ambientHint
      : Math.min(segment[0].outlet, segment[0].kettle, 35);
  const stepPowerPct = median(heated.map((p) => p.heat));

  let best: {
    aUp: number;
    kLoss: number;
    L1: number;
    rmse: number;
  } | null = null;

  const n = segment.length;
  const y0 = segment[0].kettle;

  // Precompute ∫ (T - Tamb) ds (independent of L1)
  const intDeltaT = new Float64Array(n);
  for (let i = 1; i < n; i++) {
    const dt = segment[i].time - segment[i - 1].time;
    if (dt <= 0) {
      intDeltaT[i] = intDeltaT[i - 1];
      continue;
    }
    const avg =
      0.5 * (segment[i - 1].kettle + segment[i].kettle) - ambientC;
    intDeltaT[i] = intDeltaT[i - 1] + avg * dt;
  }

  const intU = new Float64Array(n);
  for (let lagIdx = 1; lagIdx <= 50; lagIdx++) {
    const L1 = lagIdx * 0.5; // 0.5s .. 25.0s
    intU[0] = 0;
    for (let i = 1; i < n; i++) {
      const dt = segment[i].time - segment[i - 1].time;
      if (dt <= 0) {
        intU[i] = intU[i - 1];
        continue;
      }
      const u0 = interpolateAt(segment, segment[i - 1].time - L1, "heat");
      const u1 = interpolateAt(segment, segment[i].time - L1, "heat");
      intU[i] = intU[i - 1] + 0.5 * (u0 + u1) * dt;
    }

    let s11 = 0;
    let s12 = 0;
    let s22 = 0;
    let b1 = 0;
    let b2 = 0;
    for (let i = 1; i < n; i++) {
      const x1 = intU[i];
      const x2 = -intDeltaT[i];
      const y = segment[i].kettle - y0;
      s11 += x1 * x1;
      s12 += x1 * x2;
      s22 += x2 * x2;
      b1 += x1 * y;
      b2 += x2 * y;
    }

    let aUp = 0;
    let kLoss = 0;
    const sol = solve2x2(s11, s12, s22, b1, b2);
    if (sol && sol[0] > 0.0005 && sol[1] >= 1 / 900 && sol[1] <= 1 / 20) {
      [aUp, kLoss] = sol;
    } else {
      // Fallback when cool-down segment is short or nearly adiabatic: fix tau1 = 260s and fit aUp directly.
      kLoss = 1 / 260;
      let num = 0;
      let den = 0;
      for (let i = 1; i < n; i++) {
        const yAdj = segment[i].kettle - y0 + kLoss * intDeltaT[i];
        num += intU[i] * yAdj;
        den += intU[i] * intU[i];
      }
      if (den <= 1e-6 || num <= 0) continue;
      aUp = num / den;
    }

    if (aUp <= 0.0005 || aUp > 0.5) continue;

    let sse = 0;
    for (let i = 1; i < n; i++) {
      const pred = y0 + aUp * intU[i] - kLoss * intDeltaT[i];
      const err = segment[i].kettle - pred;
      sse += err * err;
    }
    const rmse = Math.sqrt(sse / (n - 1));
    if (!best || rmse < best.rmse) {
      best = { aUp, kLoss, L1, rmse };
    }
  }

  if (!best) return null;

  const tauSec = clamp(1 / best.kLoss, 20, 900);
  const gainCPerPct = best.aUp * tauSec;
  return {
    ambientC: roundTo(ambientC, 1),
    slopePerPct: roundTo(best.aUp, 5),
    lossPerSec: roundTo(1 / tauSec, 5),
    gainCPerPct: roundTo(gainCPerPct, 2),
    tauSec: roundTo(tauSec, 1),
    deadTimeSec: roundTo(best.L1, 1),
    rmseC: roundTo(best.rmse, 2),
    peakPotC: roundTo(peakPotC, 1),
    stepPowerPct: roundTo(stepPowerPct, 1),
    sampleCount: n,
  };
}

function inferAirLevelFromFan(fanPct: number): number {
  if (fanPct < 10) return 0;
  if (fanPct < 33) return 1;
  if (fanPct < 38) return 2;
  return 3;
}

function summarizeOperatingWindow(
  windowPoints: AutoTunePoint[],
  label: string,
  mistLevel: number,
  airLevel: number,
  ambientC: number,
): OperatingPointSummary | null {
  if (windowPoints.length < 10) return null;
  // Use the final 35% of the window (at least 10 samples) as the settled steady tail.
  const tailStart = Math.max(
    0,
    Math.min(
      windowPoints.length - 10,
      Math.floor(windowPoints.length * 0.65),
    ),
  );
  const tail = windowPoints.slice(tailStart);
  const steadyOutletC = median(tail.map((p) => p.outlet));
  const steadyPotC = median(tail.map((p) => p.kettle));
  const steadyHeatPct = median(tail.map((p) => p.heat));
  const steadyFanPct = median(tail.map((p) => p.fan));
  const targetC = median(tail.map((p) => p.target)) || 42;

  const potAboveAmb = Math.max(5, steadyPotC - ambientC);
  const outAboveAmb = Math.max(2, steadyOutletC - ambientC);
  const efficiency = clamp(outAboveAmb / potAboveAmb, 0.12, 0.85);
  const requiredPotFor42C = clamp(
    ambientC + (42 - ambientC) / efficiency,
    45,
    88,
  );
  const potScale = (requiredPotFor42C - ambientC) / potAboveAmb;
  const requiredPowerFor42Pct = clamp(steadyHeatPct * potScale, 2, 80);
  const powerSaturated =
    steadyHeatPct >= 19.2 && steadyOutletC < targetC - 0.8;

  return {
    label,
    mistLevel,
    airLevel,
    targetC: roundTo(targetC, 1),
    steadyOutletC: roundTo(steadyOutletC, 1),
    steadyPotC: roundTo(steadyPotC, 1),
    steadyHeatPct: roundTo(steadyHeatPct, 1),
    steadyFanPct: roundTo(steadyFanPct, 0),
    efficiency: roundTo(efficiency, 3),
    requiredPotFor42C: roundTo(requiredPotFor42C, 1),
    requiredPowerFor42Pct: roundTo(requiredPowerFor42Pct, 1),
    powerSaturated,
  };
}

/**
 * Identify outer duct dynamics (PA5 -> PB11) and steady-state operating points.
 */
export function identifyDuctAndLoad(
  points: AutoTunePoint[],
  ambientC: number,
): { duct: DuctModel | null; operatingPoints: OperatingPointSummary[] } {
  const operatingPoints: OperatingPointSummary[] = [];
  const loadStages: Array<{
    stage: string;
    label: string;
    mist: number;
    air: number;
  }> = [
    { stage: "load_low", label: "低雾 / 低风", mist: 1, air: 1 },
    { stage: "load_mid", label: "中雾 / 中风", mist: 2, air: 2 },
    { stage: "load_high", label: "高雾 / 高风", mist: 3, air: 3 },
    { stage: "load_m1a1", label: "低雾 / 低风", mist: 1, air: 1 },
    { stage: "load_m1a2", label: "低雾 / 中风", mist: 1, air: 2 },
    { stage: "load_m1a3", label: "低雾 / 高风", mist: 1, air: 3 },
    { stage: "load_m2a1", label: "中雾 / 低风", mist: 2, air: 1 },
    { stage: "load_m2a2", label: "中雾 / 中风", mist: 2, air: 2 },
    { stage: "load_m2a3", label: "中雾 / 高风", mist: 2, air: 3 },
    { stage: "load_m3a1", label: "高雾 / 低风", mist: 3, air: 1 },
    { stage: "load_m3a2", label: "高雾 / 中风", mist: 3, air: 2 },
    { stage: "load_m3a3", label: "高雾 / 高风", mist: 3, air: 3 },
  ];

  const taggedLoad = points.filter((p) => p.stage?.startsWith("load_"));
  let activeDuctSegment: AutoTunePoint[] = taggedLoad;

  if (taggedLoad.length >= 20) {
    const seenStages = new Set<string>();
    for (const def of loadStages) {
      if (seenStages.has(def.stage)) continue;
      const slice = points.filter((p) => p.stage === def.stage);
      if (slice.length < 10) continue;
      seenStages.add(def.stage);
      const summary = summarizeOperatingWindow(
        slice,
        def.label,
        slice[0]?.mistLevel ?? def.mist,
        slice[0]?.airLevel ?? def.air,
        ambientC,
      );
      if (summary) operatingPoints.push(summary);
    }
  } else {
    // Untagged CSV fallback: extract active hot-therapy windows (fan >= 20% and target >= 30°C)
    const active = points.filter((p) => p.fan >= 20 && p.target >= 30);
    activeDuctSegment = active;
    if (active.length >= 20) {
      // Group contiguous segments by inferred air level
      const groups: Array<{ air: number; pts: AutoTunePoint[] }> = [];
      for (const p of active) {
        const air = p.airLevel ?? inferAirLevelFromFan(p.fan);
        const last = groups[groups.length - 1];
        if (last && last.air === air && p.time - last.pts[last.pts.length - 1].time <= 3) {
          last.pts.push(p);
        } else {
          groups.push({ air, pts: [p] });
        }
      }
      const names = ["关闭", "低档", "中档", "高档"];
      for (const g of groups) {
        if (g.pts.length < 15) continue;
        const duration = g.pts[g.pts.length - 1].time - g.pts[0].time;
        if (duration < 20) continue;
        const mist = g.pts[0].mistLevel ?? g.air;
        const summary = summarizeOperatingWindow(
          g.pts,
          `${names[mist] ?? mist}雾 / ${names[g.air] ?? g.air}风`,
          mist,
          g.air,
          ambientC,
        );
        if (summary) operatingPoints.push(summary);
      }
    }
  }

  if (activeDuctSegment.length < 20) {
    return { duct: null, operatingPoints };
  }

  // Fit PA5 -> PB11 first-order + dead-time dynamics via integral least squares:
  // T_out(t) - T_out(t0) = b * ∫ (T_pot(s - L2) - Tamb) ds - k2 * ∫ (T_out(s) - Tamb) ds
  const n = activeDuctSegment.length;
  const y0 = activeDuctSegment[0].outlet;
  const intOut = new Float64Array(n);
  for (let i = 1; i < n; i++) {
    const dt = activeDuctSegment[i].time - activeDuctSegment[i - 1].time;
    if (dt <= 0 || dt > 5) {
      intOut[i] = intOut[i - 1];
      continue;
    }
    const avg =
      0.5 * (activeDuctSegment[i - 1].outlet + activeDuctSegment[i].outlet) -
      ambientC;
    intOut[i] = intOut[i - 1] + avg * dt;
  }

  const meanEta =
    operatingPoints.length > 0
      ? operatingPoints.reduce((acc, o) => acc + o.efficiency, 0) /
        operatingPoints.length
      : 0.35;

  const intPot = new Float64Array(n);
  let best: { b: number; k2: number; L2: number; rmse: number } | null = null;
  for (let lagIdx = 1; lagIdx <= 45; lagIdx++) {
    const L2 = lagIdx * 1.0; // 1s .. 45s
    intPot[0] = 0;
    for (let i = 1; i < n; i++) {
      const dt = activeDuctSegment[i].time - activeDuctSegment[i - 1].time;
      if (dt <= 0 || dt > 5) {
        intPot[i] = intPot[i - 1];
        continue;
      }
      const p0 =
        interpolateAt(
          activeDuctSegment,
          activeDuctSegment[i - 1].time - L2,
          "kettle",
        ) - ambientC;
      const p1 =
        interpolateAt(
          activeDuctSegment,
          activeDuctSegment[i].time - L2,
          "kettle",
        ) - ambientC;
      intPot[i] = intPot[i - 1] + 0.5 * (p0 + p1) * dt;
    }

    let s11 = 0;
    let s12 = 0;
    let s22 = 0;
    let b1 = 0;
    let b2 = 0;
    for (let i = 1; i < n; i++) {
      const x1 = intPot[i];
      const x2 = -intOut[i];
      const y = activeDuctSegment[i].outlet - y0;
      s11 += x1 * x1;
      s12 += x1 * x2;
      s22 += x2 * x2;
      b1 += x1 * y;
      b2 += x2 * y;
    }

    const sol = solve2x2(s11, s12, s22, b1, b2);
    let b = 0;
    let k2 = 0;
    if (
      sol &&
      sol[0] > 0.0005 &&
      sol[1] >= 1 / 300 &&
      sol[1] <= 1 / 4 &&
      sol[0] / sol[1] >= 0.12 &&
      sol[0] / sol[1] <= 0.85
    ) {
      [b, k2] = sol;
    } else {
      // Constrained fit using steady-state efficiency meanEta
      let num = 0;
      let den = 0;
      for (let i = 1; i < n; i++) {
        const x = meanEta * intPot[i] - intOut[i];
        const y = activeDuctSegment[i].outlet - y0;
        num += x * y;
        den += x * x;
      }
      if (den <= 1e-6) continue;
      k2 = clamp(num / den, 1 / 300, 1 / 6);
      b = k2 * meanEta;
    }

    let sse = 0;
    for (let i = 1; i < n; i++) {
      const pred = y0 + b * intPot[i] - k2 * intOut[i];
      const err = activeDuctSegment[i].outlet - pred;
      sse += err * err;
    }
    const rmse = Math.sqrt(sse / (n - 1));
    if (!best || rmse < best.rmse) {
      best = { b, k2, L2, rmse };
    }
  }

  if (!best) {
    return {
      duct:
        operatingPoints.length > 0
          ? {
              ambientC: roundTo(ambientC, 1),
              gainEta: roundTo(meanEta, 3),
              tauSec: 18,
              deadTimeSec: 4,
              rmseC: 0,
              sampleCount: n,
            }
          : null,
      operatingPoints,
    };
  }

  const tauSec = clamp(1 / best.k2, 6, 300);
  const gainEta =
    operatingPoints.length > 0
      ? meanEta
      : clamp(best.b * tauSec, 0.12, 0.85);

  return {
    duct: {
      ambientC: roundTo(ambientC, 1),
      gainEta: roundTo(gainEta, 3),
      tauSec: roundTo(tauSec, 1),
      deadTimeSec: roundTo(best.L2, 1),
      rmseC: roundTo(best.rmse, 2),
      sampleCount: n,
    },
    operatingPoints,
  };
}

function solveLinearSystem(A: number[][], b: number[]): number[] | null {
  const n = b.length;
  const M = A.map((row, i) => [...row, b[i]]);
  for (let col = 0; col < n; col++) {
    let pivot = col;
    for (let r = col + 1; r < n; r++) {
      if (Math.abs(M[r][col]) > Math.abs(M[pivot][col])) pivot = r;
    }
    if (Math.abs(M[pivot][col]) < 1e-9) return null;
    if (pivot !== col) {
      const tmp = M[col];
      M[col] = M[pivot];
      M[pivot] = tmp;
    }
    const div = M[col][col];
    for (let c = col; c <= n; c++) M[col][c] /= div;
    for (let r = 0; r < n; r++) {
      if (r === col) continue;
      const factor = M[r][col];
      for (let c = col; c <= n; c++) M[r][c] -= factor * M[col][c];
    }
  }
  return M.map((row) => row[n]);
}

function fitSurfaceCoefficients(
  samples: Array<{ u: number; v: number; y: number }>,
): { mode: "bilinear4" | "planar" | "diagonal" | "single"; evalAt: (u: number, v: number) => number } {
  if (samples.length === 1) {
    const y0 = samples[0].y;
    return { mode: "single", evalAt: () => y0 };
  }

  // Try 4-parameter bilinear surface: y = c0 + cm*u + ca*v + cma*(u*v)
  const buildNormal = (feats: (s: { u: number; v: number }) => number[]) => {
    const k = feats(samples[0]).length;
    const xtx = Array.from({ length: k }, () => Array(k).fill(0));
    const xty = Array(k).fill(0);
    for (const s of samples) {
      const f = feats(s);
      for (let i = 0; i < k; i++) {
        xty[i] += f[i] * s.y;
        for (let j = 0; j < k; j++) xtx[i][j] += f[i] * f[j];
      }
    }
    return solveLinearSystem(xtx, xty);
  };

  if (samples.length >= 4) {
    const beta4 = buildNormal((s) => [1, s.u, s.v, s.u * s.v]);
    if (beta4) {
      return {
        mode: "bilinear4",
        evalAt: (u, v) => beta4[0] + beta4[1] * u + beta4[2] * v + beta4[3] * u * v,
      };
    }
  }

  if (samples.length >= 3) {
    const beta3 = buildNormal((s) => [1, s.u, s.v]);
    if (beta3) {
      return {
        mode: "planar",
        evalAt: (u, v) => beta3[0] + beta3[1] * u + beta3[2] * v,
      };
    }
  }

  // Collinear (diagonal low/mid/high) fallback: fit slope vs d = (u+v)/2 and split 68% mist / 32% air
  const meanD = samples.reduce((acc, s) => acc + 0.5 * (s.u + s.v), 0) / samples.length;
  const meanY = samples.reduce((acc, s) => acc + s.y, 0) / samples.length;
  let num = 0;
  let den = 0;
  for (const s of samples) {
    const d = 0.5 * (s.u + s.v) - meanD;
    num += d * (s.y - meanY);
    den += d * d;
  }
  const slope = den > 1e-6 ? num / den : 0;
  const intercept = meanY - slope * meanD;
  return {
    mode: "diagonal",
    evalAt: (u, v) => intercept + slope * (0.68 * u + 0.32 * v),
  };
}

/**
 * Fit the complete 3×3 physical transfer-efficiency η[mist][air] and conservative holding-power
 * feedforward table from 4-corner (or diagonal/arbitrary) operating points.
 */
export function fitThermalMap3x3(
  operatingPoints: OperatingPointSummary[],
  ambientC: number,
): ThermalMap3x3 | null {
  const valid = operatingPoints.filter(
    (o) => o.mistLevel >= 1 && o.mistLevel <= 3 && o.airLevel >= 1 && o.airLevel <= 3,
  );
  if (!valid.length) return null;

  const etaSamples = valid.map((o) => ({
    u: o.mistLevel - 2,
    v: o.airLevel - 2,
    y: o.efficiency * 1000,
  }));
  const pwrSamples = valid.map((o) => ({
    u: o.mistLevel - 2,
    v: o.airLevel - 2,
    // Keep feedforward power conservative (~85% of steady requirement) so inner PI stays positively active.
    y: o.requiredPowerFor42Pct * 10 * 0.85,
  }));

  const etaFit = fitSurfaceCoefficients(etaSamples);
  const pwrFit = fitSurfaceCoefficients(pwrSamples);

  const etaPermille: number[][] = [];
  const powerFfPermille: number[][] = [];
  const potFor42C: number[][] = [];
  const measuredMask: boolean[][] = [];

  for (let m = 0; m < 3; m++) {
    etaPermille[m] = [];
    powerFfPermille[m] = [];
    potFor42C[m] = [];
    measuredMask[m] = [];
    for (let a = 0; a < 3; a++) {
      const u = m - 1;
      const v = a - 1;
      const direct = valid.find((o) => o.mistLevel === m + 1 && o.airLevel === a + 1);
      measuredMask[m][a] = !!direct;
      const rawEta = etaFit.evalAt(u, v);
      const rawPwr = pwrFit.evalAt(u, v);
      const etaVal = Math.round(clamp(rawEta, 250, 620));
      const pwrVal = Math.round(clamp(rawPwr, 25, 250));
      etaPermille[m][a] = etaVal;
      powerFfPermille[m][a] = pwrVal;
      potFor42C[m][a] = roundTo(
        clamp(ambientC + ((42 - ambientC) * 1000) / etaVal, 45, 92),
        1,
      );
    }
  }

  const maxPowerRequiredPct = roundTo(
    Math.max(
      ...valid.map((o) => o.requiredPowerFor42Pct),
      ...powerFfPermille.flat().map((p) => p / 8.5),
    ),
    1,
  );

  return {
    etaPermille,
    powerFfPermille,
    potFor42C,
    measuredMask,
    fitMode: etaFit.mode,
    etaRefPermille: etaPermille[1][1],
    ambientC: roundTo(ambientC, 1),
    maxPowerRequiredPct,
  };
}

/**
 * Derive firmware feedforward constants (`APP_HEAT_FF_POT_*` & `APP_HEAT_FF_POWER_*`)
 * from measured steady-state operating points.
 */
export function computeFeedforward(
  operatingPoints: OperatingPointSummary[],
): FeedforwardRecommendation | null {
  if (!operatingPoints.length) return null;

  const byLevel = (lvl: number) =>
    operatingPoints.find((o) => o.mistLevel === lvl && o.airLevel === lvl);
  const low = byLevel(1);
  const mid = byLevel(2) ?? operatingPoints[Math.floor(operatingPoints.length / 2)];
  const high = byLevel(3);

  // Anchor pot_ff(target=42°C) = 420 + baseOffset + mistOffset + airOffset.
  // Split total load offset ~60% mist (evaporative latent heat) / ~40% air (convective airflow).
  const midPot = mid.requiredPotFor42C;
  const lowPot = low ? low.requiredPotFor42C : Math.max(52, midPot - 6.5);
  const highPot = high ? high.requiredPotFor42C : Math.min(87, midPot + 7.0);

  const baseOffsetC = clamp(lowPot - 42 - 6.0, 10, 35);
  const lowDeltaC = Math.max(2, lowPot - 42 - baseOffsetC);
  const midDeltaC = Math.max(lowDeltaC + 2, midPot - 42 - baseOffsetC);
  const highDeltaC = Math.max(midDeltaC + 2, highPot - 42 - baseOffsetC);

  const midPwr = mid.requiredPowerFor42Pct;
  const lowPwr = low ? low.requiredPowerFor42Pct : Math.max(4, midPwr * 0.72);
  const highPwr = high ? high.requiredPowerFor42Pct : midPwr * 1.28;

  // Keep feedforward power conservative (~85% of steady requirement) so inner PI never overshoots.
  const basePwr = clamp(lowPwr * 0.35, 2, 10);
  const lowPwrDelta = Math.max(1, lowPwr * 0.85 - basePwr);
  const midPwrDelta = Math.max(lowPwrDelta + 1, midPwr * 0.85 - basePwr);
  const highPwrDelta = Math.max(midPwrDelta + 1, highPwr * 0.85 - basePwr);

  const peakPowerNeeded = Math.max(
    ...operatingPoints.map((o) => o.requiredPowerFor42Pct),
    highPwr,
  );
  const powerHeadroomWarning =
    peakPowerNeeded > 18 || operatingPoints.some((o) => o.powerSaturated);
  const recommendedMaxOutputPermille = clamp(
    Math.ceil((peakPowerNeeded * 1.35) / 5) * 50,
    200,
    600,
  );

  return {
    potBaseOffsetDeciC: Math.round(baseOffsetC * 10),
    potMistLowDeciC: Math.round(lowDeltaC * 0.6 * 10),
    potMistMidDeciC: Math.round(midDeltaC * 0.6 * 10),
    potMistHighDeciC: Math.round(highDeltaC * 0.6 * 10),
    potAirLowDeciC: Math.round(lowDeltaC * 0.4 * 10),
    potAirMidDeciC: Math.round(midDeltaC * 0.4 * 10),
    potAirHighDeciC: Math.round(highDeltaC * 0.4 * 10),
    powerBasePermille: Math.round(basePwr * 10),
    powerMistLowPermille: Math.round(lowPwrDelta * 0.65 * 10),
    powerMistMidPermille: Math.round(midPwrDelta * 0.65 * 10),
    powerMistHighPermille: Math.round(highPwrDelta * 0.65 * 10),
    powerAirLowPermille: Math.round(lowPwrDelta * 0.35 * 10),
    powerAirMidPermille: Math.round(midPwrDelta * 0.35 * 10),
    powerAirHighPermille: Math.round(highPwrDelta * 0.35 * 10),
    recommendedMaxOutputPermille,
    powerHeadroomWarning,
  };
}

/**
 * Run complete two-stage identification on captured points.
 */
export function identifyThermalSystem(
  points: AutoTunePoint[],
): IdentificationResult {
  const warnings: string[] = [];
  const notes: string[] = [];
  if (points.length < 15) {
    return {
      ambientC: 25,
      pot: null,
      duct: null,
      operatingPoints: [],
      feedforward: null,
      thermalMap: null,
      warnings: ["有效采样点不足（至少需要 15 个点）"],
      notes,
    };
  }

  const early = points.slice(0, Math.min(20, points.length));
  const ambientC = clamp(
    Math.min(
      median(early.map((p) => p.outlet)),
      median(early.map((p) => p.kettle)),
    ),
    15,
    38,
  );

  const pot = identifyPotModel(points, ambientC);
  if (!pot) {
    warnings.push(
      "未检测到明显的干锅无风阶跃段（维护模式加热升温），内环将按保守默认值估算。",
    );
  } else {
    notes.push(
      `干锅模型：升温斜率 ${(pot.slopePerPct * 100).toFixed(2)} °C/(s·100%) · 时间常数 τ1=${pot.tauSec}s · 滞后 L1=${pot.deadTimeSec}s · 拟合误差 ${pot.rmseC}°C`,
    );
  }

  const { duct, operatingPoints } = identifyDuctAndLoad(points, ambientC);
  if (!duct) {
    warnings.push(
      "未检测到足够的热雾稳态段（PB11 出口响应），外环与前馈将使用保守默认值。",
    );
  } else {
    notes.push(
      `气道模型：换热效率 η=${duct.gainEta.toFixed(3)} °C/°C · 时间常数 τ2=${duct.tauSec}s · 滞后 L2=${duct.deadTimeSec}s · 拟合误差 ${duct.rmseC}°C`,
    );
  }

  const feedforward = computeFeedforward(operatingPoints);
  const thermalMap = fitThermalMap3x3(operatingPoints, ambientC);
  if (thermalMap) {
    const modeLabel =
      thermalMap.fitMode === "bilinear4"
        ? "4 角双线性精确拟合（含雾×风交叉项）"
        : thermalMap.fitMode === "planar"
          ? "3 点平面拟合"
          : thermalMap.fitMode === "diagonal"
            ? "对角线推算（建议跑 4 角标定以精确覆盖非对角档位）"
            : "单点外推";
    notes.push(
      `3×3 物理热控矩阵：${modeLabel} · 中心效率 η_ref=${thermalMap.etaRefPermille}‰ · 最高预测稳态功率 ${thermalMap.maxPowerRequiredPct}%`,
    );
  }
  if (feedforward?.powerHeadroomWarning) {
    warnings.push(
      `高雾/高风档下预测稳态功率偏高，建议将 app_config.h 中 APP_HEAT_PID_OUTPUT_MAX_PERMILLE 提高至 ${feedforward.recommendedMaxOutputPermille}‰（${(feedforward.recommendedMaxOutputPermille / 10).toFixed(0)}%）。`,
    );
  }

  return {
    ambientC: roundTo(ambientC, 1),
    pot,
    duct,
    operatingPoints,
    feedforward,
    thermalMap,
    warnings,
    notes,
  };
}

/**
 * Compute Skogestad SIMC Cascade PID parameters from the identified models.
 * Default style `fast_no_overshoot` pairs a fast inner pot loop with critically damped
 * outer braking (high measurement-derivative Kd) for shortest rise time with <= 0.2C overshoot.
 */
export function computeCascadePid(
  id: IdentificationResult,
  style: TuningStyle = "fast_no_overshoot",
): CascadePidRecommendation {
  const innerFactor =
    style === "fast_no_overshoot" ? 0.78 : style === "conservative" ? 1.35 : 1.0;
  const outerFactor =
    style === "fast_no_overshoot" ? 0.82 : style === "conservative" ? 1.35 : 1.0;
  const brakeBoost =
    style === "fast_no_overshoot" ? 1.55 : style === "conservative" ? 1.15 : 1.0;

  // 1. Inner pot PI (PA5 -> TRIAC ‰, 200ms period)
  let innerKp = style === "fast_no_overshoot" ? 9.5 : 8.0;
  let innerKi = style === "fast_no_overshoot" ? 0.2 : 0.15;
  let innerClosedLoopSec = 10.0 * innerFactor;

  if (id.pot) {
    const L1 = Math.max(0.5, id.pot.deadTimeSec);
    const tau1 = id.pot.tauSec;
    const aUp = id.pot.slopePerPct;
    const tauC1 = Math.max(1.8 * L1, 9.5) * innerFactor;
    innerClosedLoopSec = tauC1;

    // SIMC: Kp = 1 / (a_up * (tau_c1 + L1)), Ti = min(tau1, 4 * (tau_c1 + L1))
    const rawKp = 1 / (aUp * (tauC1 + L1));
    const ti1 = Math.min(tau1, 4 * (tauC1 + L1));
    innerKp = clamp(rawKp, 1.5, 35.0);
    innerKi = clamp(innerKp / Math.max(10, ti1), 0.03, 1.5);
  }

  // 2. Outer outlet PID (PB11 -> ΔT_pot, 2000ms period)
  let outerKp = style === "fast_no_overshoot" ? 2.8 : 2.5;
  let outerKi = style === "fast_no_overshoot" ? 0.12 : 0.12;
  let outerKd = style === "fast_no_overshoot" ? 3.8 : 2.8;
  let outerClosedLoopSec = 24.0 * outerFactor;

  if (id.duct) {
    const K2 = Math.max(0.12, id.duct.gainEta);
    const tau2 = id.duct.tauSec;
    const L2 = Math.max(1.0, id.duct.deadTimeSec);
    // Cascade inner closed-loop dynamics act as effective additional lag for outer loop
    const lEff = L2 + 0.65 * innerClosedLoopSec;
    const tauEff = tau2 + 0.35 * innerClosedLoopSec;
    const tauC2 = Math.max(1.7 * lEff, 20.0) * outerFactor;
    outerClosedLoopSec = tauC2;

    const rawKp = tauEff / (K2 * (tauC2 + lEff));
    // Keep outer Ti calm so fast-rise never builds excess integral windup
    const ti2 = Math.min(tauEff * 1.6, 4.5 * (tauC2 + lEff));
    outerKp = clamp(rawKp, 0.5, 12.0);
    outerKi = clamp(outerKp / Math.max(18, ti2), 0.02, 0.6);
    // Critically-damped rising-edge braking Kd (works with firmware 2.5x rising brake)
    const td = clamp(0.32 * lEff, 0.6, 3.0) * brakeBoost;
    outerKd = clamp(outerKp * td * 0.55, 0.5, 4.8);
  }

  return {
    style,
    heat: {
      kp: roundTo(outerKp, 3),
      ki: roundTo(outerKi, 3),
      kd: roundTo(outerKd, 3),
      i_limit_permille: 180,
    },
    preheat: {
      kp: roundTo(innerKp, 3),
      ki: roundTo(innerKi, 3),
      kd: 0,
      i_limit_permille: 350,
    },
    fan: {
      kp: 4,
      ki: 0,
      kd: 0,
      i_limit_permille: 50,
    },
    innerClosedLoopSec: roundTo(innerClosedLoopSec, 1),
    outerClosedLoopSec: roundTo(outerClosedLoopSec, 1),
  };
}

/**
 * Format ready-to-paste `include/nebulizer/app_config.h` C macros from tuning results.
 */
export function formatAppConfigSnippet(
  id: IdentificationResult,
  pid: CascadePidRecommendation,
): string {
  const lines: string[] = [
    "/* === Auto-Tune 辨识生成参数（可直接覆盖 include/nebulizer/app_config.h 对应宏） === */",
    `#define APP_HEAT_PID_KP_DEFAULT_MILLI           ${Math.round(pid.heat.kp * 1000)}`,
    `#define APP_HEAT_PID_KI_DEFAULT_MILLI           ${Math.round(pid.heat.ki * 1000)}`,
    `#define APP_HEAT_PID_KD_DEFAULT_MILLI           ${Math.round(pid.heat.kd * 1000)}`,
    `#define APP_HEAT_PID_I_LIMIT_DEFAULT            ${pid.heat.i_limit_permille}`,
    "",
    `#define APP_HEAT_INNER_PID_KP_DEFAULT_MILLI     ${Math.round(pid.preheat.kp * 1000)}`,
    `#define APP_HEAT_INNER_PID_KI_DEFAULT_MILLI     ${Math.round(pid.preheat.ki * 1000)}`,
    `#define APP_HEAT_INNER_PID_KD_DEFAULT_MILLI     ${Math.round(pid.preheat.kd * 1000)}`,
    `#define APP_HEAT_INNER_PID_I_LIMIT_DEFAULT      ${pid.preheat.i_limit_permille}`,
  ];
  if (id.thermalMap) {
    const tm = id.thermalMap;
    const fmtRow = (row: number[]) =>
      row.map((v) => `${v}U`.padStart(4)).join(", ");
    lines.push(
      "",
      `/* === 3×3 物理传热效率与维持功率矩阵（${tm.fitMode === "bilinear4" ? "4 角双线性精确拟合" : "拟合推算"}，可直接替换 app_config.h 同名宏） === */`,
      `#define APP_HEAT_ETA_REF_PERMILLE               ${tm.etaRefPermille}U`,
      `#define APP_HEAT_ETA_MAP_DEFAULT_INIT { \\`,
      `\t{ ${fmtRow(tm.etaPermille[0])} }, /* 低雾: 低风 / 中风 / 高风 */ \\`,
      `\t{ ${fmtRow(tm.etaPermille[1])} }, /* 中雾: 低风 / 中风 / 高风 */ \\`,
      `\t{ ${fmtRow(tm.etaPermille[2])} }, /* 高雾: 低风 / 中风 / 高风 */ \\`,
      `}`,
      "",
      `#define APP_HEAT_POWER_FF_MAP_DEFAULT_INIT { \\`,
      `\t{ ${fmtRow(tm.powerFfPermille[0])} }, /* 低雾: 低风 / 中风 / 高风 */ \\`,
      `\t{ ${fmtRow(tm.powerFfPermille[1])} }, /* 中雾: 低风 / 中风 / 高风 */ \\`,
      `\t{ ${fmtRow(tm.powerFfPermille[2])} }, /* 高雾: 低风 / 中风 / 高风 */ \\`,
      `}`,
    );
  }
  if (id.feedforward) {
    const ff = id.feedforward;
    lines.push(
      "",
      `#define APP_HEAT_PID_OUTPUT_MAX_PERMILLE        ${ff.recommendedMaxOutputPermille}U`,
      `/* 兼容参考偏移量：APP_HEAT_FF_POT_MIST_HIGH_DECI_C=${ff.potMistHighDeciC}, APP_HEAT_FF_POT_AIR_HIGH_DECI_C=${ff.potAirHighDeciC} */`,
    );
  }
  return lines.join("\n");
}

/**
 * Smart steady-state detector for slow or fast thermal plants:
 * returns true once the trailing `windowSec` (default 20 s) has >= 15 samples
 * and both PB11 and PA5 peak-to-peak drift stay within tight steady bands.
 */
export function isStageSettled(
  points: AutoTunePoint[],
  stage: string,
  windowSec = 20,
  outletBandC = 0.3,
  potBandC = 0.8,
): boolean {
  const stagePts = points.filter((p) => p.stage === stage);
  if (stagePts.length < 15) return false;
  const tEnd = stagePts[stagePts.length - 1].time;
  const tStart = stagePts[0].time;
  if (tEnd - tStart < windowSec + 15) return false;
  const tail = stagePts.filter((p) => p.time >= tEnd - windowSec);
  if (tail.length < 10) return false;

  let minOut = Infinity;
  let maxOut = -Infinity;
  let minPot = Infinity;
  let maxPot = -Infinity;
  for (const p of tail) {
    if (p.outlet < minOut) minOut = p.outlet;
    if (p.outlet > maxOut) maxOut = p.outlet;
    if (p.kettle < minPot) minPot = p.kettle;
    if (p.kettle > maxPot) maxPot = p.kettle;
  }
  return maxOut - minOut <= outletBandC && maxPot - minPot <= potBandC;
}
