import { useEffect, useRef, useState, useMemo } from "react";
import { SampleBuffer, type Channel, type Sample } from "@workbench/core";
import {
  findNearestBufferSample,
  computeTwoPointStats,
  formatDurationSec,
} from "./measure";
import { layoutCurveLabels, type CurvePolyline } from "./labels";
import "./chart.css";
export {
  findNearestBufferSample,
  computeTwoPointStats,
  formatDurationSec,
  type ChannelTwoPointStats,
  type TwoPointMeasurement,
} from "./measure";
export {
  layoutCurveLabels,
  type CurvePolyline,
  type PlacedCurveLabel,
  type PlotBounds,
} from "./labels";
export interface TimeSeriesChartProps {
  buffer: SampleBuffer;
  channels: Channel[];
  revision: number;
  onExport?: () => void;
  onClear?: () => void;
  storageKey?: string;
  defaultHidden?: string[];
  emptyText?: string;
}
function clampZoomFactor(factor: number) {
  return Math.max(0.02, Math.min(100, factor));
}
function nearestSample(points: Sample[], time: number): Sample | undefined {
  if (!points.length) return undefined;
  let lo = 0,
    hi = points.length - 1;
  while (lo < hi) {
    const mid = (lo + hi) >> 1;
    if (points[mid].time < time) lo = mid + 1;
    else hi = mid;
  }
  if (
    lo > 0 &&
    Math.abs(points[lo - 1].time - time) <= Math.abs(points[lo].time - time)
  ) {
    return points[lo - 1];
  }
  return points[lo];
}
/** Generic time series viewer. Times in seconds, values in declared units. */
export function TimeSeriesChart({
  buffer,
  channels,
  revision,
  onExport,
  onClear,
  storageKey,
  defaultHidden,
  emptyText = "等待采样数据",
}: TimeSeriesChartProps) {
  const canvas = useRef<HTMLCanvasElement>(null);
  const [size, setSize] = useState([800, 450]);
  const [hidden, setHidden] = useState<string[]>(() => {
    try {
      const raw = localStorage.getItem(storageKey || "chart/visibility");
      if (raw === null) return defaultHidden ? [...defaultHidden] : [];
      const parsed = JSON.parse(raw);
      return Array.isArray(parsed)
        ? parsed.filter((x): x is string => typeof x === "string")
        : [];
    } catch {
      return defaultHidden ? [...defaultHidden] : [];
    }
  });
  const [range, setRange] = useState<[number, number] | null>(null),
    [windowSec, setWindowSec] = useState(60);
  const [yView, setYView] = useState({ factor: 1, offset: 0 }),
    [hover, setHover] = useState<{ x: number; y: number } | null>(null);
  const [measureMode, setMeasureMode] = useState(false);
  const [cursorTimes, setCursorTimes] = useState<[number | null, number | null]>([
    null,
    null,
  ]);
  const prevLabelFracs = useRef<Map<string, number>>(new Map());
  const dragging = useRef<{
    kind: "pan" | "cursorA" | "cursorB";
    x: number;
    y: number;
    moved: boolean;
    range: [number, number];
    offset: number;
  } | null>(null);
  const latest = buffer.at(buffer.length - 1),
    earliest = buffer.at(0);
  const endTime =
    windowSec >= 1800
      ? Math.floor(latest?.time ?? windowSec)
      : (latest?.time ?? windowSec);
  const current: [number, number] = range || [
    Math.max(0, endTime - windowSec),
    Math.max(windowSec, endTime),
  ];
  const visible = useMemo(
    () => channels.filter((c) => !hidden.includes(c.id)),
    [channels, hidden],
  );
  const units = useMemo(
    () => [...new Set(visible.map((c) => c.unit))],
    [visible],
  );
  const left = 64,
    right = units.length > 1 ? 70 : 24,
    top = 24,
    bottom = 38;
  const plotW = Math.max(1, size[0] - left - right);
  const plotH = Math.max(1, size[1] - top - bottom);
  const pointRevision =
    current[1] - current[0] > 1800 ? Math.floor(revision / 10) : revision;
  const points = useMemo(
    () =>
      buffer.visible(
        current[0],
        current[1],
        visible.map((c) => c.id),
      ),
    [buffer, current[0], current[1], pointRevision, visible],
  );
  const pointA = useMemo(
    () =>
      cursorTimes[0] !== null
        ? findNearestBufferSample(buffer, cursorTimes[0]) ?? null
        : null,
    [buffer, cursorTimes[0], revision],
  );
  const pointB = useMemo(
    () =>
      cursorTimes[1] !== null
        ? findNearestBufferSample(buffer, cursorTimes[1]) ?? null
        : null,
    [buffer, cursorTimes[1], revision],
  );
  const measurement = useMemo(() => {
    if (!pointA || !pointB) return null;
    return computeTwoPointStats(buffer, pointA, pointB, visible);
  }, [buffer, pointA, pointB, visible, revision]);
  useEffect(() => {
    const el = canvas.current;
    if (!el) return;
    const observer = new ResizeObserver(([entry]) => {
      const w = Math.round(entry.contentRect.width);
      const h = Math.round(entry.contentRect.height);
      if (w > 0 && h > 0) {
        setSize((prev) => (prev[0] === w && prev[1] === h ? prev : [w, h]));
      }
    });
    observer.observe(el);
    return () => observer.disconnect();
  }, []);
  useEffect(() => {
    if (storageKey) localStorage.setItem(storageKey, JSON.stringify(hidden));
  }, [hidden, storageKey]);
  function zoom(factor: number, anchor = 0.5) {
    const span = Math.max(
      0.5,
      Math.min(86400, (current[1] - current[0]) * factor),
    );
    const center = current[0] + (current[1] - current[0]) * anchor;
    setRange([center - span * anchor, center + span * (1 - anchor)]);
  }
  useEffect(() => {
    const el = canvas.current;
    if (!el) return;
    const wheel = (e: WheelEvent) => {
      e.preventDefault();
      if (e.ctrlKey)
        setYView((v) => ({
          ...v,
          factor: clampZoomFactor(v.factor * (e.deltaY > 0 ? 1.2 : 1 / 1.2)),
        }));
      else
        zoom(
          e.deltaY > 0 ? 1.2 : 1 / 1.2,
          Math.max(0, Math.min(1, (e.offsetX - left) / plotW)),
        );
    };
    el.addEventListener("wheel", wheel, { passive: false });
    return () => el.removeEventListener("wheel", wheel);
  }, [current[0], current[1], left, plotW]);
  useEffect(() => {
    const el = canvas.current;
    if (!el) return;
    const [width, height] = size;
    const w = width - left - right,
      h = height - top - bottom;
    if (width <= 0 || height <= 0 || w <= 0 || h <= 0) return;
    const dpr = devicePixelRatio || 1;
    const targetW = Math.round(width * dpr);
    const targetH = Math.round(height * dpr);
    if (el.width !== targetW) el.width = targetW;
    if (el.height !== targetH) el.height = targetH;
    const ctx = el.getContext("2d")!;
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, width, height);
    const scales = new Map<string, [number, number]>();
    for (const unit of units) {
      const ids = visible.filter((c) => c.unit === unit).map((c) => c.id);
      let lo = Infinity,
        hi = -Infinity;
      for (const p of points)
        for (const id of ids) {
          const v = p.values[id];
          if (Number.isFinite(v)) {
            if (v < lo) lo = v;
            if (v > hi) hi = v;
          }
        }
      if (!Number.isFinite(lo)) {
        lo = 0;
        hi = 100;
      }
      const span = Math.max(hi - lo, 1) * 1.2 * yView.factor;
      const center = (lo + hi) / 2 + yView.offset * span;
      scales.set(unit, [center - span / 2, center + span / 2]);
    }
    const timeSpan = Math.max(1e-6, current[1] - current[0]);
    const x = (time: number) => left + ((time - current[0]) / timeSpan) * w;
    ctx.font = '11px "Segoe UI", "Microsoft YaHei", sans-serif';
    ctx.lineWidth = 1;
    for (let i = 0; i <= 5; i++) {
      const y = top + (i * h) / 5;
      ctx.strokeStyle = "#e7edf3";
      ctx.beginPath();
      ctx.moveTo(left, y);
      ctx.lineTo(width - right, y);
      ctx.stroke();
      for (let axis = 0; axis < Math.min(2, units.length); axis++) {
        const [lo, hi] = scales.get(units[axis])!;
        ctx.fillStyle = axis ? "#8a6e3f" : "#6b7f90";
        ctx.textAlign = axis ? "left" : "right";
        ctx.fillText(
          (hi - ((hi - lo) * i) / 5).toFixed(1),
          axis ? width - right + 10 : left - 12,
          y + 4,
        );
      }
      ctx.fillStyle = "#8293a2";
      ctx.textAlign = "center";
      ctx.fillText(
        (current[0] + (timeSpan * i) / 5).toFixed(1) + "s",
        left + (w * i) / 5,
        height - 12,
      );
    }
    ctx.textAlign = "left";
    ctx.fillStyle = "#6b7f90";
    ctx.fillText(units[0] || "", 8, 14);
    ctx.textAlign = "right";
    ctx.fillText(units.slice(1).join(" / "), width - 10, 14);
    ctx.save();
    ctx.beginPath();
    ctx.rect(left, top, w, h);
    ctx.clip();
    const polylines: CurvePolyline[] = [];
    ctx.font = '600 11px "Segoe UI", "Microsoft YaHei", sans-serif';
    for (const channel of visible) {
      const [lo, hi] = scales.get(channel.unit)!;
      const screenPts: Array<{ x: number; y: number }> = [];
      ctx.strokeStyle = channel.color;
      ctx.lineWidth = 1.8;
      ctx.beginPath();
      let move = true;
      for (const point of points) {
        const value = point.values[channel.id];
        if (!Number.isFinite(value)) {
          move = true;
          continue;
        }
        const py = top + ((hi - value) / (hi - lo)) * h,
          px = x(point.time);
        screenPts.push({ x: px, y: py });
        if (move) {
          ctx.moveTo(px, py);
          move = false;
        } else ctx.lineTo(px, py);
      }
      ctx.stroke();
      const p = points[points.length - 1];
      if (p && Number.isFinite(p.values[channel.id])) {
        ctx.fillStyle = channel.color;
        ctx.beginPath();
        ctx.arc(
          x(p.time),
          top + ((hi - p.values[channel.id]) / (hi - lo)) * h,
          3,
          0,
          Math.PI * 2,
        );
        ctx.fill();
      }
      if (screenPts.length > 0) {
        const tw = Math.ceil(ctx.measureText(channel.label).width);
        polylines.push({
          id: channel.id,
          text: channel.label,
          color: channel.color,
          points: screenPts,
          width: tw + 16,
          height: 18,
        });
      }
    }
    if (polylines.length > 0) {
      const avoidXs: number[] = [];
      if (pointA) avoidXs.push(x(pointA.time));
      if (pointB) avoidXs.push(x(pointB.time));
      const placedLabels = layoutCurveLabels(
        polylines,
        { left, top, width: w, height: h },
        { avoidXs, prevXFracs: prevLabelFracs.current, topReserve: 24, gap: 4 },
      );
      const nextFracs = new Map<string, number>();
      ctx.font = '600 11px "Segoe UI", "Microsoft YaHei", sans-serif';
      for (const lb of placedLabels) {
        nextFracs.set(lb.id, lb.xFrac);
        const cx = lb.boxX + lb.width / 2;
        const cy = lb.boxY + lb.height / 2;
        const dist = Math.hypot(cx - lb.anchorX, cy - lb.anchorY);
        if (dist > 6) {
          ctx.strokeStyle = lb.color;
          ctx.globalAlpha = 0.55;
          ctx.lineWidth = 1;
          ctx.beginPath();
          ctx.moveTo(lb.anchorX, lb.anchorY);
          ctx.lineTo(
            Math.max(lb.boxX, Math.min(lb.boxX + lb.width, lb.anchorX)),
            lb.anchorY < cy ? lb.boxY : lb.boxY + lb.height,
          );
          ctx.stroke();
          ctx.globalAlpha = 1;
        }
        ctx.fillStyle = lb.color;
        ctx.beginPath();
        ctx.arc(lb.anchorX, lb.anchorY, 2.5, 0, Math.PI * 2);
        ctx.fill();
        ctx.fillStyle = "rgba(255, 255, 255, 0.9)";
        ctx.strokeStyle = lb.color;
        ctx.lineWidth = 1;
        ctx.fillRect(lb.boxX, lb.boxY, lb.width, lb.height);
        ctx.strokeRect(lb.boxX, lb.boxY, lb.width, lb.height);
        ctx.fillStyle = lb.color;
        ctx.fillRect(lb.boxX, lb.boxY, 3, lb.height);
        ctx.fillStyle = "#2b4054";
        ctx.textAlign = "left";
        ctx.fillText(lb.text, lb.boxX + 7, lb.boxY + 13);
      }
      prevLabelFracs.current = nextFracs;
    }
    if (pointA && pointB) {
      const xa = x(pointA.time);
      const xb = x(pointB.time);
      const bandLo = Math.max(left, Math.min(xa, xb));
      const bandHi = Math.min(left + w, Math.max(xa, xb));
      if (bandHi > bandLo) {
        ctx.fillStyle = "rgba(39, 110, 208, 0.07)";
        ctx.fillRect(bandLo, top, bandHi - bandLo, h);
      }
    }
    const drawCursor = (
      sample: Sample | null,
      tag: string,
      color: string,
    ) => {
      if (!sample) return;
      const cx = x(sample.time);
      if (cx < left - 1 || cx > left + w + 1) return;
      ctx.strokeStyle = color;
      ctx.lineWidth = 1.5;
      ctx.setLineDash([5, 4]);
      ctx.beginPath();
      ctx.moveTo(cx, top);
      ctx.lineTo(cx, top + h);
      ctx.stroke();
      ctx.setLineDash([]);
      for (const channel of visible) {
        const val = sample.values[channel.id];
        if (!Number.isFinite(val)) continue;
        const [lo, hi] = scales.get(channel.unit)!;
        const cy = top + ((hi - val) / (hi - lo)) * h;
        ctx.fillStyle = "#ffffff";
        ctx.beginPath();
        ctx.arc(cx, cy, 4.5, 0, Math.PI * 2);
        ctx.fill();
        ctx.strokeStyle = channel.color;
        ctx.lineWidth = 2;
        ctx.stroke();
      }
      ctx.fillStyle = color;
      ctx.fillRect(cx - 10, top + 2, 20, 16);
      ctx.fillStyle = "#ffffff";
      ctx.font = '600 11px "Segoe UI", "Microsoft YaHei", sans-serif';
      ctx.textAlign = "center";
      ctx.fillText(tag, cx, top + 14);
    };
    drawCursor(pointA, "A", "#d63b52");
    drawCursor(pointB, "B", "#1d70d6");
    if (pointA && pointB) {
      const xa = x(pointA.time);
      const xb = x(pointB.time);
      const midX = Math.max(left + 44, Math.min(left + w - 44, (xa + xb) / 2));
      const dtText = `Δt ${pointB.time - pointA.time >= 0 ? "+" : ""}${(pointB.time - pointA.time).toFixed(2)}s`;
      ctx.font = '600 11px "Segoe UI", "Microsoft YaHei", sans-serif';
      const tw = ctx.measureText(dtText).width + 14;
      ctx.fillStyle = "rgba(255, 255, 255, 0.92)";
      ctx.strokeStyle = "#b8d0ee";
      ctx.lineWidth = 1;
      ctx.fillRect(midX - tw / 2, top + 2, tw, 18);
      ctx.strokeRect(midX - tw / 2, top + 2, tw, 18);
      ctx.fillStyle = "#235aa6";
      ctx.textAlign = "center";
      ctx.fillText(dtText, midX, top + 14);
    }
    if (hover && hover.x >= left && hover.x <= left + w) {
      ctx.strokeStyle = "#71899b";
      ctx.setLineDash([3, 4]);
      ctx.beginPath();
      ctx.moveTo(hover.x, top);
      ctx.lineTo(hover.x, top + h);
      ctx.stroke();
      ctx.setLineDash([]);
    }
    ctx.restore();
  }, [
    size,
    points,
    visible,
    units,
    left,
    right,
    current[0],
    current[1],
    yView,
    hover,
    pointA,
    pointB,
  ]);
  const hoverTime = hover
    ? current[0] +
      (Math.max(0, Math.min(1, (hover.x - left) / plotW))) *
        (current[1] - current[0])
    : null;
  const inspected =
    hoverTime !== null && points.length
      ? nearestSample(points, hoverTime)
      : latest;
  return (
    <div className="wb-chart">
      <div className="wb-chart-toolbar">
        <div className="wb-chart-presets">
          {[60, 300, 1800, 86400].map((s) => (
            <button
              className={!range && windowSec === s ? "selected" : ""}
              key={s}
              onClick={() => {
                setWindowSec(s);
                setRange(null);
              }}
            >
              {s < 3600 ? s / 60 + " 分钟" : "24 小时"}
            </button>
          ))}
        </div>
        <div className="wb-chart-actions">
          <button onClick={() => zoom(0.75)}>横轴＋</button>
          <button onClick={() => zoom(4 / 3)}>横轴－</button>
          <button
            onClick={() =>
              setYView((v) => ({ ...v, factor: clampZoomFactor(v.factor * 0.75) }))
            }
          >
            纵轴＋
          </button>
          <button
            onClick={() =>
              setYView((v) => ({
                ...v,
                factor: clampZoomFactor((v.factor * 4) / 3),
              }))
            }
          >
            纵轴－
          </button>
          <button
            onClick={() => {
              setRange(null);
              setYView({ factor: 1, offset: 0 });
            }}
          >
            实时跟随
          </button>
          <button
            data-testid="chart-toggle-all-btn"
            onClick={() =>
              setHidden(visible.length > 0 ? channels.map((c) => c.id) : [])
            }
          >
            {visible.length > 0 ? "关闭全部曲线" : "显示全部曲线"}
          </button>
          <button
            data-testid="chart-measure-btn"
            className={measureMode ? "selected" : ""}
            onClick={() => {
              if (measureMode) {
                setMeasureMode(false);
                setCursorTimes([null, null]);
              } else {
                setMeasureMode(true);
              }
            }}
          >
            {measureMode ? "退出双点测量" : "双点测量"}
          </button>
          {onExport && <button onClick={onExport}>导出 CSV</button>}
          {onClear && (
            <button
              onClick={() => {
                onClear();
                setRange(null);
                setYView({ factor: 1, offset: 0 });
                setCursorTimes([null, null]);
              }}
            >
              清空
            </button>
          )}
        </div>
      </div>
      <div className="wb-chart-legend">
        {channels.map((c) => (
          <button
            key={c.id}
            className={hidden.includes(c.id) ? "hidden-series" : ""}
            onClick={() =>
              setHidden((ids) =>
                ids.includes(c.id)
                  ? ids.filter((id) => id !== c.id)
                  : [...ids, c.id],
              )
            }
          >
            <i style={{ background: c.color }} />
            {c.label}
            <strong>
              {Number.isFinite(inspected?.values[c.id])
                ? inspected!.values[c.id].toFixed(1)
                : "—"}
              <small>{c.unit}</small>
            </strong>
          </button>
        ))}
      </div>
      <div className="wb-chart-plot">
        <canvas
          ref={canvas}
          onDoubleClick={() => {
            if (measureMode) return;
            setRange(null);
            setYView({ factor: 1, offset: 0 });
          }}
          onPointerDown={(e) => {
            const rect = e.currentTarget.getBoundingClientRect();
            const px = e.clientX - rect.left;
            e.currentTarget.setPointerCapture(e.pointerId);
            const timeSpan = Math.max(1e-6, current[1] - current[0]);
            const timeToPx = (t: number) =>
              left + ((t - current[0]) / timeSpan) * plotW;
            let kind: "pan" | "cursorA" | "cursorB" = "pan";
            if (measureMode) {
              const distA = pointA ? Math.abs(px - timeToPx(pointA.time)) : Infinity;
              const distB = pointB ? Math.abs(px - timeToPx(pointB.time)) : Infinity;
              if (distA <= 12 && distA <= distB) kind = "cursorA";
              else if (distB <= 12) kind = "cursorB";
            }
            dragging.current = {
              kind,
              x: e.clientX,
              y: e.clientY,
              moved: false,
              range: current,
              offset: yView.offset,
            };
          }}
          onPointerMove={(e) => {
            const rect = e.currentTarget.getBoundingClientRect();
            const px = e.clientX - rect.left;
            const py = e.clientY - rect.top;
            setHover({ x: px, y: py });
            const d = dragging.current;
            if (!d) return;
            if (Math.abs(e.clientX - d.x) > 4 || Math.abs(e.clientY - d.y) > 4) {
              d.moved = true;
            }
            if (d.kind === "cursorA" || d.kind === "cursorB") {
              const ratio = Math.max(0, Math.min(1, (px - left) / plotW));
              const t = current[0] + ratio * (current[1] - current[0]);
              const snapped = findNearestBufferSample(buffer, t);
              if (snapped) {
                setCursorTimes((prev) =>
                  d.kind === "cursorA" ? [snapped.time, prev[1]] : [prev[0], snapped.time],
                );
              }
              return;
            }
            if (d.moved) {
              const dx =
                ((e.clientX - d.x) / plotW) * (d.range[1] - d.range[0]);
              setRange([d.range[0] - dx, d.range[1] - dx]);
              setYView((v) => ({
                ...v,
                offset: d.offset + (e.clientY - d.y) / plotH,
              }));
            }
          }}
          onPointerUp={(e) => {
            const d = dragging.current;
            dragging.current = null;
            if (!d || d.moved || d.kind !== "pan" || !measureMode || !buffer.length) {
              return;
            }
            const rect = e.currentTarget.getBoundingClientRect();
            const px = e.clientX - rect.left;
            if (px < left || px > left + plotW) return;
            const ratio = Math.max(0, Math.min(1, (px - left) / plotW));
            const t = current[0] + ratio * (current[1] - current[0]);
            const snapped = findNearestBufferSample(buffer, t);
            if (!snapped) return;
            setCursorTimes((prev) => {
              if (prev[0] === null || prev[1] !== null) {
                return [snapped.time, null];
              }
              return [prev[0], snapped.time];
            });
          }}
          onPointerCancel={() => {
            dragging.current = null;
          }}
          onPointerLeave={() => {
            if (!dragging.current) setHover(null);
          }}
        />
        {!buffer.length && (
          <div className="wb-chart-empty">
            <span>∿</span>
            <strong>{emptyText}</strong>
            <small>连接设备后，采样数据会显示在这里</small>
          </div>
        )}
        {buffer.length > 0 && visible.length === 0 && (
          <div className="wb-chart-empty">
            <strong>已关闭全部曲线</strong>
            <small>点击上方图例按需开启通道，或点击「显示全部曲线」</small>
          </div>
        )}
        {hover && buffer.length > 0 && inspected && (
          <div className="wb-chart-cursor">
            {inspected.time.toFixed(2)} s · {range ? "历史视图" : "实时视图"}
          </div>
        )}
      </div>
      {measureMode && (
        <div className="wb-measure-panel" data-testid="chart-measure-panel">
          <div className="wb-measure-header">
            <div className="wb-measure-x">
              {measurement ? (
                <>
                  <span className="wb-tag-a">A: {measurement.tA.toFixed(2)} s</span>
                  <span className="wb-tag-b">B: {measurement.tB.toFixed(2)} s</span>
                  <strong data-testid="chart-measure-dt">
                    横轴 Δt = {formatDurationSec(measurement.dt)}
                  </strong>
                  <small>区间 {measurement.sampleCount.toLocaleString()} 点（拖动 A/B 线可微调）</small>
                </>
              ) : pointA ? (
                <>
                  <span className="wb-tag-a">A: {pointA.time.toFixed(2)} s</span>
                  <span>请在曲线图上点击第 2 个点（B）完成测量</span>
                </>
              ) : (
                <span>双点测量已开启：请在曲线图上依次点击点 A 和点 B（空白处拖动仍可平移）</span>
              )}
            </div>
            <div className="wb-measure-controls">
              {pointA && pointB && (
                <button
                  onClick={() => setCursorTimes([pointB.time, pointA.time])}
                >
                  交换 A/B
                </button>
              )}
              {(pointA || pointB) && (
                <button onClick={() => setCursorTimes([null, null])}>
                  清除标点
                </button>
              )}
            </div>
          </div>
          {measurement && measurement.channels.length > 0 && (
            <div className="wb-measure-table-wrap">
              <table className="wb-measure-table">
                <thead>
                  <tr>
                    <th>纵轴通道</th>
                    <th>点 A</th>
                    <th>点 B</th>
                    <th>ΔY (B - A)</th>
                    <th>变化率 (ΔY/Δt)</th>
                    <th>最小</th>
                    <th>最大</th>
                    <th>峰峰值</th>
                    <th>均值</th>
                  </tr>
                </thead>
                <tbody>
                  {measurement.channels.map((ch) => {
                    const fmt = (v: number | null, digits = 1) =>
                      v === null ? "—" : v.toFixed(digits);
                    const fmtSigned = (v: number | null, digits = 1) =>
                      v === null
                        ? "—"
                        : `${v >= 0 ? "+" : ""}${v.toFixed(digits)}`;
                    const slopeDigits = ch.unit === "RPM" ? 1 : 3;
                    return (
                      <tr key={ch.id}>
                        <td>
                          <i style={{ background: ch.color }} />
                          {ch.label}
                          <small>{ch.unit}</small>
                        </td>
                        <td>{fmt(ch.yA)}</td>
                        <td>{fmt(ch.yB)}</td>
                        <td className="wb-measure-strong">
                          {fmtSigned(ch.dy)} {ch.unit}
                        </td>
                        <td className="wb-measure-strong">
                          {ch.slopePerSec === null
                            ? "—"
                            : `${fmtSigned(ch.slopePerSec, slopeDigits)} ${ch.unit}/s`}
                        </td>
                        <td>{fmt(ch.min)}</td>
                        <td>{fmt(ch.max)}</td>
                        <td>{fmt(ch.peakToPeak)}</td>
                        <td>{fmt(ch.avg)}</td>
                      </tr>
                    );
                  })}
                </tbody>
              </table>
            </div>
          )}
        </div>
      )}
      <div className="wb-chart-footer">
        <span className={range ? "" : "live"}>
          {range ? "已暂停跟随" : "● 实时跟随"} · 滚轮缩放时间 / Ctrl +
          滚轮缩放数值 / 拖动平移 / 双击复位
        </span>
        <span>
          {buffer.length.toLocaleString()} / {buffer.capacity.toLocaleString()}{" "}
          点
          {earliest && latest
            ? ` · ${(latest.time - earliest.time).toFixed(1)} s`
            : ""}
        </span>
      </div>
    </div>
  );
}
