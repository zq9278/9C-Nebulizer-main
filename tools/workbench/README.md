# Electron 模块化设备工作台

Electron + React + TypeScript 桌面界面。包含 SWD/USART1 连接、监控、治疗控制、参数编辑、维护、曲线、日志、App 串口升级和工厂 HEX 烧录。

界面全部使用 Electron；硬件访问放在独立无 Qt 进程中，复用已有 ELF/Flash 校验、邮箱协议、串口升级和烧录实现。
Windows 发布包内置该后台程序、Python 运行时和 STM32G0 DFP，无需用户安装 Python 或 Node。
J-Link 仍需 SEGGER 驱动/DLL，DAPLink 仍需匹配的 USB 驱动和有效接线。

## 启动

源码运行需要 Node.js（本机验证版本 24）、npm 和 Python 3.12：

```powershell
# 在仓库根目录
python -m pip install -r tools/workbench/backend/requirements.txt
python -m pyocd pack install stm32g070cbtx
.\tools\run_debug_host.ps1
```

`run_debug_host.ps1` 现在默认启动 Electron；也可运行 `run_electron_host.ps1`。
首次启动自动 `npm ci`，随后检查 TypeScript 并构建界面。
旧 PyQt 界面已移除，硬件后台使用 `tools/device_io/` 的无界面协议和传输模块。
不要同时用两个上位机连接同一探针或串口。

手动启动：

```powershell
cd tools/workbench
npm ci
npm start
```

开发热更新：一个终端运行 `npm run dev`，另一个终端设置
`$env:WORKBENCH_DEV_URL='http://127.0.0.1:5173'` 后运行 `npx electron .`。
`WORKBENCH_PYTHON` 可以指定后台 Python 可执行文件路径。

## 功能边界

| 模块 | 内容 |
|---|---|
| 连接 | J-Link / DAPLink，ELF 校验；USART1 115200/8N1；默认观察，手动接管 |
| 监控 | 四路温度、ADC、PID 反馈、液位/盖子/雾化状态；治疗命令及控制权管理 |
| 参数 | 独立编辑草稿、脏标记、JSON 导入导出、批次 ACK、成功后设备读回 |
| 维护 | 进入/退出维护、风机/雾化档位、手动加热 |
| 曲线 | 通用时序图、通道选择、多单位轴、横纵缩放/平移、CSV 导出和连续记录 |
| 串口升级 | `.nfu` 校验、进入 Boot、串行分块与重试、取消、Flash CRC 与启动确认 |
| 工厂烧录 | 完整 128 KiB HEX、芯片检查、擦写和完整读回校验、可选复位 |
| 日志 | 错误/事件筛选、搜索和 CSV 导出 |

观察模式不发送业务修改；SWD 连接仍不暂停/复位。工厂烧录是单独的明确安装操作。
串口接管后发送心跳；串口释放会关闭维护和保温、暂停治疗并断开串口。
SWD 释放继续使用固件调试租约。安装与连接互斥。主控工厂烧录前先停止实际输出，点击烧录即确认覆盖 Boot 和 App，回读校验成功后默认复位。其他安装入口保留各自的确认勾选。
安装不自动重试整次作业，未知结果不当作成功；工厂烧录不支持强行中止。

保温两小时计时由硬件服务执行，不依赖当前显示的页面；断开后计时清除。
曲线断开后保留，开始新连接时清空以免混合不同设备；设备时钟倒退时开启新的曲线历史。
CSV 连续记录独立于曲线缓存和页面，清空曲线不会中止 CSV 写入。
缓存 864,000 点，100 ms 采样约 24 小时；长时间保存使用 CSV。

## 目录与复用

```text
workbench/
  electron/                 桌面窗口、受限 preload、RPC、文件对话框、CSV 写入
  backend/                  JSON-lines 硬件服务，无 Qt
  packages/
    core/                   通道/采样/API 契约、环形缓存、保留尖峰的抽样、CSV
    charts/                 通用 TimeSeriesChart，与设备协议完全无关
    ui/                     通用 Panel、Field、NumberInput、Badge 等
    connections/            注入 API 与状态的通用连接面板
  src/
    projects/nebulizer/     9C 模型、命令、限制、单位换算与通道映射
    core/                   本项目运行状态、事件流、采样接入
    modules/                各独立功能页面，组合通用组件和项目适配器
  tests/                    缓存/命令、真实 Electron、无硬件后台测试
  scripts/                  无 Qt 后台程序打包
```

四个 npm workspace 包可以原样加入其他项目的 workspace；React 是 peer dependency。
`src/modules` 是功能页面组合层，包含当前设备的业务操作，不能直接当作其他硬件的协议实现。
其他项目新增自己的 `projects/<id>` 模型和后台适配器，复用上述库及桌面 IPC 架构。
不要把雾化器字段或 STM32 命令添加到 `packages/charts`。
通用 UI 使用 CSS 类，宿主负责主题；本项目主题位于 `src/style.css`、`src/tokens.css`。

曲线仅接收通道描述和 `{ time, values }`，不认识 NTC、PID、SWD 或串口：

