import {
  createContext,
  useContext,
  useState,
  useEffect,
  useRef,
  type ReactNode,
} from "react";
import {
  useWorkbenchSelector,
  shallowEqual,
  getWorkbenchState,
  request,
  batch,
} from "../../core/store";
import {
  defaultParams,
  paramsFrom,
  configCommands,
  pidCommand,
  pidGroups,
  isActiveSessionState,
  cmd,
  type Params,
  type Snapshot,
} from "../../projects/nebulizer";
const readCommands = [0x24, 0x27, 0x28, 0x33, 0x31, 0x2a, 0x30].map((n) =>
  cmd(n),
);
function useModel() {
  const { connected, hasSnapshot } = useWorkbenchSelector(
    (s) => ({ connected: s.connected, hasSnapshot: !!s.snapshot }),
    shallowEqual,
  );
  const [params, setParams] = useState<Params>(() => {
    try {
      return {
        ...defaultParams,
        ...JSON.parse(localStorage.getItem("nebulizer/draft") || "{}"),
      };
    } catch {
      return defaultParams;
    }
  });
  const [dirty, setDirty] = useState<string[]>(() =>
    localStorage.getItem("nebulizer/draft-dirty") === "1"
      ? ["config", "heat", "fan", "preheat"]
      : [],
  );
  const [initialized, setInitialized] = useState(false);
  const dirtyRef = useRef(dirty);
  dirtyRef.current = dirty;

  useEffect(() => {
    localStorage.setItem("nebulizer/draft", JSON.stringify(params));
    localStorage.setItem("nebulizer/draft-dirty", dirty.length ? "1" : "0");
  }, [params, dirty]);

  useEffect(() => {
    if (!connected) {
      setInitialized(false);
    } else if (hasSnapshot && !initialized) {
      const snap = getWorkbenchState().snapshot;
      if (snap && !dirtyRef.current.length) setParams(paramsFrom(snap));
      setInitialized(true);
    }
  }, [connected, hasSnapshot, initialized]);

  function edit(key: string, value: number | boolean, group = "config") {
    setParams((p) => {
      const next = { ...p, [key]: value };
      if (key === "mode" && value === 1) next.keep_warm_enabled = false;
      return next;
    });
    setDirty((d) => (d.includes(group) ? d : [...d, group]));
  }
  function load(snapshot: Snapshot, group?: string) {
    const p = paramsFrom(snapshot);
    if (!group) {
      setParams(p);
      setDirty([]);
    } else {
      const keys =
        group === "config"
          ? [
              "mode",
              "target_temp_deci_c",
              "duration_min",
              "air_level",
              "mist_level",
              "keep_warm_enabled",
            ]
          : ["kp", "ki", "kd", "i_limit_permille"].map(
              (k) => pidGroups.find((g) => g.id === group)!.prefix + k,
            );
      setParams((prev) => ({
        ...prev,
        ...Object.fromEntries(keys.map((k) => [k, p[k]])),
      }));
      setDirty((d) => d.filter((k) => k !== group));
    }
  }
  async function read(group?: string) {
    const snapshot = await batch(readCommands);
    if (snapshot) load(snapshot, group);
  }
  async function apply(group: string) {
    await request("validate-params", { params });
    const snap = getWorkbenchState().snapshot;
    const activeSession =
      !!snap &&
      isActiveSessionState(snap.runtime.state) &&
      snap.config.mode === params.mode;
    const commands =
      group === "config"
        ? configCommands(params, { activeSession })
        : [
            pidCommand(
              pidGroups.find((g) => g.id === group)!,
              params,
            ),
          ];
    const result = await batch(commands);
    if (result) load(result, group);
  }
  async function start() {
    await request("validate-params", { params });
    const result = await batch([
      ...(dirty.includes("config") ? configCommands(params) : []),
      cmd(0x20),
    ]);
    if (result && dirty.includes("config")) load(result, "config");
  }
  async function importParams(value: unknown) {
    const p = await request<Params>("validate-params", { params: value });
    setParams(p);
    setDirty(["config", "heat", "fan", "preheat"]);
  }
  function stagePids(bundle: {
    heat: { kp: number; ki: number; kd: number; i_limit_permille: number };
    preheat: { kp: number; ki: number; kd: number; i_limit_permille: number };
    fan: { kp: number; ki: number; kd: number; i_limit_permille: number };
  }) {
    setParams((p) => ({
      ...p,
      kp: bundle.heat.kp,
      ki: bundle.heat.ki,
      kd: bundle.heat.kd,
      i_limit_permille: bundle.heat.i_limit_permille,
      preheat_kp: bundle.preheat.kp,
      preheat_ki: bundle.preheat.ki,
      preheat_kd: bundle.preheat.kd,
      preheat_i_limit_permille: bundle.preheat.i_limit_permille,
      fan_kp: bundle.fan.kp,
      fan_ki: bundle.fan.ki,
      fan_kd: bundle.fan.kd,
      fan_i_limit_permille: bundle.fan.i_limit_permille,
    }));
    setDirty((d) =>
      Array.from(new Set([...d, "heat", "preheat", "fan"])),
    );
  }
  async function applyPidBundle(bundle: {
    heat: { kp: number; ki: number; kd: number; i_limit_permille: number };
    preheat: { kp: number; ki: number; kd: number; i_limit_permille: number };
    fan: { kp: number; ki: number; kd: number; i_limit_permille: number };
  }) {
    const nextParams: Params = {
      ...params,
      kp: bundle.heat.kp,
      ki: bundle.heat.ki,
      kd: bundle.heat.kd,
      i_limit_permille: bundle.heat.i_limit_permille,
      preheat_kp: bundle.preheat.kp,
      preheat_ki: bundle.preheat.ki,
      preheat_kd: bundle.preheat.kd,
      preheat_i_limit_permille: bundle.preheat.i_limit_permille,
      fan_kp: bundle.fan.kp,
      fan_ki: bundle.fan.ki,
      fan_kd: bundle.fan.kd,
      fan_i_limit_permille: bundle.fan.i_limit_permille,
    };
    await request("validate-params", { params: nextParams });
    const commands = pidGroups.map((g) => pidCommand(g, nextParams));
    const result = await batch(commands);
    if (result) {
      load(result, "heat");
      load(result, "preheat");
      load(result, "fan");
    } else {
      stagePids(bundle);
    }
  }
  return {
    params,
    dirty,
    edit,
    read,
    apply,
    start,
    importParams,
    stagePids,
    applyPidBundle,
  };
}
const Context = createContext<ReturnType<typeof useModel> | null>(null);
export function ParametersProvider({ children }: { children: ReactNode }) {
  const value = useModel();
  return <Context.Provider value={value}>{children}</Context.Provider>;
}
export function useParameters() {
  return useContext(Context)!;
}
