# 工具目录与固件发布

## 保留和清理范围

| 目录/入口 | 用途 |
|---|---|
| `workbench/` | 当前 Electron 上位机和后台；曲线、连接等通用组件可供新项目复用 |
| `device_io/` | 无界面 SWD、邮箱协议、完整工厂 HEX 校验和烧录 |
| `fw_update/` | 串口 Boot 升级客户端、NFU 协议和镜像打包；CMake 仍调用 `package.py` |
| `package_factory.ps1` | 一键编译、校验、交付 Boot + App 工厂镜像 |
| `publish_stm32.ps1` | 编译、签名、验签、可选上传 STM32 App 至 Mender Releases |
| `release.py` | 上述两个入口的实现，可直接从 Python 调用 |
| `run_debug_host.ps1` / `run_electron_host.ps1` | 当前工作台的兼容入口和直接入口 |
| `run_tests.py` / `verify_firmware.py` | 原生 C 回归、固件向量/RTOS/内存校验 |
| `vendor_dependencies.py` | 固定第三方依赖的维护工具，非旧界面，保留 |

已删除：旧串口 PyQt 上位机、旧 SWD PyQt 界面/worker/曲线/工厂对话框、Qt 串口升级窗口，以及 `run_host.ps1`、`run_pyqt_debug_host.ps1`。共享 SWD 的 `protocol.py`、`transport.py` 已迁到 `device_io/`，Electron 和无硬件测试同步迁移。仅依赖已删除界面的 Qt 测试移除，协议/传输/升级测试保留，界面使用 Electron 测试。

删除的源码可从 Git 历史恢复。没有清除当前 Electron 依赖、发布 EXE 或固件构建产物；旧的现成 EXE 不会随源码自动更新，需按 `workbench/README.md` 重打包。

原旧界面的采样 CSV 已迁到工程 `records/legacy-nebulizer-record.csv`，不作为源码提交；没有删除采样数据。

## 准备

Windows PowerShell、Python 3.12、CMake、Ninja、Arm GNU 工具链；设置好 PATH 或 `STM32_GCC_PATH`。Python 安装：

```powershell
python -m pip install -r tools/workbench/backend/requirements.txt
```

工厂打包不需要连接板卡、Mender 或签名密钥。Mender 打包另外需要 WSL Ubuntu-24.04 和 Linux `mender-artifact`。默认只读使用：

```text
D:\Technology_stack\Web\mender\tools\mender-artifact
```

服务器目录保持只读；不执行服务器自带 SND100 发布脚本，不重启容器，不写入其中缓存。签名私钥默认 `crt/artifact-private.pem`，验签公钥默认 `crt/artifact-public.pem`，可通过参数指定其他已有公钥。不要生成新密钥替换设备信任锚。当前保存的公钥已实际验过服务器 V0.0.2 包签名，来源和证据边界见 `crt/README.md`；尚未独立从实板读取公钥。

## 工厂 HEX 一键交付

在仓库根目录：

```powershell
.\tools\package_factory.ps1
# Debug 或自定义全新输出目录：
.\tools\package_factory.ps1 -Preset upgrade-debug -OutputDirectory D:\OTA-Releases\factory-debug-001
```

默认输出 `build/deliveries/factory-upgrade-release-时间/`。目录已存在则拒绝覆盖。

脚本依次配置/编译 Boot 和 App、调用 `verify_firmware.py`、验证 NFU 头/向量/CRC、完整 128 KiB HEX/有效记录、逐段比较 Boot/App ELF 与工厂镜像。任一步失败即停止，不能交付部分产物。

成功输出完整 `nebulizer_factory.hex/.bin`、匹配 App/Boot ELF/BIN/HEX/MAP、`nebulizer.nfu`、哈希清单、构建/校验日志、源码记录和 `factory-delivery.zip`。

工厂 HEX 只用于首次 SWD 烧录，覆盖 Boot + App；脚本自身不连接硬件。后续 OTA 只发送 NFU，不使用工厂 HEX/BIN。

## STM32 App 打包、验签、上传

```powershell
# 仅构建和签名，不联网、不上传：
.\tools\publish_stm32.ps1 -Version V0.0.4.20261016

# 构建、查询服务器版本、签名、验签、上传并读回核验：
.\tools\publish_stm32.ps1 -Version V0.0.5.20261016 -Upload
```

