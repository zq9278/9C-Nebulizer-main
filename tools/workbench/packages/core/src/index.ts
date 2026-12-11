/** UI-agnostic contracts. No device protocol, Electron, React, or Python imports. */
export interface Channel {
  id: string;
  label: string;
  unit: string;
  color: string;
}
export interface Sample {
  time: number;
  values: Record<string, number>;
}
export interface LogEntry {
  id?: number;
  time: string;
  level: "info" | "error" | "event";
  message: string;
}
export interface WorkbenchAPI {
  request<T = unknown>(
    method: string,
    params?: Record<string, unknown>,
  ): Promise<T>;
  subscribe(listener: (event: string, data: any) => void): () => void;
  openFile(
    kind: "elf" | "hex" | "nfu" | "json" | "dll",
  ): Promise<string | null>;
  saveFile(name: string, content: string): Promise<string | null>;
  readFile(path: string): Promise<string>;
  recording(
    action: "start" | "stop" | "append",
    payload?: unknown,
  ): Promise<unknown>;
}
export class SampleBuffer {
  private slots: Array<Sample | undefined>;
  private head = 0;
  private count = 0;
  constructor(public readonly capacity = 864000) {
    if (!Number.isInteger(capacity) || capacity < 1)
      throw Error("invalid capacity");
    this.slots = new Array(capacity);
  }
  get length() {
    return this.count;
  }
  push(sample: Sample) {
    if (!Number.isFinite(sample.time)) return;
    this.slots[this.head] = sample;
    this.head = (this.head + 1) % this.capacity;
    this.count = Math.min(this.capacity, this.count + 1);
  }
  at(index: number) {
    if (index < 0 || index >= this.count) return undefined;
    return this.slots[
      (this.head - this.count + index + this.capacity) % this.capacity
    ];
  }
  clear() {
    this.slots = new Array(this.capacity);
    this.head = 0;
    this.count = 0;
  }
  *[Symbol.iterator]() {
    for (let i = 0; i < this.count; i++) yield this.at(i)!;
  }
  /** Min/max buckets preserve narrow spikes, without copying the full history. */
  visible(from: number, to: number, keys: string[], budget = 2400): Sample[] {
    if (this.count === 0) return [];
    let lo = 0,
      hi = this.count;
    while (lo < hi) {
      const m = (lo + hi) >> 1;
      if (this.at(m)!.time < from) lo = m + 1;
      else hi = m;
    }
    const start = Math.max(0, lo - 1);
    lo = start;
    hi = this.count;
    while (lo < hi) {
      const m = (lo + hi) >> 1;
      if (this.at(m)!.time <= to) lo = m + 1;
      else hi = m;
    }
    const end = Math.min(this.count, lo + 1);
    const step = Math.max(
      1,
      Math.ceil(((end - start) * Math.max(2, keys.length * 2)) / budget),
    );
    const indices = new Set<number>();
    for (let i = start; i < end; i += step) {
      const limit = Math.min(end, i + step);
      indices.add(i);
      indices.add(limit - 1);
      for (const key of keys) {
        let minIdx = -1,
          maxIdx = -1,
          minVal = Infinity,
          maxVal = -Infinity;
        for (let j = i; j < limit; j++) {
          const val = this.at(j)!.values[key];
          if (!Number.isFinite(val)) continue;
          if (val < minVal) {
            minVal = val;
            minIdx = j;
          }
          if (val > maxVal) {
            maxVal = val;
            maxIdx = j;
          }
        }
        if (minIdx >= 0) indices.add(minIdx);
        if (maxIdx >= 0) indices.add(maxIdx);
      }
    }
    return [...indices].sort((a, b) => a - b).map((i) => this.at(i)!);
  }
}
export const csvCell = (value: unknown) => {
  const s = String(value ?? "");
  return /[",\n\r]/.test(s) ? '"' + s.replaceAll('"', '""') + '"' : s;
};
export function samplesCsv(samples: Iterable<Sample>, channels: Channel[]) {
  return [
    "time_s," +
      channels.map((c) => csvCell(`${c.label} (${c.unit})`)).join(","),
    ...[...samples].map((s) =>
      [s.time, ...channels.map((c) => s.values[c.id])].map(csvCell).join(","),
    ),
  ].join("\r\n");
}
/** Parse a CSV exported or recorded by samplesCsv(), safely stripping UTF-8 BOM. */
export function parseSamplesCsv(
  text: string,
  channels: Channel[],
  capacity = 864000,
): SampleBuffer {
  const cleaned = text.replace(/^\uFEFF/, "").trim();
  if (!cleaned) throw Error("CSV 文件为空");
  const [header, ...rawLines] = cleaned.split(/\r?\n/);
  const expectedHeader = samplesCsv([], channels).trim();
  if (header.trim() !== expectedHeader)
    throw Error("请选择本产品导出的 CSV");
  const lines = rawLines.filter((line) => line.trim().length > 0);
  if (!lines.length) throw Error("CSV 没有采样数据");
  const buffer = new SampleBuffer(Math.max(capacity, lines.length));
  let previous = -Infinity;
  for (const line of lines) {
    const fields = line.split(",");
    const [time, ...values] = fields.map(Number);
    if (
      values.length !== channels.length ||
      fields.some((x) => !x.trim()) ||
      ![time, ...values].every(Number.isFinite) ||
      time < previous
    ) {
      throw Error("CSV 采样列无效或时间顺序错误");
    }
    previous = time;
    const map: Record<string, number> = {};
    for (let i = 0; i < channels.length; i++) map[channels[i].id] = values[i];
    buffer.push({ time, values: map });
  }
  return buffer;
}
