# DLSS5 F6 NEXT

[English](README.en.md)

基于 OptiScaler 开发的实验性图像增强项目，主要面向原神、崩坏：星穹铁道和绝区零，提供超分辨率（SR）、神经渲染（NR）、帧生成（FG）以及 NR 细节保留的配置与调试界面。

项目仍在开发中，画面质量、兼容性和延迟均有待改善。使用前请先阅读下方的[已知问题](#已知问题)，按游戏和显卡分别调整设置。

当前正式离线覆盖包为 **F6 v5.3.1**，搭配 F6 Launcher 1.5.0。见[发行说明](docs/F6-5.3.1-RELEASE.md)了解更新、校验值及公开范围。

公开源码快照包含这一版的 F6 图形宿主（SR、NR、FG 等）。使用 VS 2022 Build Tools、Windows SDK 和 PowerShell 7 执行 `./build.ps1 -MSBuildPath <MSBuild.exe>` 可构建公开的 `OptiScaler.dll`。此构建不包含或加载私有 MOD ASI，也不能替换正式覆盖包里的配对 DLL。

## 功能说明

| 功能 | 用途 |
|---|---|
| SR：超分辨率 | 将较低渲染分辨率的画面重建到输出分辨率 |
| NR：神经渲染 | 对画面进行神经渲染处理，提供模型、强度等调节项 |
| NR 细节保留 | 在帧间保留 NR 产生的细节，提供历史时长、强度和调试预览 |
| FG：帧生成 | 接入帧生成，并分别配置输入来源、输出方式和生成帧请求 |
| 调试界面 | 查看输入资源、NR 历史贡献、运行状态和计时信息；计时目前有已知缺陷 |

SR、NR 和 FG 分别配置。开启其中一项，不代表另外两项已经生效；请求的生成帧数量也不等于实际显示帧率。

**40系6倍帧生成由asi提供，本项目无相关代码，也不分发asi**

## 使用前准备

- Windows x64，以及与所选功能匹配的显卡、驱动和运行库。
- 能加载 OptiScaler 的游戏接入方式，及其对应的完整运行目录。
- 使用 NVIDIA SR／NR／FG 时，分别准备兼容的运行库。目前 NR 面向 NVIDIA RTX，具体型号兼容取决于配套模型和运行时；AMD NR、Intel NR 和不同显卡的自动配置仍在开发计划中。
- 采用外部 FSR 桥接入时，按桥项目说明准备桥及游戏设置。不同游戏的接入方式不能直接互换。

首次安装前备份原有配置。原神、星铁、绝区零分别保存自己的设置和运行库选择。

## 接入与使用

### 1. 准备运行目录

在已有的、与目标游戏兼容的 OptiScaler 运行包中使用本项目 DLL，保留原包所需的运行库、配置及配套子目录。不要只复制主 DLL 后就认为 SR、NR 和 FG 的依赖已经齐全。

| 组件 | 需要保留的配套文件 |
|---|---|
| NR | 匹配的 `nvngx_dlssnr.dll` 与 `nvngx.dll_dlssnr.dll` |
| Streamline FG | 依赖根下完整且版本匹配的 `streamline/`，包括 `sl.*` 与 `nvngx_dlssg.dll` |
| 配置与其他依赖 | 各游戏配置、原包的其他运行库及许可证；`[Libraries] OptiDllPath` 应指向实际依赖根 |

如果使用支持自定义 OptiScaler 包的启动器，按启动器的导入方式选择该运行目录，再为目标游戏选择它。直接使用加载器时，遵循该加载器的目录和 DLL 命名规则。

- **原神：** 当前接入依赖[外部 FSR→DLSS／NGX 桥](https://github.com/AizawaHikaru233/genshin_fsr_brigde)，游戏中选择 FSR 抗锯齿，并按桥说明配置；单独放入本项目 DLL 不会自动接通原神输入。
- **星铁、绝区零：** 沿用各自兼容的接入方式及独立配置，使用所需的游戏 DLSS 选项或外部桥。菜单能打开、游戏已开启 DLSS，都不能单独证明 SR／NR／FG 输入已经接通。

更换配置或运行库后，重新启动游戏加载。

### 2. 打开界面，逐项启用

使用当前配置指定的菜单快捷键打开界面。源码默认快捷键是 **Insert**，运行包或个人预设可能修改此键。

菜单底部的 **CN / EN** 可以切换中英文，点击“保存设置”保留选择。

1. 先确认 SR 能接收到游戏画面，再调整超分方式与画质。
2. 单独开启 NR，确认效果后再调节模型和强度。
3. 需要时开启 NR 细节保留，观察移动物体、遮挡变化和背景是否出现残影。
4. 最后启用 FG，确认输入来源与输出方式，并观察流畅度及延迟。

每次只改一类设置，便于判断效果来自哪一项。NR 模型和细节保留都会增加开销；具体耗时取决于显卡、分辨率和参数。

### 3. 使用自备 ASI 插件

ASI 可从 [dashdogy/MFG-Unlocker Releases](https://github.com/dashdogy/MFG-Unlocker/releases) 获取，接入与菜单说明见[上游 OptiScaler 文档](https://github.com/dashdogy/MFG-Unlocker/blob/main/docs/optiscaler.md#menus)。

解压后，将 `MFGUnlocker.dll` 重命名为 `MFGUnlocker.asi`（仅更改扩展名），放入用户自己的独立插件目录，再在该游戏实际使用的 `OptiScaler.ini` 中配置：

```ini
[Plugins]
Path = <用户插件目录的绝对路径>
LoadAsiPlugins = true
```

把占位符替换为真实路径，再重新启动游戏。项目提供通用插件加载入口，不下载、打包或复制 ASI。插件是否初始化、SDK 是否支持请求的功能、最终画面是否正确，需要分别确认。

使用本项目的帧生成链路时，`[FrameGen] External = false`；ASI 插件与这一设置是不同的配置项。

星铁可选用自备的 `NgxFeatureCache.asi` 缓存 SR 对象，减少进入、退出 UI 时反复创建功能的开销。将插件及其 `NgxFeatureCache.ini` 一起放入星铁专用插件目录，再配置上述 `Path`。当前 F6 已移除内置 PersistentSR 对象池；该插件单独负责 SR 对象复用，NR 和 FG 仍独立配置。插件不随项目分发，UI 卡顿是否改善需要按设备实测；它不提供缺少深度、运动输入时的菜单 FG。

## 三游戏配置

以下为 **2026-11-13** 从三款游戏各自当前运行目录导出的配置快照，保留各自的 SR、NR、细节保留、FG 和界面参数，供参考和调整。

| 游戏 | 配置文件 | NR `WorkingScale` | 配套 NR 库 |
|---|---|---|---|
| 原神 | [OptiScaler.ini](configs/genshin/OptiScaler.ini) | `0.84` | 自定义版本，需自行准备 |
| 崩坏：星穹铁道 | [OptiScaler.ini](configs/star-rail/OptiScaler.ini) | `0.86` | `310.9.16-SF` |
| 绝区零 | [OptiScaler.ini](configs/zenless-zone-zero/OptiScaler.ini) | `0.81` | `310.9.16-SF` |

三份配置均保留 `FGInput=Upscaler`、`FGOutput=DLSSG`、`External=false`、`LoadAsiPlugins=true` 和 5 张生成帧请求（目标总倍率 6×）；实际支持能力与显示倍率仍取决于显卡、运行库及用户自备 ASI。

1. 备份目标游戏现有配置，将对应文件保存为该游戏实际加载的 `OptiScaler.ini`。使用启动器时，通过其配置导入或持久化方式应用，避免启动时被旧预设覆盖。
2. 将 `[Libraries] OptiDllPath = <DEPENDENCY_ROOT>` 替换为自己的依赖根目录绝对路径（目录，不是 DLL 文件），将 `[Plugins] Path = <USER_PLUGIN_DIRECTORY>` 替换为自己的插件目录绝对路径。使用前须替换整个占位符，包括尖括号。
3. 准备对应运行库和插件，再手动重启游戏加载；未使用 ASI 时，自行调整插件开关和 FG 请求。

公开副本已去掉本机路径，日志文件名恢复为 `auto`，并移除当前 F6 不再读取的历史帧生成项。这些是当前设置快照，仍受下方已知问题影响，不代表通用推荐预设或实机验收通过；INI 不包含 DLL、模型或 ASI。

## 已知问题

以下为截至 **2026-11-13** 用户确认的未解决事项：

- 帧生成有残影。
- NR 细节保留有残影。
- HUDless 无法工作。
- 帧生成会导致 GPU 略微排队。
- NR 细节会在深度不同的物体上保留，对背景效果不佳。
- 超分耗时较高。
- NR 细节保留耗时较高，延迟较高。
- 帧计时没有计入 FG，也不显示帧数。
- Reflex 计时将模拟和排队错误地计入第一个计时项。

目前不能只凭界面计时判断 FG 的完整开销、实际显示帧率或各段延迟。

## 开发计划

- [ ] GIMI 接入与兼容完善。
- [ ] ReShade 在超分前执行。
- [ ] XeFG 接入与验证。
- [ ] AMD NR。
- [ ] Intel NR。
- [ ] 不同显卡设备的自动配置。
- [ ] UI 重构。

这些项目仍待完成；仓库中已有相关代码或选项，不代表完整功能已可用。

## 从源码构建

产品源码位于 `codex/f6-rewrite` 分支。准备 Visual Studio 2022 C++ 构建工具、MSVC v143 和 Windows SDK，在其开发者 PowerShell 中执行：

```powershell
git clone --branch codex/f6-rewrite https://github.com/thx114/DLSS5-F6-NEXT.git
cd DLSS5-F6-NEXT
$repoRoot = (Get-Location).Path
$null = [IO.Directory]::CreateDirectory("$repoRoot/build")
$compilerWorkers = [Math]::Min(8, [Environment]::ProcessorCount)
$savedCompilerFlags = $env:_CL_
try {
  $env:_CL_ = "/MP$compilerWorkers /FS"
  MSBuild .\OptiScaler\OptiScaler.vcxproj /t:Build /m:1 `
    /p:Configuration=Release /p:Platform=x64 `
    "/p:SolutionDir=$repoRoot/" "/p:IntDir=$repoRoot/build/obj/" `
    "/p:OutDir=$repoRoot/build/out/" /p:PostBuildEventUseInBuild=false `
    /fileLogger "/fileLoggerParameters:LogFile=$repoRoot/build/msbuild.log;Verbosity=normal;Encoding=UTF-8"
  if ($LASTEXITCODE -ne 0) { throw "MSBuild failed: $LASTEXITCODE" }
} finally {
  $env:_CL_ = $savedCompilerFlags
}
```

`OptiScaler/` 与 `external/` 保持同级。默认最多使用 8 个编译工作进程。产物为 `build/out/OptiScaler.dll`，UTF-8 构建日志为 `build/msbuild.log`；运行库准备和游戏接入按上文进行。

## 反馈问题

提交反馈时，请附上游戏及版本、显卡与驱动、所用构建、渲染接口、分辨率，以及 SR／NR／细节保留／FG 的开关与参数。尽量说明复现步骤，并提供对应日志或画面，区分残影、掉帧、延迟和计时显示异常。

输入预览与 NR 历史调试方法见[产品分支的诊断说明](https://github.com/thx114/DLSS5-F6-NEXT/blob/codex/f6-rewrite/docs/F6-GUIDE-DIAGNOSTICS.md)。开发协作规则见 [AGENTS.md](AGENTS.md)。

## 许可证

项目许可证见 [LICENSE](LICENSE)，第三方署名见 [Licenses](Licenses/) 及各依赖目录。