版本为示例，必须按服务器实际内容递增。两个命令示例不能照抄为同版本反复发布。上传模式拒绝已存在名称，也拒绝小于等于已发布标准版本的语义版本。离线模式无法判断服务器冲突，输出目录仍禁止覆盖。

可选参数：`-Key`、`-Preset upgrade-debug`、`-OutputDirectory`、`-ArtifactTool`、`-WslDistro`、`-Server`、`-Credentials`、`-CA`、`-VerifyTLS`。默认本机管理地址 `https://127.0.0.1:18443`，凭据读取服务器目录的 `admin-credentials.json`；不输出密码/JWT。按用户 2026-10-26 的策略，默认关闭 HTTPS 证书、CA 和域名验证，升级包签名验证独立保留；只有显式传入 `-VerifyTLS` 才恢复 HTTPS 验证。

固定本产品参数：

```text
Artifact name: SLK-Nebulizer-stm32app-<版本>
device_type: SLK-Nebulizer-t113-pi-V1.0
Update Module: slk-nebulizer-stm32app
dependency: slk_nebulizer_stm32_protocol:1
software-name: stm32app
payload: nebulizer.nfu
```

默认输出 `build/deliveries/SLK-Nebulizer-stm32app-<版本>/`，包含签名 `.mender`、NFU、匹配 ELF、SHA256SUMS、release-record.json、构建与独立验签日志。上传时另存 `server-before.json` 和 `server-upload.json`，后者记录 HTTP 结果、Artifact ID 和读回核验状态。

脚本先校验本次固件，再用私钥签名、指定公钥验签，逐字节比对包内 NFU，之后才允许上传。服务器读回核验名称、兼容类型、模块、NFU 哈希。POST 成功后 GET 失败时保留上传回执；不要盲目重传，先查服务器实际记录。

**上传 Releases 即完成发布存储，不创建 Deployment，不烧写设备。** 设备安装需要另行授权、准确本产品 UUID、真实停止状态和现场确认。本脚本没有 All devices 或默认 UUID。

云端地址 `https://snd.sanitlook.cn:18443` 可通过 `-Server` 显式指定。若普通 Python/curl TLS 握手被重置，而 Chrome 可正常访问，可启用兼容 Chrome TLS 的 API 客户端；HTTPS 证书验证仍按上述默认策略关闭，不使用 SSH：

```powershell
python -m pip install --target build/api-http-libs -r tools/requirements-release.txt
.\tools\publish_stm32.ps1 -Version V0.0.8.20261026 `
  -Server https://snd.sanitlook.cn:18443 -HttpClient chrome -Upload
```

版本只是示例，先核对服务器已有版本，不复用已发布名称。`chrome` 选项使用 curl_cffi 的兼容 TLS 实现调用管理 API，不操控浏览器、不读取浏览器登录状态、不要求浏览器扩展文件权限。默认 `urllib` 方式保持不变。

当前 MCU 单 App，无自动回滚；NFU 内层是 CRC，密码学签名由外层 Mender 提供。发布版本号不是 MCU 在线读取的应用版本。

2026-10-16 已用本脚本真实上传 `SLK-Nebulizer-stm32app-V0.0.3.20261016`，Artifact ID `2abbfe0a-21ba-4242-86d7-a5216a307188`；服务器读回一致，未创建部署、未实机安装。回执在 `build/deliveries/SLK-Nebulizer-stm32app-V0.0.3.20261016-upload/server-upload.json`。后续发布不要复用该版本。

随后用户明确要求创建安装任务，已单独创建 Deployment `1f00947c-3a3e-4888-b78e-abc43e6b280a`，仅面向已核实 Nebulizer UUID `a50f7e14-0177-4419-bd1f-225a394e565d`；创建时 pending，未绕过人工确认。详情另存同目录 `server-deployment.json`。这是显式授权后的独立管理操作，发布脚本本身仍不创建任务。

## 回归

```powershell
python tools/run_tests.py
python tests/debug/test_debug_host.py
python tests/debug/test_daplink_transport.py
python tests/debug/test_factory_flash.py
python tests/boot/test_upgrade_host.py
python tools/workbench/tests/test_backend.py
python tests/test_release.py
cd tools/workbench
npm test
npm run build
npm run test:desktop
```

传输测试需要 `build/debug/nebulizer.elf` 和原生 C 测试生成的 fixture，工厂/升级测试需要 upgrade-release 产物。打包与主机模拟通过不等于真实板卡安装成功。
