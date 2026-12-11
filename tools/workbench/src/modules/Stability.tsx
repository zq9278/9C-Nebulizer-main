import { useEffect, useRef, useState } from "react";
import {
  api,
  useWorkbenchSelector,
  getWorkbenchState,
  log,
} from "../core/store";
import { channels, toSample } from "../projects/nebulizer";
import { Panel, Field, Badge, errorMessage } from "../components/ui";
import { Trends } from "./trends/Trends";

export function Stability({ visible = true }: { visible?: boolean }) {
  const connected = useWorkbenchSelector((s) => s.connected);
  const [channel, setChannel] = useState(channels[0].id);
  const [minutes, setMinutes] = useState(10);
  const [low, setLow] = useState(0);
  const [high, setHigh] = useState(60);
  const [timeout, setTimeoutSeconds] = useState(3);
  const [running, setRunning] = useState(false);
  const [result, setResult] = useState("");
  const [events, setEvents] = useState<string[]>([]);
  const [stats, setStats] = useState({
    count: 0,
    min: Infinity,
    max: -Infinity,
    sum: 0,
  });
  const [elapsed, setElapsed] = useState(0);
  const [error, setError] = useState("");
  const run = useRef({
    start: 0,
    seen: 0,
    sequence: -1,
    alarm: "",
    failed: false,
  });

  useEffect(() => {
    if (!running) return;
    const measureUnit =
      channels.find((c) => c.id === channel)?.unit ?? "";
    const timer = window.setInterval(() => {
      const now = performance.now();
      const r = run.current;
      const cur = getWorkbenchState();
      const sample = cur.snapshot;
      const seconds = (now - r.start) / 1000;
      setElapsed(seconds);
      let alarm = r.alarm;
      let detail = "";
      if (cur.connected && sample && sample.sequence !== r.sequence) {
        const value = toSample(sample).values[channel];
        r.sequence = sample.sequence;
        r.seen = now;
        if (value < low || value > high) {
          alarm = "测点超限";
          detail = ` (${value.toFixed(2)} ${measureUnit})`;
        } else {
          alarm = "";
        }
        setStats((s) => ({
          count: s.count + 1,
          min: Math.min(s.min, value),
          max: Math.max(s.max, value),
          sum: s.sum + value,
        }));
      }
      if (!cur.connected || now - r.seen >= timeout * 1000) {
        alarm = "通信超时或断连";
        detail = "";
      }
      if (alarm && alarm !== r.alarm) {
        r.failed = true;
        setEvents((rows) =>
          [...rows, `${seconds.toFixed(1)} s · ${alarm}${detail}`].slice(-2000),
        );
      }
      r.alarm = alarm;
      if (seconds >= minutes * 60) {
        setRunning(false);
        setResult(r.failed || r.seen === r.start ? "未通过" : "通过");
      }
    }, 100);
    return () => window.clearInterval(timer);
  }, [running, channel, low, high, timeout, minutes]);

  const measure = channels.find((c) => c.id === channel)!;
  const summary = stats.count
    ? `采样 ${stats.count} 次 · 最低 ${stats.min.toFixed(2)} · 最高 ${stats.max.toFixed(2)} · 均值 ${(stats.sum / stats.count).toFixed(2)} ${measure.unit}`
    : "等待有效采样";

  async function exportReport() {
    setError("");
    try {
      const report = [
        measure.label,
        `范围 ${low}–${high} ${measure.unit}`,
        `时长 ${elapsed.toFixed(1)} s`,
        `结论：${result}`,
        summary,
        ...events,
      ].join("\r\n");
      const saved = await api.saveFile(
        "nebulizer-stability.txt",
        "\uFEFF" + report,
      );
      if (saved) log("已导出稳定性测试报告：" + saved);
    } catch (e) {
      setError(errorMessage(e));
    }
  }

  return (
    <div className="page-stack">
      <Panel
        title="稳定性测试"
        description="对选定测点记录全程统计、越限和通信异常（切换页面不中断计时）"
        actions={
          <Badge
            tone={
              running
                ? "amber"
                : result === "通过"
                  ? "green"
                  : result === "未通过"
                    ? "red"
                    : "neutral"
            }
          >
            {running ? "测试中" : result || "待测试"}
          </Badge>
        }
      >
        <div className="stability-form">
          <Field label="测点">
            <select
              disabled={running}
              value={channel}
              onChange={(e) => setChannel(e.target.value)}
            >
              {channels.map((c) => (
                <option key={c.id} value={c.id}>
                  {c.label} · {c.unit}
                </option>
              ))}
            </select>
          </Field>
          {(
            [
              ["时长（分钟）", minutes, setMinutes],
              ["下限", low, setLow],
              ["上限", high, setHigh],
              ["通信超时（秒）", timeout, setTimeoutSeconds],
            ] as const
          ).map(([label, value, set]) => (
            <Field key={label} label={label}>
              <input
                type="number"
                disabled={running}
                value={Number.isFinite(value) ? value : ""}
                onChange={(e) => set(e.target.valueAsNumber)}
              />
            </Field>
          ))}
        </div>
        <div className="workbench-tabs">
          <button
            className="primary"
            disabled={
              running ||
              !connected ||
              ![low, high, minutes, timeout].every(Number.isFinite) ||
              low >= high ||
              minutes <= 0 ||
              timeout <= 0
            }
            onClick={() => {
              const now = performance.now();
              const snap = getWorkbenchState().snapshot;
              run.current = {
                start: now,
                seen: now,
                sequence: snap?.sequence ?? -1,
                alarm: "",
                failed: false,
              };
              setStats({ count: 0, min: Infinity, max: -Infinity, sum: 0 });
              setEvents([]);
              setElapsed(0);
              setResult("");
              setError("");
              setRunning(true);
            }}
          >
            开始测试
          </button>
          <button
            disabled={!running}
            onClick={() => {
              setRunning(false);
              setResult("已停止");
            }}
          >
            停止测试
          </button>
          <button disabled={running || !result} onClick={() => void exportReport()}>
            导出报告
          </button>
        </div>
        {error && <div className="error-text">{error}</div>}
        <p className="panel-note">
          {elapsed.toFixed(1)} s · {running ? "测试中" : result || "待测试"} ·{" "}
          {summary}
        </p>
        {events.length > 0 && (
          <pre className="task-output">{events.join("\n")}</pre>
        )}
      </Panel>
      {visible && <Trends />}
    </div>
  );
}
