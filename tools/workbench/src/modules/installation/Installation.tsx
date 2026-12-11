import { useEffect, useState } from "react";
import {
  FolderOpen,
  ShieldCheck,
  Upload,
  CheckCircle2,
} from "lucide-react";
import {
  api,
  useWorkbenchSelector,
  shallowEqual,
  getWorkbenchState,
  request,
  log,
} from "../../core/store";
import { Panel, Field, Badge, Alert, errorMessage } from "../../components/ui";
import type { ConnectionOptions } from "../connection/ConnectionPanel";
export function Installation({
  kind,
  options,
  onElf,
}: {
  kind: "factory" | "update" | "mist";
  options: ConnectionOptions;
  onElf: (elf: string) => void;
}) {
  const s = useWorkbenchSelector(
    (state) => ({
      ready: state.ready,
      connected: state.connected,
      connecting: state.connecting,
      job: state.job,
      progress: state.progress,
    }),
    shallowEqual,
  );
  const factory = kind === "factory",
    mist = kind === "mist",
    swd = kind !== "update";
  const [path, setPath] = useState(""),
    [port, setPort] = useState(options.port),
    [ports, setPorts] = useState<string[]>([]),
    [info, setInfo] = useState<any>(null),
    [confirmed, setConfirmed] = useState(false),
    [run, setRun] = useState(!mist),
    [working, setWorking] = useState(false),
    [result, setResult] = useState(""),
    [error, setError] = useState("");

  useEffect(() => {
    if (!swd && !port && options.port) {
      setPort(options.port);
    }
  }, [swd, port, options.port]);

  const busy = working || !!s.job?.running,
    disabled = !s.ready || busy || s.connecting;
  function selectImage(file: string) {
    setPath(file);
    setInfo(null);
    setConfirmed(false);
    setResult("");
    setError("");
  }
  async function inspect() {
    setError("");
    setInfo(null);
    try {
      if (!path) throw Error("请选择文件");
      const value = await request("inspect-" + kind, { path });
      setInfo(value);
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  async function choose() {
    try {
      const p = await api.openFile(swd ? "hex" : "nfu");
      if (p) selectImage(p);
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  async function useBundled() {
    try {
      const rpc = factory
        ? "bundled-factory"
        : mist
          ? "bundled-mist"
          : "bundled-update";
      selectImage(await request<string>(rpc));
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  async function install(verifyOnly = false) {
    setError("");
    setResult("");
    setWorking(true);
    try {
      if (!factory && !confirmed)
        throw Error("请先确认实际输出已停止及安装范围");
      if (swd && !options.serial)
        throw Error("请在顶部切换到 SWD，刷新并选择探针");
      if (!swd && !port) throw Error("请选择上位机通信串口");
      if (getWorkbenchState().connected) {
        log("检测到当前处于调试连接，已自动断开后执行安装");
        await request("disconnect");
      }
      const value = await request<{
        message: string;
        elf?: string | null;
        sha256?: string;
      }>(verifyOnly ? "verify-mist" : kind, {
        ...options,
        path,
        port,
        confirmed: factory || confirmed,
        run,
      });
      setResult(
        value.sha256 ? value.message + "\nSHA256: " + value.sha256 : value.message,
      );
      log(value.message);
      if (value.elf) onElf(value.elf);
    } catch (e) {
      setError(errorMessage(e));
    } finally {
      setWorking(false);
      setConfirmed(false);
    }
  }
  const recentLogs = error
    ? getWorkbenchState()
        .logs.slice(-30)
        .map((entry) => entry.message)
        .join("\n")
    : "";
  return (
    <div className="page-stack">
      <Alert>
        {factory
          ? "请先停止设备的实际治疗、加热和雾化。点击烧录即确认覆盖 Boot、App 和有效记录，EEPROM 参数保留。"
          : mist
            ? "将探针接到雾化 PCBA 的 SWD，断开雾化功率级电源，保留 MCU 调试供电。两种操作均会暂停 CPU。"
            : "串口升级覆盖唯一 App，保留 Boot。无旧版本自动回滚，中断后需重新发送完整升级包。"}
        {s.connected ? "（当前连着调试会话，点击执行时会自动断开。）" : ""}
      </Alert>
      <div className="installation-grid">
        <Panel
          title={
            mist ? "雾化板固件烧录" : factory ? "工厂 HEX 烧录" : "App 串口升级"
          }
          description={
            mist
              ? "9C 雾化驱动 PCBA · SWD · 0x08000000–0x08007FFF"
              : factory
                ? "完整镜像 · 128 KiB · SWD"
                : "USART1 · PB6 TX / PB7 RX · 115200 / 8N1"
          }
          actions={
            <Badge>
              {mist ? "MIST HEX · 32 KiB" : factory ? "FACTORY IMAGE" : "APP PACKAGE"}
            </Badge>
          }
        >
          {swd ? (
            <div className="target-summary">
              <strong>{mist ? "STM32G030F6P6" : "STM32G070CBT6"}</strong>
              <span>
                {options.backend === "daplink"
                  ? "DAPLink / CMSIS-DAP"
                  : "J-Link"}{" "}
                · {options.serial || "未选择探针"} · {options.speed} kHz
              </span>
            </div>
          ) : (
            <div className="form-grid">
              <Field label="升级串口">
                <input
                  list="upgrade-ports"
                  value={port}
                  disabled={disabled}
                  placeholder="COM3"
                  onChange={(e) => setPort(e.target.value)}
                />
                <datalist id="upgrade-ports">
                  {ports.map((p) => (
                    <option key={p}>{p}</option>
                  ))}
                </datalist>
              </Field>
              <div className="align-end">
                <button
                  disabled={disabled}
                  onClick={async () => {
                    setError("");
                    try {
                      const found = await request<string[]>("ports");
                      setPorts(found);
                      if (found.length && (!port || !found.includes(port)))
                        setPort(found[0]);
                      if (!found.length) setError("未检测到可用串口");
                    } catch (e) {
                      setError(errorMessage(e));
                    }
                  }}
                >
                  刷新串口
                </button>
              </div>
            </div>
          )}
          <Field
            label={
              mist
                ? "雾化板固件 / .hex"
                : factory
                  ? "完整工厂 HEX"
                  : "App 升级包 / .nfu"
            }
          >
            <div className="input-group">
              <input
                disabled={disabled}
                value={path}
                placeholder={
                  mist
                    ? "9C-Nebulizer-mist.hex"
                    : factory
                      ? "nebulizer_factory.hex"
                      : "nebulizer.nfu"
                }
                onChange={(e) => selectImage(e.target.value)}
              />
              <button disabled={disabled} onClick={choose}>
                <FolderOpen size={15} />
                选择文件
              </button>
              <button disabled={disabled} onClick={useBundled}>
                使用随包固件
              </button>
            </div>
          </Field>
          <button
            className="inspect-button"
            disabled={disabled || !path}
            onClick={inspect}
          >
            <ShieldCheck size={15} />
            检查镜像
          </button>
          {info && (
            <div className="image-info">
              <CheckCircle2 size={17} />
              <div>
                <strong>镜像格式与完整性检查通过</strong>
                <p>
                  App {Number(info.appLength || info.length).toLocaleString()}{" "}
                  字节
                </p>
                <code>
                  {info.sha256
                    ? "SHA256: " + info.sha256
                    : "CRC32: " + info.crc}
                </code>
              </div>
            </div>
          )}
          <div className="confirmation-box">
            {!factory && (
              <label className="check-row">
                <input
                  type="checkbox"
                  checked={confirmed}
                  disabled={disabled}
                  onChange={(e) => setConfirmed(e.target.checked)}
                />
                {mist
                  ? "已停止治疗，雾化功率级已断电，探针已接到雾化板"
                  : "已停止实际治疗、加热和雾化，确认覆盖 App"}
              </label>
            )}
            <label className="check-row">
              <input
                type="checkbox"
                checked={run}
                disabled={disabled}
                onChange={(e) => setRun(e.target.checked)}
              />
              {mist
                ? "烧录校验成功后复位运行"
                : factory
                  ? "烧录校验成功后复位（空片首次烧录仍需重新上电）"
                  : "校验成功后复位运行（恢复原 EEPROM 配置）"}
            </label>
          </div>
          <div className="progress-track">
            <i style={{ width: `${busy ? s.progress : result ? 100 : 0}%` }} />
          </div>
          <div className="progress-caption">
            <span>
              {busy
                ? "正在处理，请保持连接"
                : result
                  ? "操作已完成"
                  : "等待安装"}
            </span>
            <strong>{busy ? s.progress : result ? 100 : 0}%</strong>
          </div>
          <footer className="form-footer">
            {!swd && (
              <button
                disabled={!busy}
                onClick={() =>
                  request("cancel").catch((e) => setError(errorMessage(e)))
                }
              >
                取消传输
              </button>
            )}
            {mist && (
              <button
                disabled={disabled || !confirmed || !path || !options.serial}
                onClick={() => void install(true)}
              >
                <ShieldCheck size={15} />
                仅回读校验
              </button>
            )}
            <button
              className="primary"
              disabled={
                disabled ||
                (!factory && !confirmed) ||
                !path ||
                (swd ? !options.serial : !port)
              }
              onClick={() => void install()}
            >
              <Upload size={15} />
              {busy
                ? "处理中…"
                : mist
                  ? "烧录雾化板"
                  : factory
                    ? "烧录工厂镜像"
                    : "开始升级"}
            </button>
          </footer>
          {error && (
            <details open className="error-banner">
              <summary>操作失败 · 任务日志</summary>
              <pre className="task-output" role="alert">
                {error}
                {"\n"}
                {recentLogs}
              </pre>
            </details>
          )}
          {result && (
            <div className="success-banner task-output" role="status">
              {result}
            </div>
          )}
        </Panel>
        <div className="page-stack">
          <Panel title="安装流程" description="每个阶段均等待设备实际结果">
            <ol className="step-list">
              {(mist
                ? [
                    "检查雾化板 HEX 范围与复位向量",
                    "核对 DEV_ID、32 KiB 容量与读保护",
                    "烧录时写入完整 32 KiB 镜像，空白区按 FF 校验",
                    "完整 Flash 回读并比较 SHA256",
                  ]
                : factory
                  ? [
                      "检查完整 HEX 与有效记录",
                      "连接专用芯片 Flash 算法",
                      "检查容量与保护状态",
                      "擦写 Boot + App + 记录",
                      "完整 128 KiB 读回校验",
                      "按选择复位或保持暂停",
                    ]
                  : [
                      "校验升级包及硬件标识",
                      "切换 Boot 并完成 INFO 握手",
                      "使旧 App 失效并擦除",
                      "分块写入并等待应答",
                      "验证实际 Flash CRC32",
                      "提交记录并确认 App 启动",
                    ]
              ).map((step, i) => (
                <li key={step}>
                  <span>{String(i + 1).padStart(2, "0")}</span>
                  {step}
                </li>
              ))}
            </ol>
          </Panel>
          <Panel title="连接与恢复" description="安装作业与调试会话互斥">
            <div className="help-copy">
              {mist ? (
                <>
                  <p>
                    使用顶部 SWD 探针选择。接线为 PA13 / SWDIO、PA14 /
                    SWCLK、GND 和探针参考电压，板卡独立供电。
                  </p>
                  <p>仅回读校验不擦写 Flash，也不复位。断开探针后按需手动复位。</p>
                  <p>
                    DAPLink 开发环境可安装 <code>stm32g030f6px</code>{" "}
                    设备包。便携包内置对应算法。
                  </p>
                </>
              ) : factory ? (
                <>
                  <p>DAPLink 首次烧录需要安装 STM32G070 算法：</p>
                  <code>python -m pyocd pack install stm32g070cbtx</code>
                  <p>
                    默认回读通过后复位，可取消勾选以保持暂停。同目录匹配的 App
                    ELF 会在烧录成功后自动填入连接面板。
                  </p>
                  <p>
                    空片首次烧录完成后，请让主控板完整断电再上电，待 App
                    启动后再连接 SWD 调试。
                  </p>
                  <p>不自动解除读写保护，不修改 Option Bytes。</p>
                </>
              ) : (
                <>
                  <p>旧单体固件没有 Boot，首次需使用工厂 HEX。</p>
                  <p>
                    先退出维护、治疗和保温，并释放调试控制。不要同时连接串口屏或其他上位机。
                  </p>
                  <p>
                    中断后设备留在
                    Boot，可重新完整升级；结果未知时先检查设备状态，不盲目重复命令。
                  </p>
                </>
              )}
            </div>
          </Panel>
        </div>
      </div>
    </div>
  );
}
