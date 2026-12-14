# 外部注入链（外部 FG 提供者 + 启动器插件）实测记录（2026-12-14）

本文记录一条在本机跑通的**外部注入链**：游戏进程在 OptiScaler 初始化之前先加载一个外部帧生成提供者，随后依次加载 FSR Bridge、OptiScaler 与启动器插件 DLL。配套工具为 [`tools/runtime/Invoke-F6ExternalInjectChain.ps1`](../tools/runtime/Invoke-F6ExternalInjectChain.ps1)。

**边界**：本文只记录注入顺序、配置与日志判据。**不包含任何二进制、不包含原始日志文件、不修改启动器数据库 / profiles / 预设**。所有第三方 DLL 均由用户自备，路径由调用方以参数给出。

## 1. 现场

| 项 | 值 |
|---|---|
| GPU / 驱动 | NVIDIA GeForce RTX 5080 / `r620_97`（日志 `driver.branch`） |
| 游戏 | 原神 7.2.0（国服 `hk4e_cn`），3840×2160 |
| 宿主 | OptiScaler `0.1.29-final (9038646c)`，`36,045,824 B` |
| 外部 FG 提供者 | `dlssg_for_sm86` 0.4.3-bugfix2，`version.dll` 代理形态 |
| 插件 DLL | `FufuLauncher.UnlockerIsland.dll` 1.7.2.0+2611 |
| 生效会话 | PID `9456`（2026-12-14 19:55:51 启动） |

组件 SHA256（仅用于身份绑定，不作为分发依据）：

| 文件 | SHA256 |
|---|---|
| 外部提供者 `version.dll` | `898190fe1521027cd6b3a2a881a2558a993be7dbf9c94ec90c6128e36f634a56` |
| 外部提供者 `dlssg_sm86.ini` | `59d98def6dd549245eef1a2ee7de4906e15a35f20c071b1a76b617ce345556dc` |
| 插件 DLL | `6424fae1c6fb7f490f9058db5b944efc860e23aceada2ba82fda8647773711c0` |
| 宿主 `OptiScaler.dll` | `03c0951d65d42985cac388f3384f56da245ffbdde32c6e5024fc7af4d6f24be2` |

## 2. 注入顺序与理由

```
① 外部 FG 提供者   version.dll（用户自备）      DelayMs=250
② Dx11FsrBridge    Dx11FsrBridge.dll             DelayMs=300
③ OptiScaler       OptiScaler.dll                DelayMs=600
④ 插件 DLL         FufuLauncher.UnlockerIsland.dll   DelayMs=0
```

- **① 必须最先**：外部提供者靠 `LoadLibrary` 钩子替换宿主随后请求的 `nvngx_dlssg.dll`。宿主在注入后约 100 ms 内就解析该路径（日志 `Util::FindFilePath nvngx_dlssg.dll found at …`），晚于它则钩子装不上。
- **②③ 与既有链路一致**：Bridge 先于 OptiScaler，保证 SR 输入走桥。
- **④ 最后**：插件只改渲染比例类设置，不参与 SR/FG 初始化。
- **ReShade 不注入**：由宿主自己加载；重复注入会导致 `Another ReShade instance was already loaded`。

## 3. 配置（外部提供者侧）

```ini
[General]
Enabled=1
[FrameGeneration]
Engine=XeSS
MaxGeneratedFrames=3
[SuperResolution]
Mode=Off
[RayReconstruction]
Mode=Off
[Runtime]
Mode=Bundled
[Logging]
Level=2
[Compatibility]
SpoofArchToGame=0
```

- `Engine=XeSS` 走该提供者自带的 XeSS-FG 模型；`MaxGeneratedFrames=3` = 4X。
- `[SuperResolution] Mode=Off`：超分仍由宿主负责，提供者不得抢。
- `SpoofArchToGame=0`：本机是 RTX 50，在提供者支持范围内；关闭架构伪装可避免与宿主的 NVAPI 代理互相覆盖导出表。

宿主侧保持：`[FrameGen] FGOutput=DLSSG`、`External=false`、`Enabled=true` —— 宿主继续当帧生成宿主，低延迟仍由宿主提供。

