import { useRef, useSyncExternalStore } from "react";
import {
  SampleBuffer,
  csvCell,
  type WorkbenchAPI,
  type LogEntry,
} from "@workbench/core";
import {
  toSample,
  channels,
  faultLabel,
  formatDeviceEvent,
  type Snapshot,
  type Command,
} from "../projects/nebulizer";
declare global {
  interface Window {
    workbench: WorkbenchAPI;
  }
}
export const api = window.workbench;
export const samples = new SampleBuffer();
export interface State {
  connected: boolean;
  fresh: boolean;
  connecting: boolean;
  commandBusy: boolean;
  mode: string;
  snapshot: Snapshot | null;
  revision: number;
  logs: LogEntry[];
  events: LogEntry[];
  progress: number;
  job: { running: boolean; type: string } | null;
  ready: boolean;
  error: string | null;
  recording: boolean;
  warm: number | null;
  pauseReason: number | null;
}
let state: State = {
  connected: false,
  fresh: false,
  connecting: false,
  commandBusy: false,
  mode: "swd",
  snapshot: null,
  revision: 0,
  logs: [],
  events: [],
  progress: 0,
  job: null,
  ready: false,
  error: null,
  recording: false,
  warm: null,
  pauseReason: null,
};
const listeners = new Set<() => void>();
const snapshotListeners = new Set<(snap: Snapshot) => void>();
let lastSample: number | null = null;
let previousTime: number | null = null;
let previousFault = 0;
let frameId: number | null = null;
let hiddenTimerId: ReturnType<typeof setTimeout> | null = null;
let revisionCounter = 0;
let logIdCounter = 0;

