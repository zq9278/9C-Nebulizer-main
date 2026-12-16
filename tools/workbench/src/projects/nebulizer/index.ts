import type { Channel, Sample } from "@workbench/core";
export interface Snapshot {
  uptime_ms: number;
  sequence: number;
  owner: number;
  owner_alive: boolean;
  control: boolean;
  config: {
    mode: number;
    target_temp_deci_c: number;
    duration_sec: number;
    air_level: number;
    mist_level: number;
    keep_warm_enabled: number;
  };
  pids: Record<
    "heat" | "fan" | "preheat",
    {
      kp_milli: number;
      ki_milli: number;
      kd_milli: number;
      integral_limit_permille: number;
    }
  >;
  runtime: {
    state: number;
    remaining_sec: number;
    fault: number;
    heartbeat: number;
    temperatures: number[];
    adc: number[];
    sample_ms: number;
    phase: number;
    pot_target?: number;
    heat_output: number;
    fan_output: number;
    fan_base: number;
    fan_boost: number;
    fan_rpm: number;
    mist_online: number;
    mist_running: number;
    mist_fault: number;
    mist_actual: number;
    cover: number;
    liquid: number;
    gx1832: number;
    heat_error: number;
    heat_measured: number;
    heat_target: number;
    heat_integral: number;
    fan_error: number;
    fan_integral: number;
    fan_saturated: number;
  };
  maintenance: { active: number; fan: number; mist: number; heat: number };
}
export const project = {
  id: "nebulizer",
  name: "9C Nebulizer",
  studio: "Nebulizer Studio",
  subtitle: "雾化器调试工作台",
  chip: "STM32G070CBT6",
  version: "1.0.0",
};
export const states = [
  "启动",
  "自检",
  "就绪",
  "配置中",
  "热雾治疗",
  "冷雾治疗",
  "已暂停",
  "治疗完成",
  "故障",
  "预热中",
  "保温中",
];
export const phases = [
  "待机",
  "串级预热 (PA5 锅壁预充)",
  "串级控温 (PB11→PA5 锅壁)",
  "PA5 锅壁保温",
];
export const levelLabels = ["关闭", "低档", "中档", "高档"];
export const treatmentEvents: Record<number, string> = {
  1: "预热开始",
  2: "正式治疗开始",
  3: "治疗完成",
  4: "保温开始",
  5: "保温结束",
  6: "治疗已暂停",
  7: "治疗已恢复",
};
export const pauseReasons: Record<number, string> = {
  1: "手动暂停",
  2: "控制端心跳超时",
  3: "磁铁盖打开（合盖后需手动恢复）",
  4: "雾化板缺水",
  5: "PC 释放控制权 / 租约超时",
  6: "出雾口堵塞已清除（等待点击继续）",
};
export function pauseReasonLabel(code: number | null | undefined): string {
  if (!code) return "";
  return pauseReasons[code] ?? `暂停原因 ${code}`;
}
export function inferPauseHint(
  runtime: Snapshot["runtime"],
  recordedReason: number | null,
): string | null {
  if (runtime.state !== 6) return null;
  if (!runtime.heartbeat) return "控制端心跳超时";
  if (!runtime.cover) return "磁铁盖打开（合盖后需手动恢复）";
  if (runtime.mist_fault === 9) return "雾化板缺水（补水后可自动恢复）";
  if (recordedReason) return pauseReasonLabel(recordedReason);
  return "手动暂停 / 曾触发安全暂停（可点击「恢复」继续）";
}
export const faults = [
  "正常",
  "初始化失败",
  "ADC 初始化失败",
  "UART 初始化失败",
  "PWM 初始化失败",
  "定时器初始化失败",
  "温度传感器未连接（NTC 断路）",
  "温度传感器短路（NTC 短路）",
  "过温",
  "缺水",
  "开盖",
  "雾化板离线",
  "雾化板故障",
  "主机心跳超时",
  "协议错误",
  "存储故障",
  "出口过温",
  "锅体过温",
  "出雾口堵塞",
  "风机停转/断线",
];
export function faultLabel(code: number): string {
  return faults[code] ?? `故障 ${code}`;
}
export function disconnectedNtcLabels(runtime: Snapshot["runtime"]): string[] {
  const temps = runtime.temperatures ?? [];
  const list: string[] = [];
  if (temps[0] !== undefined && temps[0] <= -100) list.push("PB11 出口温度");
  if (temps[2] !== undefined && temps[2] <= -100) list.push("PB12 保护温度");
  if (temps[3] !== undefined && temps[3] <= -100) list.push("PA5 锅壁温度");
  return list;
}
export function faultActionHint(runtime: Snapshot["runtime"]): string | null {
  const missing = disconnectedNtcLabels(runtime);
  if (runtime.fault === 6 || missing.length > 0) {
    const channelsText = missing.length > 0 ? missing.join("、") : "NTC 断路";
    return `温度传感器未连接（${channelsText}），已禁止治疗。请插好温度传感器后点击「清除故障」。`;
  }
  if (runtime.fault === 7) {
    return "检测到温度传感器短路（NTC 短路），已禁止治疗，请检查传感器线束后点击「清除故障」。";
  }
  if (runtime.fault === 18) {
    return "检测到出雾口堵塞，已自动停热/停雾/停风并保留剩余时间。请清理积水或异物后点击「清除故障」，设备将停在暂停状态等待点击「继续 / 恢复」。";
  }
  if (runtime.fault === 19) {
    return "检测到风机停转或测速线断线（PA4 无转速），已自动停机，请检查 4 线风扇接口。";
  }
  if (runtime.fault) {
    return `设备处于故障保护状态：${faultLabel(runtime.fault)}（故障码 ${runtime.fault}），排除原因后点击「清除故障」恢复。`;
  }
  return null;
}
export function mistFaultLabel(code: number): string {
  if (code === 0) return "正常";
  if (code === 9) return "缺水";
  return `故障 0x${code.toString(16).toUpperCase().padStart(2, "0")}`;
}
export function formatDeviceEvent(data: {
  type?: number;
  code?: number;
  uptime_ms?: number;
}): string {
  const code = Number(data.code ?? 0);
  const timeSuffix =
    data.uptime_ms !== undefined
      ? ` @ ${(data.uptime_ms / 1000).toFixed(1)} s`
      : "";
  if (data.type === 1) {
    const label = treatmentEvents[code] ?? `代码 ${code}`;
    return `治疗事件 · ${label}${timeSuffix}`;
  }
  if (data.type === 2) {
    return `故障事件 · ${faultLabel(code)} (${code})${timeSuffix}`;
  }
  if (data.type === 3) {
    return `调试会话 · 释放控制权${timeSuffix}`;
  }
  if (data.type === 4) {
    return `暂停原因 · ${pauseReasonLabel(code) || `代码 ${code}`}${timeSuffix}`;
  }
  return `设备事件 · 类型 ${data.type ?? 0} 代码 ${code}${timeSuffix}`;
}
export function isActiveSessionState(state: number): boolean {
  return state === 4 || state === 5 || state === 6 || state === 9;
}
export const channels: Channel[] = [
  { id: "outlet", label: "PB11 · 出口温度", unit: "°C", color: "#3478ed" },
  { id: "kettle", label: "PA5 · 锅壁温度(加热源)", unit: "°C", color: "#ed9c46" },
  { id: "legacy", label: "PB10 · 锅底温度", unit: "°C", color: "#a88bdd" },
  { id: "protection", label: "PB12 · 保护温度", unit: "°C", color: "#57b6bb" },
  { id: "target", label: "出口目标", unit: "°C", color: "#ed7081" },
  { id: "potTarget", label: "PA5 · 锅壁目标", unit: "°C", color: "#d95f02" },
  { id: "heat", label: "加热输出", unit: "%", color: "#e1af32" },
  { id: "fan", label: "风机输出", unit: "%", color: "#48a58e" },
  { id: "fanRpm", label: "PA4 · 风机转速", unit: "RPM", color: "#0f9d58" },
  { id: "error", label: "出口误差", unit: "°C", color: "#8292a7" },
  { id: "fanError", label: "风机误差", unit: "°C", color: "#7187cb" },
  { id: "heatI", label: "外环锅温积分", unit: "°C", color: "#bb7c69" },
  { id: "fanI", label: "风机积分", unit: "%", color: "#7fa1aa" },
];
export function toSample(s: Snapshot): Sample {
  const r = s.runtime;
  return {
    time: s.uptime_ms / 1000,
    values: {
      outlet: r.temperatures[0] / 10,
      legacy: r.temperatures[1] / 10,
      protection: r.temperatures[2] / 10,
      kettle: r.temperatures[3] / 10,
      target: r.heat_target / 10,
      potTarget: (r.pot_target ?? 0) / 10,
      heat: r.heat_output / 10,
      fan: r.fan_output,
      fanRpm: r.fan_rpm ?? 0,
      error: r.heat_error / 10,
      fanError: r.fan_error / 10,
      heatI: r.heat_integral / 10000,
      fanI: r.fan_integral / 10,
    },
  };
}
export interface Params {
  mode: number;
  target_temp_deci_c: number;
  duration_min: number;
  air_level: number;
  mist_level: number;
  keep_warm_enabled: boolean;
  [key: string]: number | boolean;
}
export const defaultParams: Params = {
  mode: 0,
  target_temp_deci_c: 420,
  duration_min: 10,
  air_level: 2,
  mist_level: 2,
  keep_warm_enabled: false,
  kp: 1.6,
  ki: 0.06,
  kd: 5,
  i_limit_permille: 180,
  fan_kp: 4,
  fan_ki: 0,
  fan_kd: 0,
  fan_i_limit_permille: 50,
  preheat_kp: 2.4,
  preheat_ki: 0.045,
  preheat_kd: 5,
  preheat_i_limit_permille: 350,
};
export const pidGroups = [
  {
    id: "heat",
    badge: "OUTER",
    title: "外环 · 出口控温 PID",
    prefix: "",
    cmd: 0x29,
    max: [120, 10, 5, 1000],
    limitUnit: "0.1°C",
    hint: "PB11 出口反馈 → 动态修正 PA5 锅壁目标 · 2s 周期 · 测量值微分 · 连续抗饱和",
  },
  {
    id: "preheat",
    badge: "INNER",
    title: "内环 · 锅壁控温 PID",
    prefix: "preheat_",
    cmd: 0x34,
    max: [120, 10, 5, 1000],
    limitUnit: "‰",
    hint: "PA5 锅壁（加热源）反馈 → 驱动 TRIAC 功率 · 200ms 快环 · 预热与热疗共用",
  },
  {
    id: "fan",
    badge: "FAN",
    title: "风机辅助降温 PID",
    prefix: "fan_",
    cmd: 0x32,
    max: [20, 5, 5, 100],
    limitUnit: "‰",
    hint: "PB11 超目标 +1.5°C 且加热归零后启用 · 基础风速外最多增速 10%",
  },
] as const;
export function paramsFrom(s: Snapshot): Params {
  const c = s.config;
  const p: Params = {
    ...defaultParams,
    mode: c.mode,
    target_temp_deci_c: c.target_temp_deci_c,
    duration_min: Math.floor(c.duration_sec / 60),
    air_level: c.air_level,
    mist_level: c.mist_level,
    keep_warm_enabled: !!c.keep_warm_enabled,
  };
  for (const g of pidGroups) {
    const pid = s.pids[g.id];
    ["kp", "ki", "kd"].forEach(
      (k, i) =>
        (p[g.prefix + k] =
          [pid.kp_milli, pid.ki_milli, pid.kd_milli][i] / 1000),
    );
    p[g.prefix + "i_limit_permille"] = pid.integral_limit_permille;
  }
  return p;
}
export interface Command {
  command: number;
  payload: number[];
}
export const cmd = (command: number, payload: number[] = []): Command => ({
  command,
  payload,
});
export const u16 = (value: number) => [value & 255, (value >> 8) & 255];
export function configCommands(
  p: Params,
  options?: { activeSession?: boolean },
) {
  if (options?.activeSession) {
    return [
      cmd(0x11, u16(p.target_temp_deci_c)),
      cmd(0x12, u16(p.duration_min)),
      cmd(0x13, [p.air_level]),
      cmd(0x14, [p.mist_level]),
      cmd(0x15, [Number(p.keep_warm_enabled)]),
    ];
  }
  return [
    cmd(0x15, [0]),
    cmd(0x10, [p.mode]),
    cmd(0x11, u16(p.target_temp_deci_c)),
    cmd(0x12, u16(p.duration_min)),
    cmd(0x13, [p.air_level]),
    cmd(0x14, [p.mist_level]),
    cmd(0x15, [Number(p.keep_warm_enabled)]),
  ];
}
export function pidCommand(group: (typeof pidGroups)[number], p: Params) {
  const buf = new ArrayBuffer(16),
    view = new DataView(buf);
  ["kp", "ki", "kd", "i_limit_permille"].forEach((k, i) => {
    const n = Number(p[group.prefix + k]);
    if (!Number.isFinite(n) || n < 0 || n > group.max[i])
      throw Error("PID 参数超出范围");
    view.setInt32(i * 4, Math.round(n * (i < 3 ? 1000 : 1)), true);
  });
  return cmd(group.cmd, Array.from(new Uint8Array(buf)));
}
