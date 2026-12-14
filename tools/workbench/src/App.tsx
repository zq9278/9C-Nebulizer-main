import { useEffect, useState } from "react";
import {
  Activity,
  SlidersHorizontal,
  Wrench,
  ChartNoAxesCombined,
  Upload,
  Layers,
  ScrollText,
  Box,
  ChevronRight,
  Radio,
  Sparkles,
  Wind,
} from "lucide-react";
import {
  project,
  states,
  phases,
  faultLabel,
  mistFaultLabel,
} from "./projects/nebulizer";
import { init, useWorkbenchSelector, shallowEqual } from "./core/store";
import {
  ConnectionPanel,
  useConnectionOptions,
} from "./modules/connection/ConnectionPanel";
import { Monitor } from "./modules/monitor/Monitor";
import { Parameters } from "./modules/parameters/Parameters";
import { ParametersProvider } from "./modules/parameters/model";
import { Maintenance } from "./modules/maintenance/Maintenance";
import { Trends } from "./modules/trends/Trends";
import { Installation } from "./modules/installation/Installation";
import { Logs } from "./modules/logs/Logs";
import { Stability } from "./modules/Stability";
import { AutoTune } from "./modules/autotune/AutoTune";
import { FanBlockageTest } from "./modules/fan/FanBlockageTest";
import { Panel, Badge } from "./components/ui";
const modules = [
  { id: "overview", label: "设备概览", en: "Overview", icon: Box },
  { id: "monitor", label: "设备调试工作台", en: "Diagnostics", icon: Activity },
  { id: "autotune", label: "热控自动整定", en: "Auto-Tune", icon: Sparkles },
  { id: "fan_test", label: "堵口转速标定", en: "Fan Blockage", icon: Wind },
  {
    id: "parameters",
    label: "参数调试",
    en: "Parameters",
    icon: SlidersHorizontal,
  },
  { id: "maintenance", label: "维护控制", en: "Maintenance", icon: Wrench },
  {
    id: "trends",
    label: "曲线与采集",
    en: "Time series",
    icon: ChartNoAxesCombined,
  },
  { id: "update", label: "串口升级", en: "App update", icon: Upload },
  { id: "factory", label: "主控 PCBA 烧录", en: "Factory flash", icon: Layers },
  { id: "mist", label: "雾化 PCBA 烧录", en: "Mist board flash", icon: Layers },
  {
    id: "stability",
    label: "稳定性测试",
    en: "Stability",
    icon: ChartNoAxesCombined,
  },
  { id: "logs", label: "事件与日志", en: "Event logs", icon: ScrollText },
  { id: "about", label: "项目与模块", en: "Workspace", icon: Box },
];

function HeadingMeta() {
  const meta = useWorkbenchSelector(
    (s) => ({
      uptime_ms: s.snapshot?.uptime_ms ?? null,
      connected: s.connected,
      fresh: s.fresh,
    }),
    shallowEqual,
  );
  return (
    <div className="heading-meta">
      <Radio size={15} />
      {meta.uptime_ms !== null
        ? `设备运行 ${(meta.uptime_ms / 1000).toFixed(1)} s`
        : "等待设备数据"}
      {meta.uptime_ms !== null && !meta.connected && <Badge>历史采样</Badge>}
      {meta.uptime_ms !== null && meta.connected && !meta.fresh && (
        <Badge>数据过期</Badge>
      )}
    </div>
  );
}

