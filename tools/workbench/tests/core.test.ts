import { describe, it, expect } from "vitest";
import {
  SampleBuffer,
  samplesCsv,
  parseSamplesCsv,
} from "../packages/core/src/index";
import {
  findNearestBufferSample,
  computeTwoPointStats,
  formatDurationSec,
} from "../packages/charts/src/measure";
import { layoutCurveLabels, type CurvePolyline } from "../packages/charts/src/labels";
import {
  configCommands,
  pidCommand,
  pidGroups,
  defaultParams,
  formatDeviceEvent,
  faultActionHint,
  inferPauseHint,
  mistFaultLabel,
  type Snapshot,
} from "../src/projects/nebulizer";
import {
  identifyThermalSystem,
  computeCascadePid,
  fitThermalMap3x3,
  formatAppConfigSnippet,
  isStageSettled,
  type AutoTunePoint,
} from "../src/projects/nebulizer/autotune";
import {
  analyzeFanBlockage,
  fanBlockageCsv,
  parseFanBlockageCsv,
  type FanSamplePoint,
} from "../src/projects/nebulizer/fanBlockage";
describe("generic sample buffer", () => {
  it("retains ordered history when the ring wraps", () => {
    const b = new SampleBuffer(3);
    for (let i = 0; i < 5; i++) b.push({ time: i, values: { x: i } });
    expect([...b].map((s) => s.time)).toEqual([2, 3, 4]);
    expect(b.at(-1)).toBeUndefined();
    b.clear();
    expect(b.length).toBe(0);
  });
  it("preserves narrow spikes when downsampling", () => {
    const b = new SampleBuffer(10000);
    for (let i = 0; i < 10000; i++)
      b.push({
        time: i,
        values: { x: i === 4731 ? 999 : i === 6789 ? -999 : 0 },
      });
    const points = b.visible(0, 9999, ["x"], 100);
    expect(points.length).toBeLessThanOrEqual(110);
    expect(points.some((p) => p.values.x === 999)).toBe(true);
    expect(points.some((p) => p.values.x === -999)).toBe(true);
  });
  it("restricts samples to the viewport plus boundary neighbours", () => {
    const b = new SampleBuffer();
    for (let i = 0; i < 100; i++) b.push({ time: i, values: { x: i } });
    const values = b.visible(20, 25, ["x"]);
    expect(values[0].time).toBe(19);
    expect(values.at(-1)!.time).toBe(26);
  });
  it("exports declared channels and quotes CSV labels", () => {
    expect(
      samplesCsv(
        [{ time: 1, values: { x: 3 } }],
        [{ id: "x", label: "a,b", unit: "V", color: "red" }],
      ),
    ).toBe('time_s,"a,b (V)"\r\n1,3');
  });
  it("round-trips UTF-8 BOM CSV exports and rejects malformed input", () => {
    const ch = [
      { id: "a", label: "Outlet", unit: "°C", color: "#000" },
      { id: "b", label: "Heat", unit: "%", color: "#111" },
    ];
    const csv =
      "\uFEFF" +
      samplesCsv(
        [
          { time: 0.5, values: { a: 36.2, b: 20 } },
          { time: 1.0, values: { a: 37.1, b: 18.5 } },
        ],
        ch,
      ) +
      "\r\n";
    const parsed = parseSamplesCsv(csv, ch);
    expect(parsed.length).toBe(2);
    expect(parsed.at(0)).toEqual({ time: 0.5, values: { a: 36.2, b: 20 } });
    expect(parsed.at(1)).toEqual({ time: 1.0, values: { a: 37.1, b: 18.5 } });
    expect(() => parseSamplesCsv("wrong,header\r\n1,2,3", ch)).toThrow();
    expect(() =>
      parseSamplesCsv(
        samplesCsv(
          [
            { time: 2, values: { a: 1, b: 2 } },
            { time: 1, values: { a: 1, b: 2 } },
          ],
          ch,
        ),
        ch,
      ),
    ).toThrow();
  });
});
describe("Nebulizer adapter", () => {
  it("disables keep-warm before applying a configuration", () => {
    const commands = configCommands({
      ...defaultParams,
      keep_warm_enabled: true,
    });
    expect(commands[0]).toEqual({ command: 0x15, payload: [0] });
    expect(commands.at(-1)).toEqual({ command: 0x15, payload: [1] });
    expect(commands.find((c) => c.command === 0x11)!.payload).toEqual([164, 1]);
  });
  it("skips keep-warm pre-clear and mode command during active session updates", () => {
    const commands = configCommands(defaultParams, { activeSession: true });
    expect(commands.map((c) => c.command)).toEqual([0x11, 0x12, 0x13, 0x14, 0x15]);
  });
  it("formats device events and mist fault codes into readable labels", () => {
    expect(formatDeviceEvent({ type: 1, code: 2, uptime_ms: 1500 })).toContain(
      "正式治疗开始",
    );
    expect(formatDeviceEvent({ type: 2, code: 6 })).toContain("温度传感器未连接");
    expect(formatDeviceEvent({ type: 2, code: 8 })).toContain("过温");
    expect(formatDeviceEvent({ type: 2, code: 18 })).toContain("出雾口堵塞");
    expect(formatDeviceEvent({ type: 2, code: 19 })).toContain("风机停转/断线");
    expect(formatDeviceEvent({ type: 1, code: 6 })).toContain("治疗已暂停");
    expect(formatDeviceEvent({ type: 1, code: 7 })).toContain("治疗已恢复");
    expect(formatDeviceEvent({ type: 3, code: 0xe1 })).toContain("释放控制权");
    expect(formatDeviceEvent({ type: 4, code: 3 })).toContain("磁铁盖打开");
    expect(mistFaultLabel(0)).toBe("正常");
    expect(mistFaultLabel(9)).toBe("缺水");
    const mockRuntime = {
      state: 6,
      fault: 6,
      heartbeat: 1,
      cover: 1,
      mist_fault: 0,
      temperatures: [-400, 250, 250, 260],
    } as unknown as Snapshot["runtime"];
    expect(faultActionHint(mockRuntime)).toContain("PB11 出口温度");
    expect(faultActionHint(mockRuntime)).toContain("禁止治疗");
    expect(inferPauseHint(mockRuntime, 5)).toContain("释放控制权");
    expect(inferPauseHint({ ...mockRuntime, heartbeat: 0 }, null)).toContain("心跳超时");
  });
  it("encodes signed-width PID fields and validates limits", () => {
    const heat = pidGroups.find((g) => g.id === "heat")!;
    const inner = pidGroups.find((g) => g.id === "preheat")!;
    const fan = pidGroups.find((g) => g.id === "fan")!;
    const encoded = pidCommand(heat, defaultParams);
    expect(encoded.command).toBe(0x29);
    expect(
      new DataView(Uint8Array.from(encoded.payload).buffer).getInt32(0, true),
    ).toBe(1600);
    const innerEncoded = pidCommand(inner, defaultParams);
    expect(innerEncoded.command).toBe(0x34);
    expect(
      new DataView(Uint8Array.from(innerEncoded.payload).buffer).getInt32(
        0,
        true,
      ),
    ).toBe(2400);
    expect(() =>
      pidCommand(fan, { ...defaultParams, fan_kp: 21 }),
    ).toThrow();
  });
});

