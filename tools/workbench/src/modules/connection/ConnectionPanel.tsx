import { useState } from "react";
import {
  ConnectionPanel as SharedConnectionPanel,
  useConnectionOptions as useSharedOptions,
  type ConnectionOptions,
} from "@workbench/connections";
import {
  api,
  useWorkbenchSelector,
  shallowEqual,
  connect,
  request,
} from "../../core/store";
export type { ConnectionOptions } from "@workbench/connections";
export function useConnectionOptions() {
  return useSharedOptions("nebulizer", { device: "STM32G070CB" });
}
export function ConnectionPanel({
  options,
  onChange,
  probeOnly = false,
}: {
  options: ConnectionOptions;
  onChange: (v: ConnectionOptions) => void;
  probeOnly?: boolean;
}) {
  const [expanded, setExpanded] = useState(false);
  const state = useWorkbenchSelector(
    (s) => ({
      connected: s.connected,
      connecting: s.connecting,
      ready: s.ready,
      mode: s.mode,
      job: s.job,
    }),
    shallowEqual,
  );
  if (state.connected && !probeOnly && !expanded) {
    const channelText =
      state.mode === "serial"
        ? `串口 ${options.port || ""}`
        : `${options.backend === "daplink" ? "DAPLink" : "J-Link"} ${options.serial || ""} · ${options.speed} kHz`;
    return (
      <div className="connection-compact">
        <div className="connection-compact-info">
          <span className="connection-dot connected" />
          <strong>已连接设备</strong>
          <span>{channelText}</span>
        </div>
        <div className="connection-compact-actions">
          <button onClick={() => setExpanded(true)}>展开连接设置</button>
          <button
            disabled={!!state.job?.running}
            onClick={() => void request("disconnect")}
          >
            断开连接
          </button>
        </div>
      </div>
    );
  }
  return (
    <div>
      <SharedConnectionPanel
        options={options}
        onChange={onChange}
        state={state}
        api={api}
        onConnect={(value) => {
          setExpanded(false);
          return connect({ ...value });
        }}
        onBundledElf={
          probeOnly ? undefined : () => request<string>("bundled-elf")
        }
        probeOnly={probeOnly}
        elfLabel="主控调试 App ELF"
        notes={{
          swd: probeOnly
            ? "刷新并选择探针后，在下方选择雾化板 HEX 烧录或校验。"
            : "SWD 连接主控板 STM32G070CBT6，连上自动可控制。",
          serial: "USART1：115200 / 8N1，连接后自动可控制。",
        }}
      />
      {state.connected && !probeOnly && (
        <div style={{ display: "flex", justifyContent: "flex-end", marginTop: 8 }}>
          <button onClick={() => setExpanded(false)}>收起连接设置</button>
        </div>
      )}
    </div>
  );
}