function OverviewPanel() {
  const view = useWorkbenchSelector(
    (s) => ({
      connected: s.connected,
      mode: s.mode,
      control: !!s.snapshot?.control,
      runtime: s.snapshot?.runtime ?? null,
    }),
    shallowEqual,
  );
  const r = view.runtime;
  return (
    <Panel title={project.name} description="主控身份与现场连接状态">
      <dl className="identity-grid">
        <dt>主控型号</dt>
        <dd>
          <code>{project.chip}</code>
        </dd>
        <dt>连接状态</dt>
        <dd>
          {view.connected
            ? `${view.mode === "serial" ? "USART1 串口" : "SWD 调试"} · ${view.control ? "控制中" : "观察模式"}`
            : "未连接"}
        </dd>
        <dt>当前运行状态</dt>
        <dd>
          {r
            ? `${states[r.state] || `状态 ${r.state}`} · ${phases[r.phase] || "待机"}`
            : "—"}
        </dd>
        <dt>设备故障 / 雾化板</dt>
        <dd>
          {r
            ? `${faultLabel(r.fault)} · 雾化板${r.mist_online ? "在线" : "离线"}（${mistFaultLabel(r.mist_fault)}）`
            : "—"}
        </dd>
        <dt>关键温度</dt>
        <dd>
          {r
            ? `出口 PB11 ${(r.temperatures[0] / 10).toFixed(1)}°C · 保护 PB12 ${(r.temperatures[2] / 10).toFixed(1)}°C · 锅壁(加热源) PA5 ${(r.temperatures[3] / 10).toFixed(1)}°C · 锅底 PB10 ${(r.temperatures[1] / 10).toFixed(1)}°C`
            : "—"}
        </dd>
        <dt>实测固件版本</dt>
        <dd>—</dd>
        <dt>实测硬件版本</dt>
        <dd>—</dd>
        <dt>支持能力</dt>
        <dd>DAPLink / J-Link SWD、USART1、工厂烧录、雾化板烧录、App 串口升级</dd>
      </dl>
      <p className="panel-note">
        当前调试协议未提供独立的固件和硬件版本字段；主控板采用裸机确定性主循环并内置独立看门狗与双口过温保护。
      </p>
    </Panel>
  );
}

