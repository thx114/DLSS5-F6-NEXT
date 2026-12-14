# tools/runtime

`deploy_f6_asi.py` 根据固定 JSON plan 新建独立的 Hub 包与各游戏 runtime，并通过 `set_opt_build` 选择。依次执行 `prepare --plan <文件>`、`select --plan <文件>`；已有目录会拒绝再次 prepare。`verify --plan <文件>` 只核对磁盘选择、原文件保护清单、各游戏配置和 NR 绑定，并更新独立回执。plan 可固定各游戏的 `NrSHA256`；最近部署的 plan 记录在 `build/current-asi-deployment.json` 的 `Plan` 字段，旧记录仍需满足下述兼容要求。三游戏分别使用自己的 profile 与 NR，不把共享包默认配置当成游戏有效配置。CLI 写数据库后，已打开的 Hub 需要从托盘完整退出并重启，才能刷新构建选择缓存。

通用 ASI 插件由用户自行安装。本工具不下载、打包或复制 ASI，也不复制载荷根下的 `plugins/` 目录。plan 必须通过顶层 `UserPluginsPath` 或 `Games[]` 内同名字段（游戏字段优先）明确引用现存的绝对目录；目录必须与待生成的包及 runtimes 分离。工具将其原样投影到该游戏的 `[Plugins] Path`，保持 `LoadAsiPlugins=true`、`External=false` 和各游戏其余 SR／NR／FG 参数，不更改、加载或验证用户插件内容。示例 plan 字段：

```json
{
  "UserPluginsPath": "D:/UserPlugins/F6",
  "Games": [
    {"Biz": "hk4e_cn", "UserPluginsPath": "D:/UserPlugins/Genshin"}
  ]
}
```

示例只展示新增路径字段，其余 artifact、源码／测试身份、profile、NR 与保护清单仍须完整提供。`prepare` 会跳过载荷中任何 `.asi`；`verify` 遇到包或 runtime 内残留的 `.asi` 会拒绝认证，不会删除或迁移它们。没有 `UserPluginsPath` 的旧计划会在任何写入或 CLI 调用前明确报错，需要另建计划及 BuildId；历史计划与回执保留。原有 BuildId、EvidencePrefix、NR 固定身份和独立回执文件名继续支持，旧的插件哈希字段不再用于认证，新回执改记每游戏 `UserPluginsPath`、`UserPluginsCopied=false`、`UserPluginsExecutionVerified=false` 及顶层 `UserPluginsDistributed=false`。磁盘核验不代表插件执行、游戏加载、画面或性能验收。

部署脚本离线回归：`python -B tools/tests/test_f6_user_plugins_deployment.py`。仅在临时目录构造载荷、数据库和各游戏配置，实际执行 `prepare`／`verify`，不调用真实启动器或游戏，也不写安装目录。

已有隔离包更新 DLL 时使用 `Deploy-F6.ps1 -BuildId local/F6-ASI -Artifact <已核验DLL>`。默认 BuildId 仍是 `official/F6`；只允许该正式身份或 `local/单目录名`。该操作沿用原位写入、备份和占用时 `.next` 暂存，不改变 profile 或选择。新候选、隔离部署与共享正式部署分别记回执，不因生成 `.next` 而声称已部署。

菜单输入回归：`python OptiScaler/menu/tests/test_menu_input.py`。它运行仓库中的 ImGui 及抽取的生产后端／输入函数，验证鼠标、键盘、手柄、开关菜单与输入屏蔽；不访问游戏。新 DLL 每次打开菜单最多记录 48 条 `F6 menu input`，包括采集／消费坐标、按钮、导航与事件队列，不记录输入文本。该证据用于排查菜单冷开点击失效，不能凭离线测试宣称游戏内已修复。

`Deploy-F6.ps1` 将已构建 DLL 流写到正式文件原对象，保留 runtime hardlink，并备份原字节；构建、部署和实际游戏验收分别记录。

