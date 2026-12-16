import { useEffect, useRef, useState } from "react";
import { Circle, FolderOpen, Maximize2, Minimize2, Square } from "lucide-react";
import { TimeSeriesChart } from "@workbench/charts";
import { SampleBuffer, samplesCsv, parseSamplesCsv } from "@workbench/core";
import {
  api,
  useWorkbenchSelector,
  shallowEqual,
  samples,
  clearSamples,
  setRecording,
  log,
} from "../../core/store";
import { channels } from "../../projects/nebulizer";
import { Panel, Badge, errorMessage } from "../../components/ui";
export function Trends({ compact = false }: { compact?: boolean }) {
  const s = useWorkbenchSelector(
    (state) => ({
      connected: state.connected,
      fresh: state.fresh,
      recording: state.recording,
      revision: state.revision,
      hasSnapshot: !!state.snapshot,
    }),
    shallowEqual,
  );
  const [error, setError] = useState("");
  const [history, setHistory] = useState<SampleBuffer | null>(null);
  const [fullscreen, setFullscreen] = useState(false);
  const osFullscreenRef = useRef(false);

  function enterFullscreen() {
    setFullscreen(true);
    const root = document.documentElement;
    if (typeof root.requestFullscreen === "function" && !document.fullscreenElement) {
      root
        .requestFullscreen()
        .then(() => {
          osFullscreenRef.current = true;
        })
        .catch(() => {
          osFullscreenRef.current = false;
        });
    }
  }

  function exitFullscreen() {
    setFullscreen(false);
    if (document.fullscreenElement && typeof document.exitFullscreen === "function") {
      osFullscreenRef.current = false;
      void document.exitFullscreen().catch(() => {});
    }
  }

  function toggleFullscreen() {
    if (fullscreen) exitFullscreen();
    else enterFullscreen();
  }

  useEffect(() => {
    const onFsChange = () => {
      if (!document.fullscreenElement && osFullscreenRef.current) {
        osFullscreenRef.current = false;
        setFullscreen(false);
      }
    };
    document.addEventListener("fullscreenchange", onFsChange);
    return () => {
      document.removeEventListener("fullscreenchange", onFsChange);
      if (osFullscreenRef.current && document.fullscreenElement) {
        osFullscreenRef.current = false;
        void document.exitFullscreen?.().catch(() => {});
      }
    };
  }, []);

  useEffect(() => {
    if (!fullscreen) return;
    const prevOverflow = document.body.style.overflow;
    document.body.style.overflow = "hidden";
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape") {
        e.preventDefault();
        exitFullscreen();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => {
      document.body.style.overflow = prevOverflow;
      window.removeEventListener("keydown", onKeyDown);
    };
  }, [fullscreen]);

  async function loadHistory(file: File) {
    try {
      if (file.size > 50_000_000) throw Error("CSV 超过 50 MB");
      const buffer = parseSamplesCsv(await file.text(), channels);
      setError("");
      setHistory(buffer);
      log(`已加载离线 CSV：${file.name}（${buffer.length.toLocaleString()} 点）`);
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  async function exportCsv() {
    setError("");
    try {
      const saved = await api.saveFile(
        "nebulizer_trend.csv",
        "\uFEFF" + samplesCsv(samples, channels),
      );
      if (saved) log("已导出趋势 CSV：" + saved);
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  async function record() {
    setError("");
    try {
      if (s.recording) {
        await api.recording("stop");
        setRecording(false);
        log("连续 CSV 记录已停止");
      } else {
        const result = await api.recording(
          "start",
          samplesCsv([], channels) + "\r\n",
        );
        if (result) {
          setRecording(true);
          log("连续 CSV 记录：" + result);
        }
      }
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  return (
    <Panel
      title={compact ? "实时曲线" : "曲线与采集"}
      description={
        fullscreen
          ? "全屏曲线视图 · 按 Esc 或点击「退出全屏」返回"
          : "多通道时序数据 · 温度 / 输出 / 误差"
      }
      className={
        fullscreen
          ? "chart-panel fullscreen"
          : compact
            ? "chart-panel compact"
            : "chart-panel"
      }
      actions={
        <>
          <Badge tone={!history && s.connected && s.fresh ? "green" : "neutral"}>
            {history
              ? "离线回放"
              : s.connected && s.fresh
                ? "在线采集"
                : s.connected && s.hasSnapshot
                  ? "数据过期"
                  : s.hasSnapshot
                    ? "历史采集"
                    : "等待采样"}
          </Badge>
          {history ? (
            <button onClick={() => setHistory(null)}>返回实时</button>
          ) : (
            <label className="file-button">
              <FolderOpen size={12} />
              打开 CSV
              <input
                type="file"
                accept=".csv"
                onChange={(e) => {
                  const file = e.target.files?.[0];
                  e.target.value = "";
                  if (file) void loadHistory(file);
                }}
              />
            </label>
          )}
          <button className={s.recording ? "recording" : ""} onClick={record}>
            {s.recording ? <Square size={12} /> : <Circle size={12} />}{" "}
            {s.recording ? "停止记录" : "记录 CSV"}
          </button>
          <button
            data-testid="chart-fullscreen-btn"
            className={fullscreen ? "primary" : ""}
            onClick={toggleFullscreen}
            title={fullscreen ? "退出全屏 (Esc)" : "全屏查看曲线"}
          >
            {fullscreen ? <Minimize2 size={12} /> : <Maximize2 size={12} />}{" "}
            {fullscreen ? "退出全屏" : "全屏"}
          </button>
        </>
      }
    >
      {error && <div className="error-text">{error}</div>}
      <TimeSeriesChart
        key={history ? "history" : "live"}
        buffer={history ?? samples}
        channels={channels}
        revision={history ? history.length : s.revision}
        onExport={history ? undefined : exportCsv}
        onClear={history ? undefined : clearSamples}
        storageKey="nebulizer/channels-v4"
        defaultHidden={["error", "fanError", "heatI", "fanI"]}
      />
    </Panel>
  );
}