describe("Cascade thermal system identification & Auto-Tune", () => {
  it("recovers pot FOPDT, duct dynamics, feedforward table, and fast_no_overshoot SIMC PIDs", () => {
    const pts: AutoTunePoint[] = [];
    const amb = 24;
    const trueA = 0.032; // °C/(s * %) -> at 20%, +0.64 °C/s
    const trueTau1 = 160;
    const trueL1 = 2.0;
    let tPot = amb;
    let tOut = amb;
    const uHist: number[] = [];
    const dt = 0.5;

    // Phase 1: Dry pot step heat (20% for 90s) + cool-down (0% for 50s)
    for (let k = 0; k < 280; k++) {
      const t = k * dt;
      const u = k >= 4 && k < 184 ? 20 : 0;
      uHist.push(u);
      const lagSteps = Math.round(trueL1 / dt);
      const uDelayed = k >= lagSteps ? uHist[k - lagSteps] : 0;
      tPot += (trueA * uDelayed - (tPot - amb) / trueTau1) * dt;
      pts.push({
        time: t,
        outlet: amb + 0.05 * (tPot - amb),
        kettle: tPot,
        target: 0,
        heat: u,
        fan: 0,
        stage: u > 0 ? "pot_heat" : "pot_cool",
      });
    }

    // Phase 2: 3 operating levels (low / mid / high) at target 42°C
    const levels = [
      { stage: "load_low", mist: 1, air: 1, potEq: 70, eta: 0.39, uEq: 9, fan: 30 },
      { stage: "load_mid", mist: 2, air: 2, potEq: 78, eta: 0.33, uEq: 13, fan: 35 },
      { stage: "load_high", mist: 3, air: 3, potEq: 86, eta: 0.29, uEq: 18.5, fan: 40 },
    ];
    let tCursor = pts[pts.length - 1].time + dt;
    const potHist: number[] = [];
    const trueTau2 = 14;
    const trueL2 = 3.0;
    for (const lv of levels) {
      for (let k = 0; k < 160; k++) {
        tPot += ((lv.potEq - tPot) / 10) * dt;
        potHist.push(tPot);
        const lagIdx = Math.max(0, potHist.length - 1 - Math.round(trueL2 / dt));
        const tOutEq = amb + lv.eta * (potHist[lagIdx] - amb);
        tOut += ((tOutEq - tOut) / trueTau2) * dt;
        pts.push({
          time: tCursor,
          outlet: tOut,
          kettle: tPot,
          target: 42,
          heat: lv.uEq,
          fan: lv.fan,
          mistLevel: lv.mist,
          airLevel: lv.air,
          stage: lv.stage,
        });
        tCursor += dt;
      }
    }

    const id = identifyThermalSystem(pts);
    expect(id.pot).not.toBeNull();
    expect(id.pot!.slopePerPct).toBeGreaterThan(0.025);
    expect(id.pot!.slopePerPct).toBeLessThan(0.039);
    expect(id.pot!.deadTimeSec).toBeGreaterThanOrEqual(1.0);
    expect(id.pot!.deadTimeSec).toBeLessThanOrEqual(3.5);
    expect(id.pot!.rmseC).toBeLessThan(0.8);

    expect(id.duct).not.toBeNull();
    expect(id.operatingPoints.length).toBe(3);
    expect(id.feedforward).not.toBeNull();
    expect(id.feedforward!.potMistHighDeciC).toBeGreaterThan(
      id.feedforward!.potMistLowDeciC,
    );
    expect(id.feedforward!.powerHeadroomWarning).toBe(true);
    expect(id.feedforward!.recommendedMaxOutputPermille).toBeGreaterThanOrEqual(250);

    const fastPid = computeCascadePid(id, "fast_no_overshoot");
    const calmPid = computeCascadePid(id, "conservative");
    expect(fastPid.preheat.kp).toBeGreaterThan(calmPid.preheat.kp);
    expect(fastPid.heat.kp).toBeGreaterThan(calmPid.heat.kp);
    expect(fastPid.heat.kd).toBeGreaterThan(calmPid.heat.kd);

    // Every generated PID must pass strict firmware wire validation
    const heat = pidGroups.find((g) => g.id === "heat")!;
    const inner = pidGroups.find((g) => g.id === "preheat")!;
    const fan = pidGroups.find((g) => g.id === "fan")!;
    const candidateParams = {
      ...defaultParams,
      kp: fastPid.heat.kp,
      ki: fastPid.heat.ki,
      kd: fastPid.heat.kd,
      i_limit_permille: fastPid.heat.i_limit_permille,
      preheat_kp: fastPid.preheat.kp,
      preheat_ki: fastPid.preheat.ki,
      preheat_kd: fastPid.preheat.kd,
      preheat_i_limit_permille: fastPid.preheat.i_limit_permille,
      fan_kp: fastPid.fan.kp,
      fan_ki: fastPid.fan.ki,
      fan_kd: fastPid.fan.kd,
      fan_i_limit_permille: fastPid.fan.i_limit_permille,
    };
    expect(pidCommand(heat, candidateParams).command).toBe(0x29);
    expect(pidCommand(inner, candidateParams).command).toBe(0x34);
    expect(pidCommand(fan, candidateParams).command).toBe(0x32);

    const snippet = formatAppConfigSnippet(id, fastPid);
    expect(snippet).toContain("APP_HEAT_ETA_MAP_DEFAULT_INIT");
    expect(snippet).toContain("APP_HEAT_POWER_FF_MAP_DEFAULT_INIT");
    expect(snippet).toContain("APP_HEAT_PID_OUTPUT_MAX_PERMILLE");
  });

  it("fits all 9 (mist x air) modes cleanly from 4 corners via exact bilinear regression", () => {
    // Ground-truth surface with cross-coupling: eta = 420 - 25*u - 12*v - 6*u*v
    const corners = [
      { label: "低雾/低风", mistLevel: 1, airLevel: 1, eta: 0.451, pwr: 5.5 },
      { label: "低雾/高风", mistLevel: 1, airLevel: 3, eta: 0.439, pwr: 7.2 },
      { label: "高雾/低风", mistLevel: 3, airLevel: 1, eta: 0.413, pwr: 8.8 },
      { label: "高雾/高风", mistLevel: 3, airLevel: 3, eta: 0.377, pwr: 11.4 },
    ];
    const ops = corners.map((c) => ({
      label: c.label,
      mistLevel: c.mistLevel,
      airLevel: c.airLevel,
      targetC: 42,
      steadyOutletC: 42,
      steadyPotC: 24 + 18 / c.eta,
      steadyHeatPct: c.pwr,
      steadyFanPct: c.airLevel === 1 ? 30 : 40,
      efficiency: c.eta,
      requiredPotFor42C: 24 + 18 / c.eta,
      requiredPowerFor42Pct: c.pwr,
      powerSaturated: false,
    }));
    const tm = fitThermalMap3x3(ops, 24)!;
    expect(tm.fitMode).toBe("bilinear4");
    expect(tm.etaPermille[0][0]).toBe(451);
    expect(tm.etaPermille[0][2]).toBe(439);
    expect(tm.etaPermille[2][0]).toBe(413);
    expect(tm.etaPermille[2][2]).toBe(377);
    // Center cell (u=0, v=0) must recover exact mean = 420!
    expect(tm.etaPermille[1][1]).toBe(420);
    // Edge midpoints: (low mist, mid air) = (451+439)/2 = 445; (high mist, mid air) = (413+377)/2 = 395
    expect(tm.etaPermille[0][1]).toBe(445);
    expect(tm.etaPermille[2][1]).toBe(395);
    expect(tm.measuredMask[0][0]).toBe(true);
    expect(tm.measuredMask[1][1]).toBe(false);
  });

  it("also auto-segments untagged raw CSV samples without explicit stage labels", () => {
    const pts: AutoTunePoint[] = [];
    const amb = 25;
    let tPot = amb;
    for (let k = 0; k < 160; k++) {
      const t = k * 0.5;
      const u = k >= 4 && k < 100 ? 25 : 0;
      tPot += (0.028 * u - (tPot - amb) / 180) * 0.5;
      pts.push({ time: t, outlet: amb, kettle: tPot, target: 0, heat: u, fan: 0 });
    }
    const id = identifyThermalSystem(pts);
    expect(id.pot).not.toBeNull();
    expect(id.pot!.slopePerPct).toBeGreaterThan(0.02);
    expect(id.pot!.slopePerPct).toBeLessThan(0.036);
  });

  it("handles slow 5-minute thermal plants and detects steady-state settlement accurately", () => {
    const pts: AutoTunePoint[] = [];
    const amb = 24;
    let tPot = amb;
    let tOut = amb;
    // Slow pot: 35% power heats at 0.35 °C/s -> reaches 75°C in ~150s, tau1=420s
    for (let k = 0; k < 210; k++) {
      const t = k;
      const u = k >= 2 && k < 160 ? 35 : 0;
      tPot += 0.01 * u - (tPot - amb) / 420;
      pts.push({
        time: t,
        outlet: amb + 0.04 * (tPot - amb),
        kettle: tPot,
        target: 0,
        heat: u,
        fan: 0,
        stage: u > 0 ? "pot_heat" : "pot_cool",
      });
    }
    // Slow duct (tau2 = 110s, L2 = 15s) across mid & high levels
    let tCursor = 210;
    const potHist: number[] = [];
    for (const lv of [
      { stage: "load_mid", mist: 2, air: 2, potEq: 79, eta: 0.33, uEq: 14, fan: 35 },
      { stage: "load_high", mist: 3, air: 3, potEq: 87, eta: 0.29, uEq: 21, fan: 40 },
    ]) {
      for (let k = 0; k < 220; k++) {
        tPot += (lv.potEq - tPot) / 25;
        potHist.push(tPot);
        const lagged = potHist[Math.max(0, potHist.length - 16)];
        tOut += (amb + lv.eta * (lagged - amb) - tOut) / 110;
        pts.push({
          time: tCursor++,
          outlet: tOut,
          kettle: tPot,
          target: 42,
          heat: lv.uEq,
          fan: lv.fan,
          mistLevel: lv.mist,
          airLevel: lv.air,
          stage: lv.stage,
        });
      }
    }
    // Early ramp is NOT settled; final settled tail IS settled
    expect(isStageSettled(pts.slice(0, 260), "load_mid", 20, 0.3, 0.8)).toBe(false);
    expect(isStageSettled(pts, "load_high", 20, 0.3, 0.8)).toBe(true);

    const id = identifyThermalSystem(pts);
    expect(id.pot).not.toBeNull();
    expect(id.duct).not.toBeNull();
    expect(id.duct!.tauSec).toBeGreaterThan(60);
    expect(id.feedforward!.powerHeadroomWarning).toBe(true);
    const pid = computeCascadePid(id, "fast_no_overshoot");
    expect(pid.heat.kp).toBeGreaterThan(0.5);
    expect(pid.preheat.kp).toBeGreaterThan(2.0);
  });
});