部署不查询游戏进程，只尝试独占打开目标DLL。目标被实际占用时，将候选写至正式DLL旁的 `OptiScaler.dll.next`，校验完整字节后发布，返回 `STAGED_NEXT_FILE_IN_USE`、`PendingArtifact`、SHA256及 `InstalledChanged=false`。这是待替换，不更新正式部署回执；权限、磁盘等其它错误仍失败。占用解除后，用候选或 `.next` 作为 `-Artifact` 再执行同一脚本原位部署，保持正式文件硬链接；不自动重命名替换。部署回归：`pwsh -NoProfile -File ./tools/tests/Test-F6Deployment.ps1`，仅操作独立夹具，不修改正式安装。

`Get-F6RunEvidence.ps1` 从已关闭或保存的日志提取版本、PID、DX11/DX12 输入日志、NR cadence、FG 深度标签、ZZZ 入口归属/SDK source、原神 SDK 输入/物理输出/owner 显示及 GPU 完成字段。它拒绝版本/PID 不符及读取期间变化的文件，输出保留原行号和最后若干样本。计数均为可能限频的日志行数，不是总调用数或成功数；owner shown 也不证明生成帧像素。Streamline Evaluate 不证明 F6 输入，queue-ordered history 不等于 GPU 完成，interval 不可相加。画面与性能验收另行进行。

`-Latency` 将每条有效 Reflex 报告拆为报告开始至队列入口 `PreQueueReportMs`、GPU 前队列、GPU 区间、GPU 结束至报告末尾四段；四段重建同一报告总长。按 PID、frame 和六个端点去重，`DuplicateReflexRows` 保留重复计数。启停边界与稳态应分开看，报告总长不能直接称作 GPU 排队。解析回归：`pwsh -NoProfile -File ./tools/tests/Test-F6LatencyEvidence.ps1`。

```powershell
pwsh -NoProfile -File ./tools/runtime/Get-F6RunEvidence.ps1 `
  -Log ./build/starrail-27252-OptiScaler.log -ExpectedPid 27252 -ExpectedCommit 0613134 `
  -Output ./build/starrail-27252-evidence.json
```

## 同源帧 NR 与 FG 色标签

在目标游戏会话的引导诊断面板中选择「导出当前诊断快照」，对明确导出的 `.trace.json` 离线核对：

```powershell
python -B tools/runtime/Analyze-F6NrFgEndpoint.py $savedTrace --pid $targetPid --disk-sha256 $artifactSha
```

只有同一源序号、源时标、代际、feature、配置和 owner 的 `NR outcome` 与后续 `final colour joined`，且实际色资源、呈现队列与 NR fence 目标值一致，才报告配对。`--evaluate-ordinal` 可选，只接受同一导出内无歧义的 Evaluate 来源记录，不把呈现、源帧与 SDK 时钟等同。环形记录已覆盖、try-lock 丢事件、路径未产出可选标签时记未观测，不报失败。退出码 `1` 表示证据冲突或明确 `FailedUncertain`，`2` 表示输入拒绝；`0` 允许缺证，不等于验证通过。磁盘 SHA 不验证进程所载 DLL 字节。

`ordered_nr_submission_and_tag_accepted` 只表示已提交的 NR 写入与实际 SDK 后备缓冲标签接收关联，不是同帧纠正像素、写回读回、SDK 消费、生成帧或扫描输出的证明；`no_present_nr_write_and_tag_accepted` 不排除场景端 NR。像素结论仍需已完成的同源读回；SDK 内部采样与实际显示需另取证。离线回归：`python -B tools/tests/test_f6_nr_fg_endpoint.py`。