```tsx
import {SampleBuffer} from '@workbench/core';
import {TimeSeriesChart} from '@workbench/charts';

const buffer = new SampleBuffer(100_000);
const channels = [{id:'voltage',label:'电压',unit:'V',color:'#3478ed'}];
// 每次接收数据：加入缓存，更新宿主 revision；组件不读设备、不发命令。
buffer.push({time:1.25,values:{voltage:3.31}});
// <TimeSeriesChart buffer={buffer} channels={channels} revision={revision}/>
```

`@workbench/connections` 接收 `api`、`state`、`onConnect`、`options` 和项目说明；
不导入本应用 store 或雾化器协议。`useConnectionOptions(projectId, defaults)` 使用独立配置键，
新项目不要复用 `nebulizer` 标识。

后台 `tools/device_io/factory.py` 是无界面的 STM32G070/Nebulizer 烧录适配器，
不是通用任意芯片烧录器。其他硬件须提供正确目标算法和镜像验证，不能只改界面芯片名称。

## 测试

```powershell
# 在仓库根目录，先生成协议测试用快照
python tools/run_tests.py
python tools/workbench/tests/test_backend.py
python tests/debug/test_factory_flash.py
python tests/debug/test_debug_host.py
python tests/debug/test_daplink_transport.py
python tests/boot/test_upgrade_host.py

cd tools/workbench
npm test
npm run build
npm run test:desktop
# 完成 npm run dist 后，验证实际发布目录中的程序及内置后台
node tests/packaged.cjs
```

桌面测试会启动真实 Electron，检查沙箱、preload、Python RPC、文件校验、模块切换、
参数草稿、确认拦截和曲线绘制；仅将合成快照注入渲染器，不执行设备连接或烧写。
截图保存在 `test-results/`。合成快照不会作为真实控制器的停止确认。
后台单元测试使用假串口验证真实帧编解码及命令失败后停止后续批次。
当前未执行实机 SWD、实际串口控制、升级或工厂烧录，发布包也仍需实机验收。

## Windows 发布包

### 雾化 PCBA 烧录

左侧 **雾化 PCBA 烧录** 单独使用 STM32G030F6P6，Flash 范围为 `0x08000000–0x08007FFF`（32 KiB）。选用随包固件或 `9C-Nebulizer-mist` 工程生成的独立 Intel HEX。镜像检查显示有效字节数和完整 32 KiB 的 SHA256，HEX 空白区按 `FF` 计算。

1. 停止治疗并断开雾化功率级供电，保留 MCU 调试供电。把探针接到雾化驱动板的 SWDIO（PA13）、SWCLK（PA14）、GND 与参考电压。
2. 在 **雾化 PCBA 烧录** 页的「烧录探针」区域刷新并选中 DAPLink 或 J-Link，保持调试会话断开。DAPLink 算法随包提供，J-Link 使用已安装的 SEGGER DLL。
3. 点击 **使用随包固件**，也可以手动选 HEX。勾选页面上的接线与停机条件，点击 **烧录雾化板** 或 **仅回读校验**。两种操作都暂停 MCU；只有烧录时才写入 Flash，且仅在完整读回通过并勾选后才复位。仅校验不写 Flash、不复位。

开始操作前后台强制核对芯片 DEV_ID、容量及读保护。出现目标不匹配、读保护或读回失败会终止，不解锁、不改 Option Bytes。芯片 ID 和容量只能核对芯片系列与规格，操作前应确认实际接线和 HEX 来源。该入口与主控板烧录、串口升级和调试会话互斥。

普通工作台的 SWD「连接」用于主控调试，探针接在雾化板时会提示板卡不匹配。「雾化 PCBA 烧录」页只保留探针参数与 HEX，执行作业时自动打开探针。

```powershell
cd tools/workbench
npm ci
npm run dist
```

`dist` 构建 Nebulizer Studio、打包无 Qt 后台，将主控工厂 HEX、NFU、匹配 ELF、雾化板 HEX、说明与 SHA256 清单归档。打包前先用主控固件工程生成同一构建的 `build/upgrade-release` 文件。脚本会编译与主控项目并列的 `9C-Nebulizer-mist` 工程的 Release 配置，并通过 `arm-none-eabi-objcopy` 生成 HEX。需要将 CMake、Ninja 和 ARM GNU 工具链加入 PATH。
需先安装本页依赖和 DFP。DFP 随后台打包，不依赖目标电脑的 pyOCD 缓存。
产物为 `release/NebulizerStudio-win-x64.zip`。完整解压后运行 `NebulizerStudio.exe`。生产分发时将验收后的 ZIP 作为 GitHub Release 附件。
可执行文件未配置发布签名证书；不会生成密钥或替换已有信任锚。

设备固件仍使用 [Boot + App 工厂 HEX / App 升级包流程](../../docs/FirmwareUpgrade.md)，
Electron 应用的 EXE 与 MCU 固件包是两类独立产物。

服务器上传沿用 `tools/publish_stm32.ps1`。该脚本签名、上传和核对 STM32 App 包，创建部署是独立操作。创建任务时只选择明确指定的兼容雾化设备，设备端仍要求现场确认和真实 MCU 安全状态。主控板与雾化驱动板各自使用独立的 SWD 烧录入口。