## 4. 日志判据（生效会话 PID 9456）

提供者日志（`dlssg_sm86\logs\dlssg_sm86.log`）：

```
{"event":"runtime_redirect", ...}                                  ← 接管宿主对 nvngx_dlssg 的请求
{"event":"xefg_requested","max_generated_frames":3,"mode":"quality", ...}
{"event":"fg_gate_create_feature","feature_id":11,
 "parameters":{"multi_frame_count":3,"multi_frame_count_max":3,"width":3840,"height":2160},
 "succeeded":true}
```

宿主日志（`OptiScaler.log`）：

```
FrameGen.Enabled: true / FrameGen.External: false / FrameGen.FGOutput: DLSSG
DlssNr::ApplyToFinishedPictureInternal ... FG true
```

说明：`foreign_fg_mod{kind:"optiscaler"}` 每会话 2 条，属提供者对该宿主的**识别提示**，其 `effect` 为 `logged only; nothing was changed`，不构成故障。

## 5. 实测数据（PresentMon 15 s，生效会话 PID 9456）

| 指标 | 值 |
|---|---|
| 输出帧率（含生成帧） | 平均 215.8；逐秒 211–220 |
| 源帧（真实帧） | 58.2（中位间隔 17.17 ms） |
| 输入→显示延迟 | 中位 22.90 ms / p95 32.60 ms |
| 插帧倍率 | 输出 ÷ 源 ≈ 3.7×（档位 4X） |
| NR | `finished picture ... FG true`，applied 约 97%（同会话 `applied=14025 / presents=14400`） |

对照说明：本机在纯 DLSS-G 4X 会话下，主观可观察到跑图过程中的间歇抽帧，并在快速转视角时出现运动拖影；换到本链路后两者均不再出现（用户实测观感）。该对照为主观记录，未做盲测。

## 6. 已知现象（非本链引入）

| 现象 | 结论 |
|---|---|
| `eDLSSGStatusFailReflexNotDetectedAtRuntime`（启动后 2 分钟内出现数次） | 逐会话比对：**无外部提供者的纯 DLSS-G 会话里同样出现**，属既有现象 |
| `DisableRetainedProvider ... submissions blocked` | 同上，多个纯 DLSS-G 会话均有 |
| 帧生成特性在一局内被重建数次 | 宿主换 feature handle 的正常行为；`succeeded:true` 全程成立 |
| 外部提供者的 `foreign_fg_mod` 警告 | `effect` 明确为仅记录 |

## 7. 插件 DLL 侧

链尾的插件 DLL 是独立的第三方组件：它自带配置文件并由其自身维护，**本记录不收录其任何键值**，也不把本机配置写进仓库。本仓库只关心三件事：

| 事项 | 结论 |
|---|---|
| 注入位置 | 放在链尾（宿主之后）。它只改渲染比例类设置，不参与 SR / FG 初始化；放到宿主之前会改变宿主解析输入尺寸的时机 |
| 加载判定 | 注入返回 `OK` 只代表 `LoadLibraryW` 成功。插件是否真正生效由它自己的日志或界面判定，不属于本记录的验证范围 |
| 配置归属 | 全部由插件自身维护；本工具不写入、不覆盖、不改名其配置文件，也不读取其内容 |

因此文档与脚本示例中只保留 `<dll absolute path>` 一类占位，不出现任何具体插件配置项。
## 8. 边界与未验证项

- 本记录**只覆盖 DX11 单一游戏与单一会话**；DX12 / Vulkan 后端未测。
- **未做**长时间（>1 h）稳定性、跨图/传送场景、与 HDR 变体的组合验证。
- **未验证**插件 DLL 在宿主注入顺序变化（例如放到 OptiScaler 之后）时的行为。
- 工具脚本本身在本仓库只做**语法与参数校验**；本记录的链路由外部启动器执行，两者不是同一次运行。

## 9. 回滚

1. 从注入链中移除外部件条目（工具参数，或外部启动脚本中的 `$EnableSm86` 一类开关）；
2. 删除外部提供者目录（用户自备路径）；
3. 宿主配置无需改动——本链路未修改 `OptiScaler.ini`。
