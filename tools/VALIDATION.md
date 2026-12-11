# 工具整理与发布验证（2026-10-16）

## 源码迁移和主机测试

- 原生 C：10 组通过，包含实际 Boot 更新实现的 CRC、边界、重试、有效记录提交和模拟掉电恢复。
- SWD 邮箱：13 项通过；DAPLink：3 项通过；工厂镜像/烧录 mock：5 项通过。
- 串口升级：7 项通过（真实 C Boot 模拟器，不是真实板卡）。
- Electron Python 后台：3 项通过；发布脚本：9 项通过。
- 前端：6 项通过，TypeScript/Vite 构建通过。
- Electron 桌面集成：真实进程、隔离 preload、Python RPC、参数草稿、确认门控和合成曲线通过。
- 重新打包硬件后台通过；实际 win-unpacked 程序在外部 Python 不可用时成功启动内置后台、枚举端口和解析工厂 HEX。
- 便携 EXE 已重新生成：`tools/workbench/release/Nebulizer-Workbench-1.0.0-x64.exe`，117715827 字节，SHA256 `cc1225983408e65a11cd9596273f3618adbfd29ddd5f67d7c336b3bcc81f70b6`。

## 实际生成的交付物

- 工厂：`build/deliveries/factory-upgrade-release-20261016-131100/`，含 factory HEX/BIN、匹配 App/Boot ELF、NFU、MAP、ZIP、日志和哈希。
- 签名包及真实上传回执：`build/deliveries/SLK-Nebulizer-stm32app-V0.0.3.20261016-upload/`。
- 发布默认公钥参数的离线 smoke 包：`build/deliveries/default-key-smoke-V0.0.4.20261016/`，只在本机生成，**未上传**。
- 私钥没有进入任何交付目录；`git check-ignore crt/artifact-private.pem` 确认已忽略。
- 旧采样 CSV 保留为 `records/legacy-nebulizer-record.csv`（802328 字节）。

## 实际服务器操作

- 真实 Mender Artifact 上传返回 HTTP 201，读回核验名称、模块、device_type 与负载哈希通过。
- Artifact：`SLK-Nebulizer-stm32app-V0.0.3.20261016`。
- Artifact ID：`2abbfe0a-21ba-4242-86d7-a5216a307188`。
- 用户随后明确要求创建安装任务，POST 返回 HTTP 201。
- Deployment ID：`1f00947c-3a3e-4888-b78e-abc43e6b280a`，创建时 pending。
- 仅目标设备 UUID：`a50f7e14-0177-4419-bd1f-225a394e565d`；身份 device_id `slk-nebulizer-a8500f8c-5149-449a-937f-fd0a25b88264`，accepted，device_type 完全匹配。
- 创建前 pending/inprogress 部署列表均为空；未选择其他产品或 All devices。
- 后续查询已被设备领取，部署 inprogress，设备 downloading，substate 为 `Executing script: Download_Enter_00_slk-consent`；这是人工许可脚本阶段，不能据此声称安装成功。

## 证据边界

当前记录不表示设备已经确认或安装。没有操作实板控制输出、串口烧写或工厂烧录；实板正常升级、错误签名、真实断网/断电恢复和实际输出拒绝安装仍需现场验证。上述协议模拟和 mock 不作为真实停止状态。

验签公钥已验过服务器既有 V0.0.2 包，确认同签名者；没有独立读取 T113 实际信任公钥。NFU 内层仅 CRC，MCU 无在线应用版本查询，无 A/B 自动回退。

服务器源码目录始终只读；管理 API 上传与创建任务为独立、已获用户授权的服务器操作。未改其他产品配置或任务。

## 后续任务失败调查

同一任务于北京时间 2026-10-16 13:31 结束，failure。服务器原始日志已保存于该发布目录 `deployment-failure.log`。

- 签名认证明确成功：`Installer: authenticated digital signature of artifact`。
- 已进入 ArtifactInstall，实际报错为 `SLK OTA: MCU UART still owned by PID 11284`，更新模块 exit status 1。
- 随后的 ArtifactFailure 报单 App 不支持回滚、保留负载/journal；Cleanup 报 `MCU recovery required; refusing cleanup/unlock of uncommitted update`。
- Web 上残留的 Download_Enter 确认脚本 substate 不是本次实际失败位置；以按时间记录的原始日志为准。
- `_INCONSISTENT` 是客户端失败状态标记，不证明目标 MCU 版本已安装，也不能单凭现有日志断定 MCU 已擦写或完全未写。
- 修复需要板端连接和实际安装模块源码：核对日志中 PID 对应程序（PID 可能已变化）、串口持有者及进程监护、释放顺序和事务阶段。不能直接 kill、删锁/journal、伪造版本或重新分配任务代替恢复。
- 当前尚未获得 T113 实际连接和对应 SDK 路径；尚未修复板端问题，未创建重试部署。

## 2026-10-26 新云端 API 发布

- 新服务器：`https://snd.sanitlook.cn:18443`。普通 urllib、OpenSSL/curl 和 Schannel 握手均失败，但 curl_cffi 的 Chrome 兼容 TLS 客户端可直接通过 API 访问。原因具体发生在服务器或链路的哪一层尚未确定。
- 未关闭证书验证；继续使用现有 CA 验证域名和证书。没有使用 SSH、浏览器登录 Token 或浏览器文件权限。
- 新增发布选项 `-HttpClient chrome` / `--http-client chrome`，可选依赖装入 `build/api-http-libs`；默认 urllib 保留。发布回归 11 项通过。
- 实际上传并读回校验 `SLK-Nebulizer-stm32app-V0.0.7.20261026`，Artifact ID：`395e55ef-850c-42f3-af99-2bc656182591`。
- 负载 SHA256：`e5ffda3bb4a9477e5df7c8031aae1717fbb8de9612971fa3bc762eef952ef5b1`，与已迁移的 V0.0.6 相同；这次仅增加发布版本号，没有新增 MCU 功能变化。
- 核实旧 V0.0.6 任务为 pending、device_count=0、设备记录为空，且目标仅 Nebulizer 后，单独 abort 该未领取任务，避免同一设备同时排两次升级。未操作 SND100 的任务。
- 新 Deployment ID：`c07d0b5d-ab1a-4b07-ae1b-74c500c49ada`，创建时 pending，目标 UUID `a50f7e14-0177-4419-bd1f-225a394e565d`，保留设备端人工确认。
- 产物及上传、任务替换回执：`build/deliveries/SLK-Nebulizer-stm32app-V0.0.7.20261026-cloud/`。
- 未执行设备端安装或实板验收；发布成功不等于安装成功。云服务器及本地服务器源码配置未修改。