export default function App() {
  const s = useWorkbenchSelector(
    (state) => ({
      ready: state.ready,
      connected: state.connected,
      control: !!state.snapshot?.control,
      mode: state.mode,
      error: state.error,
      eventCount: state.events.length,
    }),
    shallowEqual,
  );
  const [page, setPage] = useState("overview"),
    [tool, setTool] = useState("monitor"),
    [options, setOptions] = useConnectionOptions();
  useEffect(init, []);
  const current = modules.find((m) => m.id === page)!;
  return (
    <ParametersProvider>
      <div className="app-shell">
        <aside className="sidebar">
          <div className="brand">
            <span className="brand-mark">
              n<span>·</span>
            </span>
            <div>
              <strong>{project.studio}</strong>
              <small>设备调试工作台</small>
            </div>
          </div>
          <div className="workspace-card">
            <span className="workspace-icon">
              <Box size={18} />
            </span>
            <div>
              <strong>{project.name}</strong>
              <small>{project.chip}</small>
            </div>
            <ChevronRight size={14} />
          </div>
          <div className="nav-caption">
            工作空间 <span>WORKSPACE</span>
          </div>
          <nav>
            {modules
              .filter((m) => !["parameters", "maintenance", "trends"].includes(m.id))
              .map((m) => (
                <button
                  key={m.id}
                  title={m.label}
                  data-testid={"nav-" + m.id}
                  className={page === m.id ? "active" : ""}
                  onClick={() => setPage(m.id)}
                >
                  <m.icon size={18} />
                  <span>{m.label}</span>
                  {m.id === "logs" && s.eventCount > 0 && (
                    <small>{s.eventCount}</small>
                  )}
                  {page === m.id && <i />}
                </button>
              ))}
          </nav>
          <div className="sidebar-footer">
            <span className="status-orb" />
            本地硬件服务{" "}
            <Badge tone={s.ready ? "green" : "neutral"}>
              {s.ready ? "就绪" : "未就绪"}
            </Badge>
            <p>
              Electron · 模块化工作台
              <br />v{project.version}
            </p>
          </div>
        </aside>
        <div className="main-shell">
          <header className="topbar">
            <div className="breadcrumb">
              <span>{project.name}</span>
              <ChevronRight size={13} />
              <strong>{current.label}</strong>
            </div>
            <div className="topbar-status">
              <span
                className={"connection-dot " + (s.connected ? "connected" : "")}
              />
              {s.connected
                ? s.control
                  ? "上位机控制中"
                  : "实时观测 · 设备屏可控"
                : "设备未连接"}
              <i />
              <span className="project-chip">{project.chip}</span>
            </div>
          </header>
          <main>
            <div className="page-heading">
              <div>
                <h1>{current.label}</h1>
              </div>
              <HeadingMeta />
            </div>
            {s.error && <div className="error-banner">{s.error}</div>}
            {page !== "logs" && page !== "about" && (
              <ConnectionPanel
                key={page === "mist" ? "mist-probe" : "device-connection"}
                options={options}
                onChange={setOptions}
                probeOnly={page === "mist"}
              />
            )}
            <div className="page-content">
              {page === "overview" && <OverviewPanel />}
              {page === "monitor" && (
                <>
                  <div className="workbench-tabs" aria-label="调试工具">
                    {modules
                      .filter((m) =>
                        ["monitor", "trends", "parameters", "maintenance"].includes(
                          m.id,
                        ),
                      )
                      .map((m) => (
                        <button
                          key={m.id}
                          data-testid={"tool-" + m.id}
                          aria-pressed={tool === m.id}
                          className={tool === m.id ? "primary" : ""}
                          onClick={() => setTool(m.id)}
                        >
                          <m.icon size={16} />
                          {m.id === "monitor" ? "实时监控" : m.label}
                        </button>
                      ))}
                  </div>
                  {tool === "monitor" && <Monitor />}
                  {tool === "trends" && <Trends />}
                  {tool === "parameters" && <Parameters />}
                  {tool === "maintenance" && <Maintenance />}
                </>
              )}
              {page === "factory" && (
                <Installation
                  key="factory"
                  kind="factory"
                  options={options}
                  onElf={(elf) => setOptions({ ...options, elf })}
                />
              )}
              {page === "mist" && (
                <Installation
                  key="mist"
                  kind="mist"
                  options={options}
                  onElf={() => {}}
                />
              )}
              {page === "update" && (
                <Installation
                  key="update"
                  kind="update"
                  options={options}
                  onElf={() => {}}
                />
              )}
              {page === "logs" && <Logs />}
              <div hidden={page !== "autotune"}>
                <AutoTune visible={page === "autotune"} />
              </div>
              <div hidden={page !== "fan_test"}>
                <FanBlockageTest visible={page === "fan_test"} />
              </div>
              <div hidden={page !== "stability"}>
                <Stability visible={page === "stability"} />
              </div>
              {page === "about" && (
                <Panel
                  title="项目与可复用模块"
                  description="业务协议位于项目适配层，通用模块不依赖 STM32 或雾化器字段"
                >
                  <div className="module-map">
                    {[
                      [
                        "@workbench/core",
                        "采样环形缓冲、通道定义、CSV 导入导出与桌面 API 契约",
                      ],
                      [
                        "@workbench/charts",
                        "通用 Canvas 时序图：缩放、平移、多单位轴、尖峰保留",
                      ],
                      ["modules / connection", "连接配置与探针 / 串口选择"],
                      [
                        "modules / parameters",
                        "独立编辑区、JSON 参数、批次应答与设备读回",
                      ],
                      [
                        "modules / installation",
                        "镜像检查、确认、进度、取消与恢复提示",
                      ],
                      ["modules / logs", "事件筛选、搜索与 CSV 导出"],
                      [
                        "projects / nebulizer",
                        "9C 设备模型、命令构建、单位换算和通道映射",
                      ],
                      [
                        "backend / server.py",
                        "无 Qt 的硬件服务：SWD、串口、升级、烧录",
                      ],
                    ].map(([a, b]) => (
                      <div key={a}>
                        <code>{a}</code>
                        <p>{b}</p>
                      </div>
                    ))}
                  </div>
                  <p className="panel-note">
                    界面、构建及模拟测试不替代实机验收。工厂烧录覆盖
                    Boot，串口升级仅更新
                    App。曲线组件只消费通道与时序采样，可独立用于其他项目。
                  </p>
                </Panel>
              )}
            </div>
            <footer className="main-footer">
              <span>
                9C NEBULIZER · {s.mode === "serial" ? "USART1" : "SWD"}{" "}
                WORKSPACE
              </span>
              <span>数据以设备实际反馈为准</span>
            </footer>
          </main>
        </div>
      </div>
    </ParametersProvider>
  );
}