可选的真实 DLL 夹具 `tools/tests/Test-F6Presentation.ps1 -FinishedPictureBridge Genshin`（或 `StarRail`）仅接收同候选源码、以单独 `IntDir`/`OutDir` 和 MSBuild `/p:F6PresentationProbe=true` 构建的专用测试 DLL；正式 DLL 不导出 `F6_Test_SetPresentationProbe`，会在启动 host 前拒绝。必须显式传入 `-Artifact`、`-RuntimeDirectory`，使用新的 `build` 子目录，且仅在显卡可用且允许测试时运行。它不会启动游戏或修改实机配置。夹具关联 mode 101 status 3 与实队列完成后的桥接缓冲读回，比较写回与下游 Present 前字节，并要求重复 Present 不再提交 NR。该夹具仍不独立测量 corrected 相对 fresh 的每像素贡献，也不验证 SDK 消费或扫描输出。

## 绝区零 DX12 未响应取证

`Get-F6ZzzHangEvidence.ps1` 只接收明确指定的一局 `session.txt`、其中命名的 OptiScaler 日志及 INI 快照、以及 Unity 日志候选。不扫描任何日志目录，不运行游戏、调试器或跟踪工具。优先使用已关闭的快照；Unity `Player.log` / `Player-prev.log` 会轮换，下一局前保存两份原始文件并保留 `LastWriteTimeUtc`。脚本用 Unity 内嵌 UTC 启动锚点和 DX12 标记关联 HSH 开始时间，不用文件名或末改时间猜 PID；同窗多个候选、缺锚点或快照超出截止时间时不采纳 Unity 崩溃行。OptiScaler PID 必须匹配；若有启动 FILETIME 和 INI 路径埋点，也会与启动记录和快照清单核对。

```powershell
$unityLogs = @($savedPlayerLog, $savedPreviousPlayerLog)
& .\tools\runtime\Get-F6ZzzHangEvidence.ps1 `
  -ExpectedPid $targetPid -Session $sessionManifest -OptiLog $optiSnapshot `
  -Config $configSnapshot -UnityLog $unityLogs -UntilUtc $evidenceEndUtc `
  -QueryWindowsEvents -Output "$PWD\build\zzz-hang-$targetPid.json"