function subscribeStore(listener: () => void) {
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

/** Subscribe synchronously to every incoming device snapshot (never paused by rAF / window occlusion). */
export function subscribeSnapshot(listener: (snap: Snapshot) => void) {
  snapshotListeners.add(listener);
  return () => {
    snapshotListeners.delete(listener);
  };
}

function flushListeners() {
  for (const f of listeners) f();
}

function schedule(p: Partial<State>) {
  // Always commit latest state synchronously so getWorkbenchState() is never stale when minimized/hidden.
  state = { ...state, ...p };
  if (typeof document !== "undefined" && document.hidden) {
    if (frameId !== null) {
      cancelAnimationFrame(frameId);
      frameId = null;
    }
    if (hiddenTimerId === null) {
      hiddenTimerId = setTimeout(() => {
        hiddenTimerId = null;
        flushListeners();
      }, 100);
    }
    return;
  }
  if (hiddenTimerId !== null) {
    clearTimeout(hiddenTimerId);
    hiddenTimerId = null;
  }
  if (frameId === null) {
    frameId = requestAnimationFrame(() => {
      frameId = null;
      flushListeners();
    });
  }
}

function update(p: Partial<State>) {
  state = { ...state, ...p };
  flushListeners();
}

export function getWorkbenchState(): State {
  return state;
}

export function shallowEqual<T extends Record<string, unknown>>(a: T, b: T): boolean {
  if (Object.is(a, b)) return true;
  const keysA = Object.keys(a);
  const keysB = Object.keys(b);
  if (keysA.length !== keysB.length) return false;
  for (const key of keysA) {
    if (!Object.is(a[key], b[key])) return false;
  }
  return true;
}

export function useWorkbench(): State {
  return useSyncExternalStore(subscribeStore, () => state);
}

/** Subscribe to a derived slice so high-frequency 10 Hz snapshots only re-render interested views. */
export function useWorkbenchSelector<T>(
  selector: (s: State) => T,
  equals: (a: T, b: T) => boolean = Object.is,
): T {
  const cache = useRef<{ has: boolean; value: T }>({
    has: false,
    value: undefined as T,
  });
  return useSyncExternalStore(subscribeStore, () => {
    const next = selector(state);
    if (cache.current.has && equals(cache.current.value, next)) {
      return cache.current.value;
    }
    cache.current = { has: true, value: next };
    return next;
  });
}

function appendLog(
  current: LogEntry[],
  message: string,
  level: LogEntry["level"],
): LogEntry[] {
  const entry: LogEntry = {
    id: ++logIdCounter,
    time: new Date().toISOString(),
    message,
    level,
  };
  if (current.length >= 10000) {
    const next = current.slice(current.length - 9999);
    next.push(entry);
    return next;
  }
  return [...current, entry];
}

export function log(message: string, level: LogEntry["level"] = "info") {
  const text = String(message ?? "").trim();
  if (!text) return;
  update({ logs: appendLog(state.logs, text, level) });
}

export function init() {
  if (!api) {
    update({ error: "请通过 Electron 启动；浏览器预览无法访问硬件" });
    return () => {};
  }
  let expiry: ReturnType<typeof setTimeout> | undefined;
  const unsubscribe = api.subscribe((name, data) => {
    if (name === "ready") {
      update({ ready: true, error: null });
      log("设备服务已就绪 · 协议 v" + data.protocol);
    }
    if (name === "snapshot") {
      const snap = data as Snapshot,
        sample = toSample(snap);
      const isNewSample = lastSample !== snap.sequence;
      if (isNewSample) {
        clearTimeout(expiry);
        expiry = setTimeout(() => {
          update({ fresh: false });
        }, 3000);
        schedule({ fresh: true });
        // Start a new history on uptime reset; never binary-search across epochs.
        if (previousTime !== null && sample.time < previousTime) {
          samples.clear();
          log("设备时钟已重置，曲线开始新记录");
        }
        previousTime = sample.time;
        lastSample = snap.sequence;
        samples.push(sample);
        if (state.recording)
          api
            .recording(
              "append",
              [sample.time, ...channels.map((c) => sample.values[c.id])]
                .map(csvCell)
                .join(",") + "\r\n",
            )
            .catch((e) => {
              update({ recording: false });
              api.recording("stop").catch(() => {});
              log(String(e), "error");
            });
      }
      if (snap.runtime.fault && snap.runtime.fault !== previousFault) {
        const message = `设备故障：${faultLabel(snap.runtime.fault)} (${snap.runtime.fault})`;
        const entry: LogEntry = {
          id: ++logIdCounter,
          time: new Date().toISOString(),
          message,
          level: "event",
        };
        update({
          events: [entry, ...state.events].slice(0, 1000),
          logs: appendLog(state.logs, message, "error"),
        });
      }
      const wasOutletBlocked = previousFault === 18;
      previousFault = snap.runtime.fault;
      const inferredBlockedPause =
        wasOutletBlocked && snap.runtime.fault === 0 && snap.runtime.state === 6;
      const clearPause = snap.runtime.state !== 6 && state.pauseReason !== null;
      const pausePatch = inferredBlockedPause
        ? { pauseReason: 6 }
        : clearPause
          ? { pauseReason: null }
          : {};
      schedule(
        isNewSample
          ? {
              snapshot: snap,
              revision: ++revisionCounter,
              ...pausePatch,
            }
          : { snapshot: snap, ...pausePatch },
      );
      for (const f of snapshotListeners) f(snap);
    }
    if (name === "connection") {
      update({
        connected: !!data.connected,
        connecting: false,
        mode: data.mode || state.mode,
      });
      if (!data.connected) {
        clearTimeout(expiry);
        update({ fresh: false });
        lastSample = null;
        if (data.error) log(data.error, "error");
      }
    }
    if (name === "log")
      log(data.message, data.level === "error" ? "error" : "info");
    if (name === "device-event") {
      const message = formatDeviceEvent(data || {});
      const entry: LogEntry = {
        id: ++logIdCounter,
        time: new Date().toISOString(),
        message,
        level: "event",
      };
      const nextPauseReason =
        data?.type === 4
          ? Number(data.code || 0) || null
          : data?.type === 3
            ? 5
            : state.pauseReason;
      update({
        events: [entry, ...state.events].slice(0, 1000),
        logs: appendLog(state.logs, message, "event"),
        pauseReason: nextPauseReason,
      });
    }
    if (name === "progress" && state.progress !== data.value) {
      update({ progress: data.value });
    }
    if (name === "job")
      update(data.running ? { job: data, progress: 0 } : { job: data });
    if (name === "warm-timer" && state.warm !== data) {
      update({ warm: data });
    }
    if (name === "backend-exit")
      update({
        ready: false,
        error: data.error,
        connected: false,
        connecting: false,
      });
  });
  return () => {
    clearTimeout(expiry);
    if (frameId !== null) {
      cancelAnimationFrame(frameId);
      frameId = null;
    }
    if (hiddenTimerId !== null) {
      clearTimeout(hiddenTimerId);
      hiddenTimerId = null;
    }
    unsubscribe();
  };
}

export async function request<T = any>(
  method: string,
  params: Record<string, unknown> = {},
): Promise<T> {
  if (!api) throw Error("硬件 API 不可用");
  try {
    return await api.request<T>(method, params);
  } catch (e) {
    log(e instanceof Error ? e.message : String(e), "error");
    throw e;
  }
}

export async function connect(options: Record<string, unknown>) {
  samples.clear();
  lastSample = null;
  previousTime = null;
  previousFault = 0;
  update({
    connecting: true,
    fresh: false,
    snapshot: null,
    pauseReason: null,
    revision: ++revisionCounter,
  });
  try {
    await request<Snapshot | null>("connect", options);
  } finally {
    update({ connecting: false });
  }
}

const PASSIVE_COMMANDS = new Set([0x21, 0x23, 0x2c, 0xe0, 0xe1]);

function needsDebugAcquire(commands: Command[]): boolean {
  if (state.mode === "serial" || state.snapshot?.control) return false;
  return commands.some((c) => {
    if (PASSIVE_COMMANDS.has(c.command)) return false;
    if (c.command === 0x15 && c.payload?.length === 1 && c.payload[0] === 0) {
      return false;
    }
    return true;
  });
}

export async function batch(commands: Command[]) {
  if (state.commandBusy) throw Error("上一批命令尚未完成");
  const wire = needsDebugAcquire(commands)
    ? [{ command: 0xe0, payload: [] }, ...commands]
    : commands;
  update({ commandBusy: true });
  try {
    return await request<Snapshot | null>("commands", { commands: wire });
  } finally {
    update({ commandBusy: false });
  }
}

export function clearSamples() {
  samples.clear();
  update({ revision: ++revisionCounter });
}

export function clearLogs() {
  update({ logs: [], events: [] });
}

export function setRecording(value: boolean) {
  update({ recording: value });
}

export const canControl = (s: Pick<State, "connected" | "fresh" | "commandBusy"> & { control?: boolean; snapshot?: Snapshot | null }) =>
  s.connected && s.fresh && !s.commandBusy;
