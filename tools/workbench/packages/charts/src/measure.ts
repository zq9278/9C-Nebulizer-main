import { SampleBuffer, type Channel, type Sample } from "@workbench/core";

export interface ChannelTwoPointStats {
  id: string;
  label: string;
  unit: string;
  color: string;
  yA: number | null;
  yB: number | null;
  dy: number | null;
  slopePerSec: number | null;
  min: number | null;
  max: number | null;
  peakToPeak: number | null;
  avg: number | null;
}

export interface TwoPointMeasurement {
  tA: number;
  tB: number;
  dt: number;
  absDt: number;
  sampleCount: number;
  channels: ChannelTwoPointStats[];
}

/** O(log N) binary search for the sample closest in time inside a SampleBuffer. */
export function findNearestBufferSample(
  buffer: SampleBuffer,
  time: number,
): Sample | undefined {
  const n = buffer.length;
  if (n === 0 || !Number.isFinite(time)) return undefined;
  let lo = 0;
  let hi = n - 1;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (buffer.at(mid)!.time < time) lo = mid + 1;
    else hi = mid;
  }
  const cur = buffer.at(lo)!;
  if (lo > 0) {
    const prev = buffer.at(lo - 1)!;
    if (Math.abs(prev.time - time) <= Math.abs(cur.time - time)) {
      return prev;
    }
  }
  return cur;
}

function lowerBoundIndex(buffer: SampleBuffer, time: number): number {
  let lo = 0;
  let hi = buffer.length;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (buffer.at(mid)!.time < time) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

function upperBoundIndex(buffer: SampleBuffer, time: number): number {
  let lo = 0;
  let hi = buffer.length;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (buffer.at(mid)!.time <= time) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

/** Compute exact X (time) and Y (delta, slope, min/max/P-P/avg) statistics between two points. */
export function computeTwoPointStats(
  buffer: SampleBuffer,
  pointA: Sample,
  pointB: Sample,
  channels: Channel[],
): TwoPointMeasurement {
  const tA = pointA.time;
  const tB = pointB.time;
  const dt = tB - tA;
  const absDt = Math.abs(dt);
  const loTime = Math.min(tA, tB);
  const hiTime = Math.max(tA, tB);
  const start = lowerBoundIndex(buffer, loTime);
  const end = upperBoundIndex(buffer, hiTime);
  const sampleCount = Math.max(0, end - start);

  const stats: ChannelTwoPointStats[] = channels.map((ch) => {
    const rawA = pointA.values[ch.id];
    const rawB = pointB.values[ch.id];
    const yA = Number.isFinite(rawA) ? rawA : null;
    const yB = Number.isFinite(rawB) ? rawB : null;
    const dy = yA !== null && yB !== null ? yB - yA : null;
    const slopePerSec = dy !== null && absDt >= 1e-6 ? dy / dt : null;

    let min = Infinity;
    let max = -Infinity;
    let sum = 0;
    let validCount = 0;

    if (sampleCount > 0) {
      for (let i = start; i < end; i++) {
        const v = buffer.at(i)!.values[ch.id];
        if (!Number.isFinite(v)) continue;
        if (v < min) min = v;
        if (v > max) max = v;
        sum += v;
        validCount++;
      }
    } else {
      for (const v of [yA, yB]) {
        if (v === null) continue;
        if (v < min) min = v;
        if (v > max) max = v;
        sum += v;
        validCount++;
      }
    }

    return {
      id: ch.id,
      label: ch.label,
      unit: ch.unit,
      color: ch.color,
      yA,
      yB,
      dy,
      slopePerSec,
      min: validCount > 0 ? min : null,
      max: validCount > 0 ? max : null,
      peakToPeak: validCount > 0 ? max - min : null,
      avg: validCount > 0 ? sum / validCount : null,
    };
  });

  return { tA, tB, dt, absDt, sampleCount, channels: stats };
}

export function formatDurationSec(seconds: number): string {
  const sign = seconds < 0 ? "-" : "";
  const abs = Math.abs(seconds);
  if (abs < 60) return `${sign}${abs.toFixed(2)} s`;
  const mins = Math.floor(abs / 60);
  const rem = abs - mins * 60;
  return `${sign}${abs.toFixed(2)} s (${sign}${mins}m ${rem.toFixed(1)}s)`;
}