```

- `-UntilUtc` 是实际取证结束的 ISO UTC（以 `Z` 结尾，距启动不超过六小时）；输出必须是新文件。Windows 事件默认不查询；`-QueryWindowsEvents` 仅按本时间窗查 `Application Hang/1002` 和 `nvlddmkm/153`。离线可改用 `-EventXml $eventFiles`（`Event` 或 `Events` XML）；1002 核对 payload PID 和启动 FILETIME，153 没有游戏 PID，只报告时间邻近。
- 报告区分 INI 请求、SDK 接受、同线程 `Present` 边界与栅栏超时、Unity 的 `Map` 返回和设备移除原因。`S_OK` 不能否定 GPU hang；栅栏目标值不等于栅栏身份，配置/提交也不证明生成像素。可传 `-BuildId` / `-RecordedDiskSha256` 记录已知磁盘身份；不会把它当作实机加载字节。
- 手动 A/B 每次只改一项，并分别记录设置、可比场景和运行时长。用户自行启动、调整和结束；每次重复取证并用独立 JSON。`NO_FAILURE_OBSERVED_IN_INPUTS` 表示所给证据未观察到故障，不代表修复或长时验收通过。回归：`pwsh -NoProfile -File ./tools/tests/Test-F6ZzzHangEvidence.ps1`。
- 要查故障队列，先分析现有 DRED、Unity 转储和系统 GPU 故障报告，不要求重跑。可用 `Microsoft-Windows-WerKernel/Operational` 的本局时间窗核对 `WATCHDOG` 小转储是否获准、提交时的文件名。`C:\Windows\LiveKernelReports\WATCHDOG` 可能需要管理员读取；只复制已知文件，不改权限。系统转储没有天然的游戏 PID 绑定；另一局的 Unity `crash.dmp` 不能替代它。不附加游戏，不改 TDR、注册表或用户配置。

**仅在已有转储不足、用户选择补采时**才运行以下工具。第一条是只读主机预检；第二条由用户在目标进程存在时从管理员 PowerShell 执行。`$targetPid` 填新一局的 PID，`$diskDll` 填该局使用的磁盘 `OptiScaler.dll` 绝对路径（不是进程内字节认证）。保持游戏配置和场景不变。

```powershell
& .\tools\runtime\Invoke-F6ZzzQueueTrace.ps1 -PreflightOnly
$capture = & .\tools\runtime\Invoke-F6ZzzQueueTrace.ps1 -ExpectedPid $targetPid -DiskDllPath $diskDll -Seconds 60
& .\tools\runtime\Complete-F6ZzzQueueTrace.ps1 -Capture $capture -Session $closedSessionManifest
```

最后一条在该局退出、下一局启动前执行。读取清单中的命名快照和 Unity 当前／上一份日志，以 PID、启动 FILETIME、日志／INI 路径和时间窗口核对，另存 `evidence-*`；多份可用 `-OptiLogName` 或 `-UnityDirectory` 指定。Windows 事件只接受显式保存的 `-EventXml`，不自动查询。ETL 和快照留在本地，含机器级进程、线程栈和路径，不默认上传。

采样使用命名 WPR 内存实例、`GPU.Light+CPU.Verbose`，要求 DxgKrnl 与 `CSwitch`、`ReadyThread` 栈；发现已有 WPR 或识别不了状态时拒绝启动。不自动提权；系统盘至少留 1 GiB，输出盘至少 4 GiB，WPR 临时文件定向本次 `build/zzz-trace-*/scratch`。30–60 秒是正常路径发出停止请求的时限，按回车可提前保存；ETL 合并需要额外时间。若窗口被强制关闭，读该目录 `owner.json`：先查该实例，只有仍在录才按其同名取消命令处理；不用全局 `-stop` 或 `-cancel`。

`TRACE_SAVED` 仅证明得到指定哈希的非空 ETL；`TraceStartUtc/TraceEndUtc` 是采集控制器的起止标记，环形缓冲的实际覆盖范围和丢事件情况应从 ETL 核对。在 WPA/GPUView 按目标进程创建时间、PID、适配器、上下文定位 TDR 前最后完成与首个未完成的提交、相应等待和 CPU 线程栈。若不能把停止前进的队列与对应的提交和依赖绑定，就记录未知；`Present S_OK`、私有 fence 的数值或同局出现 GPU hang 均不能补齐缺证。此采样不作性能 A/B。

离线回归：`tools/tests/Test-F6ZzzQueueTrace.ps1` 检查录制所有权与失败路径；`tools/tests/Test-F6ZzzQueueTraceBundle.ps1` 检查跨局拒绝、时间和文件身份；两者均不启动 ETW。

## 精确入场 helper 的迁移记录与限制

从启动器仓库机械迁移的两个文件，**只做参数与语法验证，未执行**：

| 文件 | 来源 | 大小 |
|---|---|---|
| `Invoke-ExactGameEntry.ps1` | `D:/CODE/HoyoDLSS5/scripts/Invoke-ExactGameEntry.ps1` | 11,118 → 12,156 B |
| `ExactGameWindowInspection.cs` | `D:/CODE/HoyoDLSS5/scripts/ExactGameWindowInspection.cs` | 5,637 B（逐字节未改） |

启动器本体、`F5GameTest` 旧大模块、配置与 profile 均未改动或搬运。

**当前已知能力限制**：launcher 源码的 `ExactGameActivationRequest.ValidateCliBatch` 和 `ExactGameClickRequest.ValidateCliBatch` 均只接受 `hk4e_cn`。脚本接受三个 Biz 只是参数化转发，不证明启动器已支持星铁/ZZZ入场；后两者当前会在 CLI preflight 被拒。未部署修改过的 launcher，不把这个 helper 称作三游戏已可用入口。

## 相对原件的改动（仅 4 处）

1. `-Biz` 改为**必填** `ValidateSet('hk4e_cn','hkrpg_bilibili','nap_cn')`，替换 CLI 调用里硬编码的 `--biz hk4e_cn`。
2. `-LauncherPath` 缺省改为现存安装根 `D:\APPS\test\TEST\HoYoShadeHub_Portable_1.4.5.0_x64_Full\HoYoShadeHub.exe`（原缺省指向已不存在的 `app-1.4.6.12\`）；显式传参仍可覆盖。
3. `child.WaitForExit()` 无界等待 → `WaitForExit($CliTimeoutSeconds * 1000)`，新增 `-CliTimeoutSeconds`（`ValidateRange(1,120)`，缺省 60）。
4. 超时分支：写 `result.json`（`waitOutcome = UNKNOWN_TIMEOUT`、`exitCode = null`）后直接抛错 —— **不读 `ExitCode`、不重试、不 kill 子 CLI、不终止游戏**；只有确认已退出才读取 `ExitCode`。

精准绑定语义原样保留：`ExpectedPid` + `ExpectedCreationFileTime`（FILETIME）+ `MainModule.FileName` 镜像比对 + `ExpectedWindow`/`ResolveWindow` 唯一候选 + 前台/可见/最小化检查 + 单次 `activate_game` / 单次 `click_game`，失败即停不重试。

## 用法

```powershell
# 已在提升权限的 PowerShell 会话中运行
pwsh -NoProfile -File .\tools\runtime\Invoke-ExactGameEntry.ps1 `
  -ExpectedPid <pid> -ExpectedCreationFileTime <filetime> -Biz hk4e_cn [-ResolveWindow]
```