describe("Fan blockage RPM analyzer", () => {
  function makeSeries(
    rpmMap: Record<"open" | "eyecup" | "blocked", [number, number, number]>,
  ): FanSamplePoint[] {
    const pts: FanSamplePoint[] = [];
    let t = 1;
    for (const posture of ["open", "eyecup", "blocked"] as const) {
      ([1, 2, 3] as const).forEach((level, idx) => {
        const base = rpmMap[posture][idx];
        const pct = [30, 35, 40][idx];
        // Settle points (must be excluded from stats)
        for (let k = 0; k < 5; k++) {
          pts.push({
            time: t,
            posture,
            level,
            fanPct: pct,
            rpm: base * 0.5,
            outletC: 25,
            kettleC: 25,
            phase: "settle",
          });
          t += 0.2;
        }
        // Sample points with realistic +-20 RPM jitter
        for (let k = 0; k < 20; k++) {
          pts.push({
            time: t,
            posture,
            level,
            fanPct: pct,
            rpm: base + ((k % 5) - 2) * 10,
            outletC: 25,
            kettleC: 25,
            phase: "sample",
          });
          t += 0.2;
        }
      });
    }
    return pts;
  }

  it("identifies centrifugal fan unloading (RPM rises cleanly on blockage) and round-trips CSV", () => {
    const pts = makeSeries({
      open: [2100, 2500, 2900],
      eyecup: [2160, 2580, 2990],
      blocked: [2550, 3050, 3540],
    });
    const report = analyzeFanBlockage(pts);
    expect(report.direction).toBe("up");
    expect(report.canUseRpmOnly).toBe(true);
    expect(report.baselineUsed).toBe("eyecup");
    expect(report.avgAbsDeltaPct).toBeGreaterThan(15);
    expect(report.levels.every((l) => l.separated && l.thresholdRpm! > l.eyecup!.meanRpm)).toBe(true);
    expect(report.firmwareSnippet).toContain("APP_FAN_BLOCK_RPM_RISES          1U");

    const parsed = parseFanBlockageCsv("\uFEFF" + fanBlockageCsv(pts));
    expect(parsed.length).toBe(pts.length);
    const reReport = analyzeFanBlockage(parsed);
    expect(reReport.canUseRpmOnly).toBe(true);
    expect(reReport.levels[1].blocked?.meanRpm).toBe(3050);
  });

  it("identifies axial fan loading (RPM drops cleanly on blockage)", () => {
    const pts = makeSeries({
      open: [2400, 2800, 3200],
      eyecup: [2320, 2710, 3100],
      blocked: [1920, 2240, 2550],
    });
    const report = analyzeFanBlockage(pts);
    expect(report.direction).toBe("down");
    expect(report.canUseRpmOnly).toBe(true);
    expect(report.firmwareSnippet).toContain("APP_FAN_BLOCK_RPM_RISES          0U");
    expect(report.levels[0].thresholdRpm!).toBeLessThan(report.levels[0].eyecup!.meanRpm);
    expect(report.levels[0].thresholdRpm!).toBeGreaterThan(report.levels[0].blocked!.meanRpm);
  });

  it("recommends thermal blockage + RPM stall protection when blocked RPM shift is negligible", () => {
    const pts = makeSeries({
      open: [2400, 2800, 3200],
      eyecup: [2410, 2810, 3210],
      blocked: [2445, 2855, 3260],
    });
    const report = analyzeFanBlockage(pts);
    expect(report.canUseRpmOnly).toBe(false);
    expect(report.direction).toBe("flat");
    expect(report.firmwareSnippet).toContain("APP_FAN_STALL_MIN_RPM");
  });
});

