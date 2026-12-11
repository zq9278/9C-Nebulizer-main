import { useEffect, useState } from "react";
import {
  useWorkbenchSelector,
  shallowEqual,
  getWorkbenchState,
  canControl,
  batch,
} from "../../core/store";
import { cmd, u16 } from "../../projects/nebulizer";
import {
  Panel,
  Field,
  NumberInput,
  Badge,
  Alert,
  errorMessage,
} from "../../components/ui";
export function Maintenance() {
  const s = useWorkbenchSelector(
    (state) => ({
      connected: state.connected,
      fresh: state.fresh,
      commandBusy: state.commandBusy,
      control: !!state.snapshot?.control,
      active: !!state.snapshot?.maintenance.active,
    }),
    shallowEqual,
  );
  const [fan, setFan] = useState(0),
    [mist, setMist] = useState(0),
    [heat, setHeat] = useState(0),
    [error, setError] = useState("");
  const control = canControl(s),
    active = s.active;

  useEffect(() => {
    const m = getWorkbenchState().snapshot?.maintenance;
    if (active && m) {
      setFan(m.fan);
      setMist(m.mist);
      setHeat(m.heat);
    }
  }, [active]);

  async function act(commands: ReturnType<typeof cmd>[]) {
    setError("");
    try {
      const result = await batch(commands);
      if (result) {
        setFan(result.maintenance.fan);
        setMist(result.maintenance.mist);
        setHeat(result.maintenance.heat);
      }
    } catch (e) {
      setError(errorMessage(e));
    }
  }
  function read() {
    const m = getWorkbenchState().snapshot?.maintenance;
    if (m) {
      setFan(m.fan);
      setMist(m.mist);
      setHeat(m.heat);
    }
  }
  return (
    <div className="page-stack">
      <Alert>
        维护模式可直接控制实际输出，仅在就绪、暂停或治疗完成且无故障时允许进入。固件强制执行
        PA5 锅壁（加热源）95°C 限温停热（93°C 恢复）与双出雾口 58°C 过温保护；释放控制或串口 /
        SWD 心跳超时后自动退出并关闭全部输出。
      </Alert>
      <Panel
        title="维护控制"
        description="手动输出不使用治疗参数"
        actions={
          <Badge tone={active ? "amber" : "neutral"}>
            {active ? "维护已进入" : "维护未进入"}
          </Badge>
        }
      >
        <div className="form-grid">
          <Field label="风机档位">
            <select
              value={fan}
              disabled={s.commandBusy}
              onChange={(e) => setFan(Number(e.target.value))}
            >
              <option value={0}>关闭 (0%)</option>
              <option value={1}>低档 (30%)</option>
              <option value={2}>中档 (35%)</option>
              <option value={3}>高档 (40%)</option>
              <option value={4}>满速散热 (100%)</option>
            </select>
          </Field>
          <Field label="雾化档位">
            <select
              value={mist}
              disabled={s.commandBusy}
              onChange={(e) => setMist(Number(e.target.value))}
            >
              {["关闭", "低档", "中档", "高档"].map((v, i) => (
                <option key={i} value={i}>
                  {v}
                </option>
              ))}
            </select>
          </Field>
          <Field label="加热功率 / ‰" hint="PA5 ≥ 95°C 时固件自动限热停机">
            <NumberInput
              value={heat}
              disabled={s.commandBusy}
              min={0}
              max={1000}
              onChange={(v) => setHeat(Math.round(v))}
            />
          </Field>
        </div>
        <footer className="form-footer">
          <button disabled={!s.connected || s.commandBusy} onClick={read}>
            读取维护快照
          </button>
          <button
            disabled={!control || active}
            onClick={() => act([cmd(0x2b)])}
          >
            进入维护
          </button>
          <button
            disabled={!control}
            onClick={() =>
              act(
                active
                  ? [cmd(0x2f, u16(0)), cmd(0x2e, [0]), cmd(0x2d, [4])]
                  : [cmd(0x2b), cmd(0x2f, u16(0)), cmd(0x2e, [0]), cmd(0x2d, [4])],
              )
            }
          >
            一键 100% 满速散热
          </button>
          <button
            disabled={!control || !active}
            onClick={() =>
              act([cmd(0x2d, [0]), cmd(0x2e, [0]), cmd(0x2f, u16(0))])
            }
          >
            全部归零
          </button>
          <button
            className="primary"
            disabled={!control || !active}
            onClick={() =>
              act([cmd(0x2d, [fan]), cmd(0x2e, [mist]), cmd(0x2f, u16(heat))])
            }
          >
            应用手动输出
          </button>
          <button disabled={!control} onClick={() => act([cmd(0x2c)])}>
            退出维护并停输出
          </button>
        </footer>
        {error && <div className="error-text">{error}</div>}
      </Panel>
    </div>
  );
}