## 验证边界（本次实际做了什么）

- PowerShell `Parser::ParseFile`：**无语法错误**（1504 tokens）。
- 参数元数据核对：12 个参数，`Biz` 为 `Mandatory` + `ValidateSet`，`CliTimeoutSeconds` 带 `ValidateRange(1,120)` 缺省 60，`LauncherPath` 缺省为现存 exe，`ExpectedPid`/`ExpectedCreationFileTime` 仍必填。
- C# 成员核对通过；Lead 另用 `Add-Type -LiteralPath ./tools/runtime/ExactGameWindowInspection.cs` 实际编译成功，两个公开类型均可加载，没有调用窗口查询或输入方法。
- **未运行**：未执行 helper、未启动启动器 CLI、未启动/关闭游戏、未部署、未写 profile。因此点击/入场结果仍为 UNKNOWN。

## 注意

- 脚本首行要求**已提升权限**的会话，且 `LauncherPath` 必须是存在的绝对 exe 路径，否则在动作前就 throw。
- 记录目录固定写到 `%TEMP%\hys-exact-entry-<guid>\`（原逻辑，未改）。

## 外部注入链 helper（Invoke-F6ExternalInjectChain.ps1）

用于「游戏进程内需要多个模块、且顺序有依赖」的本地链路：外部帧生成提供者必须先于宿主初始化，插件 DLL 最后加载。

```powershell
# 已在提升权限的 PowerShell 会话中运行
pwsh -NoProfile -File .\tools\runtime\Invoke-F6ExternalInjectChain.ps1 `
  -GameExe '<game exe absolute path>' `
  -Entries @(
    @{ Name='external-fg'; Path='<dll absolute path>'; DelayMs=250 },
    @{ Name='bridge';      Path='<dll absolute path>'; DelayMs=300 },
    @{ Name='optiscaler';  Path='<dll absolute path>'; DelayMs=600 },
    @{ Name='plugin';      Path='<dll absolute path>'; DelayMs=0   }
  )
```

- 只注入调用方给出的绝对路径；不发现、不复制、不改写任何 DLL，也不改启动器数据库 / profiles / 预设。
- 启动前先校验全部必填条目，缺文件直接 throw；可选条目（`Required=$false`）缺失时跳过并记日志。
- 日志缺省写到 `%TEMP%\f6-inject-chain-<utc>\inject-chain.log`；全部成功 exit 0，任一条失败 exit 3。

**验证边界**：脚本在本仓库只做**语法与参数校验**，未在仓库内启动游戏执行；注入顺序、配置与实测数据见 [docs/F6-EXTERNAL-INJECT-20261214.md](../../docs/F6-EXTERNAL-INJECT-20261214.md)。