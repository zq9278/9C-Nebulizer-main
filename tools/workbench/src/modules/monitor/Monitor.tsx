import { useState } from "react";
import {
  Play,
  Pause,
  Square,
  ShieldCheck,
  Unlock,
  Thermometer,
  Wind,
  Activity,
} from "lucide-react";
import {
  useWorkbenchSelector,
  shallowEqual,
  batch,
  canControl,
} from "../../core/store";
import {
  cmd,
  states,
  phases,
  levelLabels,
  faultLabel,
  faultActionHint,
  inferPauseHint,
  mistFaultLabel,
} from "../../projects/nebulizer";
import { Panel, Badge, errorMessage } from "../../components/ui";
import { useParameters } from "../parameters/model";
import { Trends } from "../trends/Trends";
export function ControlBar() {
  const s = useWorkbenchSelector(
    (state) => ({
      connected: state.connected,
      fresh: state.fresh,
      commandBusy: state.commandBusy,
      control: !!state.snapshot?.control,
      owner: state.snapshot?.owner ?? 0,
      warm: state.warm,
      runState: state.snapshot?.runtime.state ?? 0,
      fault: state.snapshot?.runtime.fault ?? 0,
    }),
    shallowEqual,
  );
  const m = useParameters(),
    [error, setError] = useState("");
  const control = canControl(s);
  const isPaused = s.runState === 6 && s.fault === 0;
  async function act(fn: () => Promise<unknown>) {
    setError("");
    try {
      await fn();
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  return (
    <Panel
      title="设备控制"
      description="连接后默认仅观测（不影响设备串口屏操作）；点击下方控制按钮时自动接管"
      actions={
        <Badge tone={s.connected ? (s.control ? "green" : "neutral") : "neutral"}>
          {!s.connected
            ? "未连接"
            : s.control
              ? "上位机控制中"
              : "实时观测 · 设备屏可控"}
        </Badge>
      }
    >
      <div className="control-row">
        {s.connected && s.control && (
          <button
            disabled={s.commandBusy}
            onClick={() => act(() => batch([cmd(0xe1)]))}
          >
            <Unlock size={16} />
            交还设备屏
          </button>
        )}
        <button
          className={!isPaused ? "primary" : undefined}
          disabled={!control}
          onClick={() => act(m.start)}
        >
          <Play size={16} />
          开始治疗
        </button>
        <button
          disabled={!control}
          onClick={() => act(() => batch([cmd(0x21)]))}
        >
          <Pause size={16} />
          暂停
        </button>
        <button
          className={isPaused ? "primary" : undefined}
          disabled={!control}
          onClick={() => act(() => batch([cmd(0x22)]))}
        >
          <Play size={16} />
          继续 / 恢复
        </button>
        <button
          disabled={!control}
          onClick={() => act(() => batch([cmd(0x23)]))}
        >
          <Square size={15} />
          停止治疗
        </button>
        <button
          disabled={!control}
          onClick={() => act(() => batch([cmd(0x15, [0])]))}
        >
          关闭保温
        </button>
        <button
          disabled={!control}
          onClick={() => act(() => batch([cmd(0x26)]))}
        >
          <ShieldCheck size={16} />
          清除故障
        </button>
      </div>
      {(error || s.warm !== null) && (
        <div className="panel-note">
          {error ? (
            <span className="error-text">{error}</span>
          ) : (
            `本次 PC 会话保温剩余 ${Math.floor(s.warm! / 60)} 分 ${s.warm! % 60} 秒`
          )}
        </div>
      )}
    </Panel>
  );
}
export function Monitor() {
  const { connected, fresh, runtime: r, pauseReason } = useWorkbenchSelector(
    (state) => ({
      connected: state.connected,
      fresh: state.fresh,
      runtime: state.snapshot?.runtime ?? null,
      pauseReason: state.pauseReason,
    }),
    shallowEqual,
  );
  const formatTempCard = (deciC: number | undefined) => {
    if (deciC === undefined) return { value: "—", unit: "°C", warn: false };
    if (deciC <= -100) return { value: "未连接", unit: "", warn: true };
    if (deciC >= 990) return { value: "短路", unit: "", warn: true };
    return { value: (deciC / 10).toFixed(1), unit: "°C", warn: false };
  };
  const outletCard = formatTempCard(r?.temperatures[0]);
  const kettleCard = formatTempCard(r?.temperatures[3]);
  const potBottomCard = formatTempCard(r?.temperatures[1]);
  const faultBanner = r ? faultActionHint(r) : null;
  const pauseHint = r ? inferPauseHint(r, pauseReason) : null;
  const statCards = [
    {
      title: "出口温度",
      value: outletCard.value,
      unit: outletCard.unit,
      warn: outletCard.warn,
      pin:
        r && r.heat_target
          ? `PB11 · 目标 ${(r.heat_target / 10).toFixed(1)}°C`
          : "PB11",
      icon: Thermometer,
      color: "blue",
    },
    {
      title: "锅壁温度（加热源）",
      value: kettleCard.value,
      unit: kettleCard.unit,
      warn: kettleCard.warn,
      pin:
        r && r.pot_target
          ? `PA5 · 目标 ${(r.pot_target / 10).toFixed(1)}°C`
          : "PA5 · 加热源",
      icon: Thermometer,
      color: "orange",
    },
    {
      title: "锅底温度",
      value: potBottomCard.value,
      unit: potBottomCard.unit,
      warn: potBottomCard.warn,
      pin: "PB10",
      icon: Thermometer,
      color: "blue",
    },
    {
      title: "加热输出",
      value: r ? (r.heat_output / 10).toFixed(1) : "—",
      unit: "%",
      warn: false,
      pin: r ? phases[r.phase] || "串级控温" : "串级控温",
      icon: Activity,
      color: "purple",
    },
    {
      title: "风机输出 / 转速",
      value: r ? String(r.fan_output) : "—",
      unit: "%",
      warn: false,
      pin: r
        ? `PA4 · ${r.fan_rpm ?? 0} RPM · 基础 ${r.fan_base}%`
        : "PA4 测速 · 风机辅助 PID",
      icon: Wind,
      color: "green",
    },
  ];
  return (
    <div className="page-stack">
      {faultBanner && <div className="error-banner">{faultBanner}</div>}
      <div className="stat-grid">
        {statCards.map((c) => (
          <div className={"stat-card " + c.color} key={c.title}>
            <div className="stat-label">
              {c.title}
              <c.icon size={17} />
            </div>
            <div className={"stat-value" + (c.warn ? " error-text" : "")}>
              {c.value}
              {c.unit && <small>{c.unit}</small>}
            </div>
            <div className="stat-pin">
              {c.pin}
              <span>
                {connected && fresh
                  ? "实时采样"
                  : r
                    ? connected
                      ? "数据过期"
                      : "历史采样"
                    : "等待采样"}
              </span>
            </div>
          </div>
        ))}
      </div>
      <div className="overview-grid">
        <Trends compact />
        <Panel
          title="运行状态"
          description="设备实际反馈"
          actions={<Activity size={16} color="#8698ab" />}
        >
          <div className="state-hero">
            <span className={"state-dot " + (connected ? "on" : "")} />
            <div>
              <strong>
                {r ? states[r.state] || `未知状态 ${r.state}` : "等待连接"}
              </strong>
              <p>
                {r
                  ? pauseHint || phases[r.phase] || "未知阶段"
                  : "连接设备后读取运行状态"}
              </p>
            </div>
          </div>
          <div className="countdown">
            <span>剩余治疗时间</span>
            <strong>
              {r
                ? `${Math.floor(r.remaining_sec / 60)
                    .toString()
                    .padStart(
                      2,
                      "0",
                    )}:${(r.remaining_sec % 60).toString().padStart(2, "0")}`
                : "— : —"}
            </strong>
          </div>
          <dl className="status-list">
            <dt>设备故障</dt>
            <dd className={r?.fault ? "error-text" : ""}>
              {r ? faultLabel(r.fault) : "—"}
            </dd>
            <dt>雾化板</dt>
            <dd className={r && !r.mist_online ? "error-text" : ""}>
              {r
                ? (r.mist_online ? "在线" : "离线") +
                  " / " +
                  (r.mist_running ? "运行" : "停止")
                : "—"}
            </dd>
            <dt>雾化档位 / 故障</dt>
            <dd className={r?.mist_fault ? "error-text" : ""}>
              {r
                ? `${levelLabels[r.mist_actual] ?? r.mist_actual} / ${mistFaultLabel(r.mist_fault)}`
                : "—"}
            </dd>
            <dt>风机转速（PA4）</dt>
            <dd>
              {r ? `${r.fan_rpm ?? 0} RPM（输出 ${r.fan_output}%）` : "—"}
            </dd>
            <dt>磁铁盖</dt>
            <dd className={r && !r.cover ? "error-text" : ""}>
              {r ? (r.cover ? "关闭" : "打开") : "—"}
            </dd>
            <dt>雾化板缺水</dt>
            <dd className={r?.mist_fault === 9 ? "error-text" : ""}>
              {r ? (r.mist_fault === 9 ? "缺水" : "正常") : "—"}
            </dd>
            <dt>控制端心跳</dt>
            <dd className={r && !r.heartbeat ? "error-text" : ""}>
              {r ? (r.heartbeat ? "正常" : "超时") : "—"}
            </dd>
            {pauseHint && (
              <>
                <dt>暂停原因</dt>
                <dd className="error-text">{pauseHint}</dd>
              </>
            )}
          </dl>
        </Panel>
      </div>
      <ControlBar />
      <details className="collapsible-card">
        <summary>
          <span>高级诊断（传感器与串级 PID 内部状态）</span>
          <small>点击展开查看 PB12 / ADC / PA5 锅壁目标 / 外环积分 / 心跳</small>
        </summary>
        <div className="diagnostic-grid">
          {[
            [
              "PB10 锅底温度",
              r ? `${(r.temperatures[1] / 10).toFixed(1)} °C` : "—",
              false,
            ],
            [
              "PB12 保护温度",
              r
                ? r.temperatures[2] <= -100
                  ? "未连接"
                  : r.temperatures[2] >= 990
                    ? "短路"
                    : `${(r.temperatures[2] / 10).toFixed(1)} °C`
                : "—",
              !!(r && (r.temperatures[2] >= 580 || r.temperatures[2] <= -100 || r.temperatures[2] >= 990)),
            ],
            ["ADC 原始值 (PB11/PB10/PB12/PA5)", r ? r.adc.join(" / ") : "—", false],
            [
              "PA5 锅壁目标（加热源）",
              r && r.pot_target ? `${(r.pot_target / 10).toFixed(1)} °C` : "—",
              false,
            ],
            [
              "外环误差 / 积分",
              r
                ? `${(r.heat_error / 10).toFixed(1)} / ${(r.heat_integral / 10000).toFixed(2)} °C`
                : "—",
              false,
            ],
            [
              "风机积分",
              r
                ? `${(r.fan_integral / 10).toFixed(1)} %${r.fan_saturated ? " · 饱和" : ""}`
                : "—",
              false,
            ],
            [
              "控制端心跳",
              r ? (r.heartbeat ? "正常" : "超时") : "—",
              !!(r && !r.heartbeat),
            ],
            ["GX1832 / 液位", r ? `${r.gx1832 ? "有效" : "无效"} / ${r.liquid ? "有水" : "无水"}` : "—", false],
          ].map(([a, b, warn]) => (
            <div key={String(a)}>
              <span>{a}</span>
              <strong className={warn ? "error-text" : ""}>{b}</strong>
            </div>
          ))}
        </div>
      </details>
    </div>
  );
}
