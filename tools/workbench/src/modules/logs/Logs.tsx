import { useMemo, useState } from "react";
import { Search, Download, Trash2 } from "lucide-react";
import {
  api,
  useWorkbenchSelector,
  shallowEqual,
  clearLogs,
  log,
} from "../../core/store";
import { Panel, Badge, Empty, errorMessage } from "../../components/ui";
import { csvCell } from "@workbench/core";
const levelLabel: Record<string, string> = {
  error: "错误",
  event: "事件",
  info: "信息",
};
export function Logs() {
  const { logs, events } = useWorkbenchSelector(
    (s) => ({ logs: s.logs, events: s.events }),
    shallowEqual,
  );
  const [filter, setFilter] = useState(""),
    [kind, setKind] = useState("all"),
    [error, setError] = useState("");
  const rows = useMemo(() => {
    const query = filter.trim().toLowerCase();
    const source = kind === "event" ? events : logs;
    const filtered = source.filter(
      (x) =>
        (kind === "all" || kind === "event" || x.level === kind) &&
        (!query || x.message.toLowerCase().includes(query)),
    );
    return kind === "event"
      ? filtered.slice(0, 2000)
      : filtered.slice(-2000).reverse();
  }, [logs, events, kind, filter]);
  async function exportLogs() {
    setError("");
    try {
      const saved = await api.saveFile(
        "workbench_logs.csv",
        "\uFEFFtime,level,message\r\n" +
          logs
            .map((r) => [r.time, r.level, r.message].map(csvCell).join(","))
            .join("\r\n"),
      );
      if (saved) log("已导出日志 CSV：" + saved);
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  return (
    <Panel
      title="事件与日志"
      description="设备反馈、操作应答与安装过程"
      actions={
        <>
          <Badge>{logs.length.toLocaleString()} 条</Badge>
          <button onClick={exportLogs}>
            <Download size={14} />
            导出 CSV
          </button>
          <button onClick={clearLogs}>
            <Trash2 size={14} />
            清空
          </button>
        </>
      }
    >
      <div className="log-filters">
        <div className="search-input">
          <Search size={15} />
          <input
            value={filter}
            onChange={(e) => setFilter(e.target.value)}
            placeholder="搜索日志内容…"
          />
        </div>
        <select value={kind} onChange={(e) => setKind(e.target.value)}>
          <option value="all">全部级别</option>
          <option value="error">错误</option>
          <option value="event">设备事件</option>
          <option value="info">操作信息</option>
        </select>
      </div>
      {error && <div className="error-text">{error}</div>}
      {!rows.length ? (
        <Empty
          title="暂无日志"
          description="连接设备或执行操作后，日志会显示在这里"
        />
      ) : (
        <div className="log-table">
          <div className="log-table-header">
            <span>时间</span>
            <span>级别</span>
            <span>内容</span>
          </div>
          {rows.map((r, i) => (
            <div className="log-table-row" key={r.id ?? `${r.time}-${i}`}>
              <time>
                {new Date(r.time).toLocaleTimeString("zh-CN", {
                  hour12: false,
                })}
              </time>
              <Badge
                tone={
                  r.level === "error"
                    ? "red"
                    : r.level === "event"
                      ? "green"
                      : "neutral"
                }
              >
                {levelLabel[r.level] ?? r.level.toUpperCase()}
              </Badge>
              <p>{r.message}</p>
            </div>
          ))}
        </div>
      )}
    </Panel>
  );
}