describe("Two-point cursor measurement and non-overlapping curve labels", () => {
  it("computes exact X (dt) and Y (dY, slope, min, max, P-P, avg) stats between two points", () => {
    const buf = new SampleBuffer(100);
    // Linear ramp: outlet = 20 + 0.5*t, pot = 30 + 1.0*t, for t = 0..20s
    for (let t = 0; t <= 20; t++) {
      buf.push({ time: t, values: { outlet: 20 + 0.5 * t, pot: 30 + t } });
    }
    const ch = [
      { id: "outlet", label: "PB11 · 出口温度", unit: "°C", color: "#3478ed" },
      { id: "pot", label: "PA5 · 锅壁温度", unit: "°C", color: "#ed9c46" },
    ];
    const pA = findNearestBufferSample(buf, 4.1)!;
    const pB = findNearestBufferSample(buf, 14.2)!;
    expect(pA.time).toBe(4);
    expect(pB.time).toBe(14);

    const m = computeTwoPointStats(buf, pA, pB, ch);
    expect(m.dt).toBe(10);
    expect(m.sampleCount).toBe(11);
    expect(m.channels[0].yA).toBeCloseTo(22.0, 5);
    expect(m.channels[0].yB).toBeCloseTo(27.0, 5);
    expect(m.channels[0].dy).toBeCloseTo(5.0, 5);
    expect(m.channels[0].slopePerSec).toBeCloseTo(0.5, 5);
    expect(m.channels[0].min).toBeCloseTo(22.0, 5);
    expect(m.channels[0].max).toBeCloseTo(27.0, 5);
    expect(m.channels[0].peakToPeak).toBeCloseTo(5.0, 5);
    expect(m.channels[0].avg).toBeCloseTo(24.5, 5);
    expect(m.channels[1].dy).toBeCloseTo(10.0, 5);
    expect(m.channels[1].slopePerSec).toBeCloseTo(1.0, 5);

    // Reverse order (B before A) preserves signed negative dt/dy/slope while keeping positive P-P.
    const rev = computeTwoPointStats(buf, pB, pA, ch);
    expect(rev.dt).toBe(-10);
    expect(rev.channels[0].dy).toBeCloseTo(-5.0, 5);
    expect(rev.channels[0].slopePerSec).toBeCloseTo(0.5, 5);
    expect(rev.channels[0].peakToPeak).toBeCloseTo(5.0, 5);

    expect(formatDurationSec(126.4)).toBe("126.40 s (2m 6.4s)");
    expect(formatDurationSec(-12.5)).toBe("-12.50 s");
  });

  it("places dynamic non-overlapping labels on every visible curve even when curves coincide", () => {
    const bounds = { left: 64, top: 24, width: 760, height: 300 };
    // 8 curves lying on the exact same horizontal line y=160 (worst-case overlap test!).
    const curves: CurvePolyline[] = Array.from({ length: 8 }, (_, idx) => ({
      id: `ch${idx}`,
      text: `通道 ${idx + 1} · 温度`,
      color: "#3478ed",
      width: 96,
      height: 18,
      points: Array.from({ length: 40 }, (_, k) => ({
        x: bounds.left + (k / 39) * bounds.width,
        y: 160,
      })),
    }));
    const placed = layoutCurveLabels(curves, bounds, { gap: 4 });
    expect(placed.length).toBe(curves.length);

    // Every label must stay strictly inside bounds and zero pairs may overlap.
    for (let i = 0; i < placed.length; i++) {
      const a = placed[i];
      expect(a.boxX).toBeGreaterThanOrEqual(bounds.left);
      expect(a.boxX + a.width).toBeLessThanOrEqual(bounds.left + bounds.width);
      expect(a.boxY).toBeGreaterThanOrEqual(bounds.top);
      expect(a.boxY + a.height).toBeLessThanOrEqual(bounds.top + bounds.height);
      for (let j = i + 1; j < placed.length; j++) {
        const b = placed[j];
        const overlap =
          a.boxX < b.boxX + b.width &&
          a.boxX + a.width > b.boxX &&
          a.boxY < b.boxY + b.height &&
          a.boxY + a.height > b.boxY;
        expect(overlap).toBe(false);
      }
    }
    // Positions must spread dynamically across X (not fixed at a single X coordinate).
    const uniqueXs = new Set(placed.map((p) => Math.round(p.boxX / 20)));
    expect(uniqueXs.size).toBeGreaterThanOrEqual(4);
  });
});
