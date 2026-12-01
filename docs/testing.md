# 测试方法

[README](../README.md) · [构建](building.md) · [兼容性](compatibility.md)

自动基础测试及手动真实采集工作流见 [GitHub CI](ci.md)。手动工作流使用独立 libobs 测试宿主执行实际采集和录制，不代替下文 OBS 主界面操作验收。

## OBS 跨版本加载

常规验收使用编译 SDK 对应的最新官方正式版。可用下面的命令验证同一插件在指定宿主中的加载行为，目录须包含 `bin/64bit/obs.dll` 和配套运行库。

```powershell
python tools/validate-window-compatibility.py --mode contract --runtime "<OBS 目录>" --output-dir "validation/runs/<本次加载测试>"
```

此入口验证模块加载、来源注册、属性、保存恢复、删除及 OBS 标记为 UI 线程的加载回调中无版本警告，并在独立目录验证缺少捕获模块和缺少 `winrt_capture_width` 时的具体错误。测试替身仅用于失败注入，不安装到 OBS。日志记录实际宿主和编译 SDK 版本；这项检查不启动音视频捕获，仍应使用下述视频、音频入口完成实际采集验收。

版本号不同本身不弹窗或发出警告；已知不兼容、缺少接口及实际初始化失败仍会报告。按名称加载不能核验 DLL 的同名函数签名；升级审核须对照官方声明和运行测试，不将导出名称相同当作签名已验证。

## 准备

使用 Windows x64 的交互式桌面，按 [构建文档](building.md)启用 `AMWC_BUILD_OBS_PROBE`。所有测试程序仅用于开发。

默认入口查询 OBS 官方最新正式版，核对 `dependency-lock.json` 中的 SDK 标签和官方 Windows x64 ZIP 的 SHA-256，并将运行库解压至 `.deps/obs-runtimes/<版本>/`。发现新正式版时，先同步 SDK 再进行验收。后续运行复用同版本文件。录制使用该版本随附的 x264、FFmpeg 和封装器。需要离线对照已有宿主时，Python 视频入口可显式传入 `--runtime`，报告会记录实际版本。

视频与音频跨屏测试需要两个显示器。单屏视频会跳过跨屏步骤，音频范围对照则要求第二显示器。资源测试串行运行，并关闭其他活动捕获进程。每次使用新的证据目录，保存命令、退出码、DLL 哈希及环境。

## 基础与静态检查

```powershell
ctest --preset windows-tests
.\build\windows\Release\amwc-rules-tests.exe --audio-rules
python tests/package-tests.py
$amwcEvidence = Join-Path (Get-Location) ('validation/runs/static-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
python tools/audit-audio-static.py --objdump "C:\Tools\bin\objdump.exe" --output-dir $amwcEvidence
```

CTest 包含捕获切换、初始化节流、停顿后恢复及延后释放策略、Windows 光标图像/热区/AND-XOR 解码与 500 次 GDI 资源释放、几何/身份规则、构建身份、终端编码和无声 fixture 烟雾测试。终端编码回归优先在 PowerShell 7 下运行；若同时存在 Windows PowerShell 5.1，也验证回退路径。各宿主均从 GBK（936）和 UTF-8（65001）两种初始状态验证中文标准输出/错误、中文日志路径、UTF-8 日志、错误退出和编码恢复。构建身份覆盖开发/正式模式、参数覆盖清单、缺失 Git、非法版本，以及实际生成的 JSON 和 C++ 元数据；覆盖类型时检查清单没有被改写。静态审计检查正式 SDK 声明、内置音频契约、单一音频路由和产品导入表，可用 `--objdump` 指定 GNU objdump，或用 `--dumpbin` 指定 MSVC 的 `dumpbin.exe`；二者仅用于读取自己的产物。它不启动 OBS，也不替代运行验证。

打包回归使用隔离样本检查 ZIP 结构、开发/正式版标识、版本与发布类型一致性、摘要、依赖引用、证据对应关系和路径边界；许可证不属于打包检查。

## 视频与来源生命周期

以下命令从工程根目录执行。测试只操作自有 fixture 窗口；光标阶段临时移动鼠标、改变测试窗口置顶状态，结束后恢复。光标准备最多尝试 5 次定位，每次最多读取 5 次状态、间隔 25ms，须连续两次确认真实坐标、可见光标和命中测试窗口。Windows 调用返回成功不能替代这些检查；持续失败会终止该组回归，不跳过。`CURSOR_PLACEMENT` 记录调用失败数、实际/目标坐标及命中窗口；异常时另记录线程/输入桌面、窗口站写权限与光标限制矩形。测试不会切换系统桌面、自动提权或解除其他程序的光标限制。原位置读取失败时不启动光标阶段，避免结束时误移到 `(0,0)`。纯策略测试 `cursor-placement` 注入瞬时失败、持续失败、错误坐标、遮挡和不稳定位置，在 CI 中不操作真实鼠标。

共享桌面上可为 `validate-window-compatibility.py` 增加 `--cursor-gate`：宿主在光标阶段前写入对应模式目录的 `cursor-ready`，确认可以暂停鼠标操作后，在同目录新建 `cursor-continue` 空文件即继续。等待最多 120 秒，超时会失败；完成后写入 `cursor-done`。该选项不跳过或放宽像素断言，默认 CI 不等待。

光标像素断言失败时保存 `cursor-failure-*.bmp`，日志同时记录实际/预期位置、命中窗口、采集边界及后端，用于区分采集错误与外部鼠标输入干扰；失败仍然报告，不自动跳过。

```powershell
$amwcRoot = (Get-Location).Path
$amwcRuntime = .\tools\test-runtime.ps1
$amwcFixtureExe = (Resolve-Path '.\build\windows\Release\amwc-window-fixture.exe').Path
$amwcDll = (Resolve-Path '.\build\windows\Release\app-multiwindow-capture.dll').Path
$amwcEvidence = Join-Path $amwcRoot ('validation/runs/video-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
New-Item -ItemType Directory -Path $amwcEvidence | Out-Null
$amwcSavedPath = $env:PATH
$env:PATH = (Join-Path $amwcRuntime 'bin/64bit') + ';' + $env:PATH
$amwcFixture = $null
$amwcReplacement = $null
try {
    $amwcFixture = Start-Process -FilePath $amwcFixtureExe -ArgumentList '--stability','--no-audio' -WindowStyle Hidden -PassThru
    $amwcReplacement = Start-Process -FilePath $amwcFixtureExe -ArgumentList '--stability','--no-audio' -WindowStyle Hidden -PassThru
    Start-Sleep -Seconds 2
    & .\build\windows\Release\amwc-video-integration.exe $amwcRuntime $amwcDll $amwcFixture.Id 100 $amwcEvidence $amwcReplacement.Id *> (Join-Path $amwcEvidence 'video.txt')
    $amwcExit = $LASTEXITCODE
    @{ ExitCode=$amwcExit; PluginSha256=(Get-FileHash -LiteralPath $amwcDll).Hash } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $amwcEvidence 'run.json') -Encoding UTF8
    if ($amwcExit) { throw '视频回归失败，查看证据目录' }
} finally {
    if ($amwcFixture -and -not $amwcFixture.HasExited) { & $amwcFixtureExe --stop $amwcFixture.Id }
    if ($amwcReplacement -and -not $amwcReplacement.HasExited) { & $amwcFixtureExe --stop $amwcReplacement.Id }
    $env:PATH = $amwcSavedPath
}
```

测试首先不填写显示器，检查新来源直接产生实际像素，再验证无效显式显示器时透明且保留禁用选项、切回自动后恢复、自动模式随主窗口跨屏更新原点、手动指定时保持固定。读取 OBS 属性验证有效但没有应用窗口的显示器出现“其他显示器”警告、全部隐藏时出现可见性警告，并检查恢复后提示正常且实际像素恢复。随后检查日志中的实际图像、发现新窗、同名窗口、移动/缩放、裁剪、遮挡、跨屏、光标、目标失效及资源计数。移动/缩放仍要求所有抽样帧有图像，并持续改变位置或尺寸；失败时 `MOTION_EMPTY` 分别记录内部窗口像素、最终合成中目标颜色像素、尺寸、场景项可见性及后端状态。不要把内部源的空图像直接解释成最终输出空白。来源创建次数为命令中的 `100`。

原生窗口源对照可将 `$amwcDll` 参数替换为 `native-wgc`，循环次数设为 `0`，使用新证据目录。该模式不加载插件，也不启用音频。

## 自动兼容捕获

构建 `windows-tests` 后运行：

```powershell
python tools/validate-window-compatibility.py --output-dir validation/runs/window-compatibility --mode all --cycles 20
```

目录必须是新的。依次验证 Windows/libobs API 像素与 500 次资源循环、强制兼容模式、WGC 初始化失败后的自动切换，真实 WGC 模块下的自动模式回归、转交真实 WGC 的释放锁检查，以及模拟采集器的生命周期回归。自动切换测试在证据目录新建最小 OBS 运行库，`automatic` 模式的测试替身让窗口初始化失败；`lifecycle` 模式转交真实窗口捕获，并在释放入口通过 `gs_get_context()` 检查关闭调用者未持有图形上下文；同时检查初始化关闭光标、未调用运行期光标 setter。线程接口均按官方声明转交真实库。锁检查验证调用约束，不代表复现了某次真实死锁。替身位于 `build/windows/failure-stub/Release`，不安装、不放入通用 EXE 目录，也不修改输入 OBS 运行库。

`amwc-cursor-overlay-tests.exe <隔离 OBS 根目录>` 在 8×8 离屏目标验证彩色/单色反色光标、透明 Alpha、扩展/scRGB 白电平、负坐标、裁剪和过期抑制。它不移动鼠标、不创建 WGC 会话或编码器；运行前让该根目录的 `bin/64bit` 位于测试进程的 PATH。此测试验证绘图数学，不能替代真实鼠标与窗口遮挡验收。

系统捕获服务已经卡住时，可先单独运行不建立 WGC 会话的测试：

```powershell
python tools/validate-window-compatibility.py --output-dir validation/runs/capture-lifecycle --mode synthetic
python tools/validate-window-compatibility.py --output-dir validation/runs/compatibility-video --mode forced --cycles 20
```

`synthetic` 使用相同的产品来源、跟踪和释放代码，将视频适配器替换为测试实现，窗口在独立原生测试进程中创建。检查隐藏/恢复时会话复用、销毁重新计时、故障切换延后释放、销毁窗口后连续三次视频重置、85 个窗口的创建销毁、资源上限、来源停用与删除，以及关闭调用的线程和图形锁约束。替身在 `build/windows/lifecycle-stub/Release`，不调用 Windows 捕获服务，不安装到 OBS；此项通过不代表真实 WGC、长期稳定性或录制验收通过。`forced` 则使用正式插件和兼容路径检查真实像素。只有捕获服务恢复后，才有条件补做真实 WGC 的长时间回归。

原生视频宿主的 `--compatibility` 参数选择强制模式；`--expect-compatibility` 仅要求实际选择了兼容后端，并不修改产品设置。按每个窗口实际使用的后端确定像素期望：WGC 使用 DWM 边界，兼容路径使用客户区。真实模块也可能在运行中触发兼容切换，不能假定整组窗口始终采用相同方式。测试包含普通窗口、同名窗、工具窗、实际遮挡、跨显示器、鼠标与关闭失效，不能用返回成功代替图像检查。

API 测试创建自有窗口验证显示亲和性排除、透明及非矩形窗口报告、NULL/销毁 HWND 和旧画面清除；另一个测试进程遮挡目标时，检查没有复制其像素。CPU 纹理读回只存在于测试程序。

主界面验证使用 `tools/validate-video-ui.ps1 -CompatibilityCapture -CaptureCursor -Seconds 60`，运行前将当前构建 DLL 部署到工程内隔离运行库。实际应用与不同系统版本应分别实测，不能由开发 fixture 推导通过。

## 音频录制

fixture 连续循环播放测试波形：根进程 440Hz，后建子进程 880Hz，独立对照进程 1511Hz。每秒含 100ms 音调，其余静音，并按播放样本位置显示闪光。音频生成代码仅在开发 EXE 中。

完整与范围模式在同一个新目录顺序执行：

```powershell
$amwcAudioEvidence = Join-Path (Get-Location) ('validation/runs/audio-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
.\tools\validate-audio.ps1 -Mode full -EvidenceDirectory $amwcAudioEvidence
.\tools\validate-audio.ps1 -Mode scope -EvidenceDirectory $amwcAudioEvidence
$amwcLock = Get-Content dependency-lock.json -Raw | ConvertFrom-Json
python -m pip install --target .deps/tooling/audio-analysis ('av==' + $amwcLock.analysis.pyav) ('numpy==' + $amwcLock.analysis.numpy)
python tools/analyze-audio.py $amwcAudioEvidence
```

该流程生成 30 个六音轨 MKV，覆盖声音范围、音量、静音、音轨、监听路由、场景共享、切换、删除、同步偏移和短时漂移。使用唯一 fixture 标题区分原生音频匹配目标，不据此推导任意同名实例隔离。

复现停止录制超时等问题时，可显式增加 `-DumpOnFailure`。默认不采集转储；启用后，断言失败会在清理输出前保留现场最多 35 秒，由独立工具对本次测试进程采集两份线程转储，记录在证据目录。超出整项测试时限时也会先尝试采集。采集可能扰动后续计时；转储可能包含窗口标题及线程内存，仅在本地保存，不因此判定死锁或自动上传。

音量和同步对照在同一文件的音轨 6 录制独立的零偏移原生应用音频，以 reference-tracks.json 明确标记。分析比较同期信号，避免设备增益或 OBS 全局缓冲在不同录制间变化造成误判；仍保存原始幅度和相对闪光的偏移。六音轨路由及全轨数字静音检查会先关闭参考轨，保持原有断言。参考源只在测试宿主创建。历史录制没有参考轨时保留原比较方式，不能借新分析删除旧失败。

定向匹配测试单独使用新目录：

```powershell
$amwcMatchEvidence = Join-Path (Get-Location) ('validation/runs/matching-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
.\tools\validate-audio.ps1 -Mode matching -EvidenceDirectory $amwcMatchEvidence
python tools/analyze-audio.py $amwcMatchEvidence --matching
```

它生成七个文件，覆盖规则选择、光标开关后的幅度、标题变化、视频规则歧义时撤销音频、显式切换、混音器静音及失效选择。

同步电平对照（仅测试额外建立原生参考源，分别写入音轨 1 和 6，不进入同一音轨混合）：

```powershell
.\tools\validate-audio.ps1 -Mode levels -EvidenceDirectory validation/runs/audio-levels
python tools/analyze-audio.py validation/runs/audio-levels --levels
```

该对照用于区分重复混音与测试设备/播放链路随时间变化的增益，覆盖最小化、跨屏、重复场景引用、场景切换、半音量和静音。当前完整套件对标记了参考轨的录制采用同期幅度比较；没有参考轨的历史录制仍保留原来的跨文件检查及失败结果。

同步偏移对照：

```powershell
$amwcSyncStamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$amwcPluginSync = Join-Path (Get-Location) ('validation/runs/sync-' + $amwcSyncStamp)
$amwcNativeSync = Join-Path (Get-Location) ('validation/runs/native-sync-' + $amwcSyncStamp)
.\tools\validate-audio.ps1 -Mode sync -EvidenceDirectory $amwcPluginSync
python tools/analyze-audio.py $amwcPluginSync --sync
.\tools\validate-audio.ps1 -Mode native-sync -EvidenceDirectory $amwcNativeSync
python tools/analyze-audio.py $amwcNativeSync --sync
```

每种模式依次录制零偏移、播放中改为 +300ms、手动重新连接后的 +300ms，再连续改回 0、-100ms、+150ms；音轨 6 保留不改偏移的原生参考。原生对照将受控应用音频源直接加入 OBS 场景，插件仅提供闪光视频。插件现在自动合并偏移修改并重连，原生对照不启用这一处理；两组结果分别保存。分析器仍以非零退出码报告偏移未生效，不能将手动重新连接后的结果替代播放中修改检查。操作边界见 [兼容性说明](compatibility.md#已知限制)。

分析脚本读取实际采样和视频帧，输出 `analysis.json`。静音对照要求数字静音，非静音对照须识别目标频率。播放器电平和录制宿主退出成功不能替代文件分析。30fps、DWM 以及播放设备位置报告影响绝对音画偏移；`--partial` 只供中途查看。

单独复测一分钟漂移时，将插件和原生应用音频分别录在同一文件的音轨 1 和 6。

```powershell
$amwcDrift = Join-Path (Get-Location) ('validation/runs/drift-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
.\tools\validate-audio.ps1 -Mode drift -EvidenceDirectory $amwcDrift
python tools/analyze-audio.py $amwcDrift --drift
```

分析器按同一闪光的视频时间戳配对，记录每条音轨相对画面的变化，以及两条音轨之间的变化。至少需要 40 次共同闪光。绝对漂移沿用完整套件的小于 34 毫秒门槛。独立结果写入 `analysis-drift.json`，也可在已有完整录制目录中运行此分析。

## OBS 主界面

首次准备主界面测试时，在仓库根目录运行以下命令，将官方文件复制到可写的便携目录。该目录单独保存测试场景和日志。

```powershell
$official = .\tools\test-runtime.ps1
$version = (Get-Item (Join-Path $official 'bin/64bit/obs.dll')).VersionInfo.ProductVersion
$portable = New-Item -ItemType Directory -Force -Path "build/obs-ui/$version"
foreach ($name in 'bin','data','core') {
    Copy-Item -LiteralPath (Join-Path $official $name) -Destination $portable.FullName -Recurse -Force
}
```

在该副本中完成一次配置。

1. 将待测 DLL 及 data 内容按 README 的便携布局安装。
2. 以 `--portable` 启动，创建名为 `AMWC-Video` 的配置文件和场景集合，开启预览，使用 1920×1080、30fps、D3D11/SDR。
3. 禁用该集合中的桌面音频与麦克风，只保留一个场景和一个本插件来源。
4. 用 fixture 选择临时目标与显示器，开启自动重连，关闭应用音频，然后退出。详细诊断不持久化，测试启动后再从属性明确开启。
5. 确认 `config/obs-studio/basic/scenes/AMWC-Video.json` 已保存。

脚本会更新该副本中的目标及测试开关，不生成空白 OBS 配置，也不自动替换副本 DLL。启动后在两分钟内打开此来源属性，点击“开始详细诊断”，关闭属性页后观察测试；这是明确的本次采集操作，不通过保存旧配置自动打开诊断。复测前核对 DLL 与当前构建一致。

```powershell
$amwcUiStamp = Get-Date -Format 'yyyyMMdd-HHmmss'
.\tools\validate-video-ui.ps1 -Seconds 300 -EvidenceDirectory (Join-Path (Get-Location) ('validation/runs/ui-video-' + $amwcUiStamp))
.\tools\validate-video-ui.ps1 -Seconds 120 -EnableAudio -CaptureCursor -MatchMainWindow -EvidenceDirectory (Join-Path (Get-Location) ('validation/runs/ui-audio-' + $amwcUiStamp))
```

检查主窗口可见、首次图像、定时响应、渲染计数推进、资源样本和正常退出。隔离启动使用 OBS 官方 `--unfiltered_log`，避免宿主合并相似诊断行后误判计数停滞；用户普通日志中较早的最后一条计数本身不能证明停帧。音频模式同时运行窗口创建、隐藏、缩放及销毁，并用只读 UI Automation 检查混音器来源名、静音按钮与音量滑块。此测试不录制，也不等于逐项点击属性页。显式 `--audio-test` 可与 fixture 的自动窗口压力组合；`--no-audio` 始终优先。若界面失去响应、连续两个观察区间没有渲染进度，或退出超过 15 秒，脚本在结束测试前保存两份本地线程转储。渲染计数不能证明 WGC 纹理内容仍在变化。

## 卡顿与诊断回归

下面的测试完全在隔离测试进程内编码，不连接 RTMP 或远端服务器：

```powershell
python tools/validate-video-performance.py --mode native-wgc --stall target --seconds 45 --host-name obs64.exe --output-dir validation/runs/native-target-stall
python tools/validate-video-performance.py --mode auto --stall target --seconds 45 --host-name obs64.exe --output-dir validation/runs/plugin-target-stall
python tools/validate-video-performance.py --mode auto --stall target --diagnostics --diagnostic-interval 1 --seconds 45 --host-name obs64.exe --output-dir validation/runs/plugin-detailed-stall
python tools/validate-video-performance.py --mode auto --stall graphics --diagnostics --seconds 30 --host-name obs64.exe --output-dir validation/runs/graphics-stall-control
python tools/validate-video-performance.py --stall diagnostic-log --diagnostics --diagnostic-interval 1 --seconds 30 --host-name obs64.exe --output-dir validation/runs/slow-diagnostic-log
```

`target` 通过 fixture 自有测试消息让其 UI 线程等待八秒，事件确认开始/结束；`graphics` 是负对照，仅让隔离 OBS 测试宿主图形线程等待 1.5 秒，用于观察编码补帧和恢复峰值，不能用于普通 OBS。`--diagnostics` 经公共属性按钮接口明确开始本次诊断，CSV 在该测试目录的 `module-config` 下；默认不打开。`diagnostic-log` 仅在测试宿主中让一条详细日志处理等待 1.5 秒，要求其不在图形线程执行且视频帧持续增加。原生参考只捕获主窗口，插件捕获多个合格窗口，不把两者 CPU/GPU 耗时直接当作等量负载比较。

窗口信息延迟回归可单独运行：`python tools/validate-window-compatibility.py --runtime <隔离 OBS 根目录> --mode geometry-delay --output-dir <新记录目录>`。测试专用 DLL 使用真实 Tracker/OBS 场景和模拟 WGC，在 DWM 查询处暂停 3.2 秒；检查已有图像不中断、会话不释放或重建、暂停中的隐藏/恢复仍有效，以及静止窗口不会持续高频查询 DWM。还运行窗口事件压力、无关进程事件、静止可见窗口和身份撤销测试。需要排查断言失败时，可加 `--failure-dumps`，仅在测试进程失败现场调用独立工具保存两份本地转储，不采样用户正在运行的 OBS；转储不自动进入发布包。注入代码仅编入测试 DLL，产品没有暂停开关；这个入口不启动真实采集、音频或编码器，不能替代真实视频验收。

确定性生命周期测试还让采集尺寸冻结 5.5 秒、同时改变真实窗口尺寸，持续检查整个切换过程的场景项可见性与非零尺寸，要求保留 WGC 会话、及时暂用兼容图像，并在匹配恢复后返回 WGC。故障注入前须确认使用 WGC，并核对发生故障的那一个会话被释放；日志分别记录创建、关闭与故障观察计数。测试窗口创建超时会记录 Windows 错误码、耗时及测试进程存活状态，原有超时上限不变。属性测试覆盖默认关闭、开始/停止，以及采集中保存设置后新实例仍默认关闭、采样偏好保留；纯规则测试覆盖手动会话持续超过一天、1 秒采样、自动到期、重复开始不续期、停止后不再计数及旧会话耗时隔离。开始/停止属性测试等待超过一个采样间隔，确认停止后文件不再增长。结合实际 WGC 移动/缩放/删除回归验证，合成后端测试不代替图像验证。

## 其他回归入口

其他原生工具位于 `build/windows/Release`：

| 程序及主要参数 | 用途 |
|---|---|
| `amwc-window-fixture --no-audio` | 交互式同名窗口、工具窗、对话框和弹窗 |
| `amwc-matching-integration <PID> <另一PID>` | 视频匹配和目标寿命验证 |
| `amwc-backend-lifecycle <OBS根目录> <PID> 500` | 独立后端会话资源测试 |
| `amwc-compatibility-probe <OBS根目录> <DLL> ready` | 注册、删除、当前配置 JSON 往返与标准混音器控制恢复 |
| 同上 `missing` / `missing-export` | 专用隔离副本的缺失组件/接口检查 |
| `amwc-obs-mixer-ui <OBS PID> <来源名称>` | 只读混音器控件检查 |

涉及 OBS 的宿主运行时将其 `bin/64bit` 加入当前进程 PATH。负对照的预期失败与产品通过数分别记录。

## 仓库与记录规则

`tests/` 保留可重复运行的单元、集成与资源回归，`tools/` 保留这些回归的编排、分析与构建工具。自动兼容切换所用的故障替身是集成测试的固定输入，需要随测试源码维护；它不是产品依赖，也不安装到用户 OBS。

一次性 API 实验、专用诊断程序、临时补丁及其说明统一放在 Git 忽略的 `local/`，不接入共享 CMake 或打包目标。逐次测试报告放在 `validation/reports/`，日志、截图、录制和资源采样放在 `validation/runs/`；旧记录可保存在 `validation/history/`。这些目录均不提交 Git，维护文档也不链接某台机器才存在的报告。

编译、静态、加载、视频、录制分别给出结果，标明受测 DLL、环境和原始文件。保留失败证据及后续复测依据。一键交付如何附加这些材料，见 [构建文档](building.md#构建身份与证据)。

## 长时间运行、卡死与编码负载

实际复现使用 [独立系统诊断与 OBS 诊断](diagnostics.md)，全系统采集不进入插件。

使用默认 QSV 测试配置的隔离测量（可用 `--config` 更换配置）：

```powershell
python tools/validate-video-performance.py --output-dir validation/runs/performance-auto --seconds 300 --mode auto --host-name obs64.exe
python tools/validate-video-performance.py --output-dir validation/runs/performance-compatibility --seconds 300 --mode compatibility --host-name obs64.exe
python tools/validate-video-performance.py --output-dir validation/runs/performance-native --seconds 300 --mode native-wgc --host-name obs64.exe
```

逐次运行性能测试。`--host-name obs64.exe` 为隔离宿主选择与 OBS 相同的进程名，显式选择 `--host-name amwc-video-performance.exe` 可作进程名对照。比较两种进程名时，保持编码器、窗口和显示器设置一致。QSV 硬件探测程序随宿主复制到本次验收目录。

默认测试 120 秒，可指定 10–14400 秒；fixture 在采样结束后退出。`--plugin` 可选择保留的旧 DLL 做前后对照。默认值来自 `tests/performance-defaults.json`，包括画布、输出、帧率和编码器；均可修改。`--fps 30` 可快速做帧率对照。自有 fixture 不断创建、关闭、移动和缩放窗口。插件测试采集合格的多个窗口，原生参考只采集一个主窗口，不能把二者直接当作相同负载的速度排名。

通过 `--fixture-profile static-single` 可让插件和原生参考都只面对一个固定窗口：宿主在开始前关闭自己测试程序的辅助窗口，启动时记录并每秒核对窗口数为 1。`static-multi` 保留初始多窗口但不再移动、缩放、创建或删除；默认 `stress` 持续执行这些变化。三个配置用来区分固定窗口的持续开销和窗口变化的额外开销；即使窗口数相同，插件仍有自身的场景合成和跟踪路径，不能把结果解释成完全相同的渲染实现。摘要保存所选配置、测试宿主和产品 DLL 校验值。对照须使用相同视频/编码参数，逐次运行。

`amwc-video-performance` 通过公共 `obs_output_info` 注册仅供测试的编码包计数输出，编码工作全部由所选 OBS 编码器完成；不初始化音频、不录制文件、不推流、不修改用户配置。CSV 每秒记录 UTC 毫秒、系统运行毫秒及编码包数量、数据速率、最长包间隔、OBS 平均帧耗时、渲染延迟帧、视频编码跳帧、句柄、私有内存和场景变更信号。编码数据速率不是网卡或 RTMP 发送码率。成功退出只表示采样完整且每秒收到编码包，不表示零延迟或任意时长稳定；必须阅读统计数据，并结合真实应用和同一系统负载对照。

隔离性能测试可额外指定 `--dump-on-stall`。只有明确启用后，编排工具才监视自己启动的测试宿主：测试断言失败、某秒无编码包，已开始的采样超过三秒未更新，或宿主超过总运行时限时，调用独立 `amwc-hang-dump` 保存两份转储。宿主断言失败后最多保留现场 20 秒，然后继续清理；失败判定不变。转储写入本次证据目录，不上传，也不搜索用户正在运行的 OBS。`summary.json` 记录触发原因和采集结果；采集可能暂停线程，触发后的耗时不能用作性能基准。此选项不进入产品插件，日常测试默认关闭。

真实场景复现时：

1. 在本来源属性点击“开始详细诊断”。采样间隔可选 1–60 秒（默认五秒），默认持续到手动停止，也可设置自动停止分钟数；复现后随时点击停止。路径见属性和 OBS 日志，同名前缀的四个分卷共保留最多 4 MiB，长期采集覆盖最早样本。每次停止会等待正在执行的写入完成。日常不记录性能计数。CSV 包含窗口/渲染计数、调用次数/总耗时/最大耗时、OBS 渲染延迟和编码跳帧、进程句柄数，以及最多四个输出的字节/丢帧/拥塞/重连计数。这些 OBS 计数并非单个插件的独占指标；不同输出通过类型及本次行内序号描述，顺序可能随输出生命周期变化，不把序号当持久身份。
2. 记下异常的本地时间及类型：仅目标图像不动、整个 OBS 不响应，或编码/发送停顿。保存覆盖该时段的 OBS 日志及“统计”窗口数据。
3. 画面刚冻结时，先按下文保存线程转储，再尝试退出；无需等待界面也失去响应。如果退出随后卡住，再保存一组。日志中的最后一行不一定是阻塞点，退出阶段的栈也不一定反映最初的冻结原因。
4. 若推流地址是本机中转，保留同一时段的中转程序日志。编码延迟、渲染延迟和连接重置分别分析。短时恢复后的码率峰值可能是积压数据排出，不能单凭峰值认定编码器被插件改了码率。

对齐 OBS 渲染、编码和断开的时间，以及中转程序的发送失败、停止或重连时间。保留时间、错误类别、计数和相应 IPC 记录。共享摘录前移除推流地址与密钥。

详细模式下，CSV 和 `[amwc-timing]` 汇总 WGC tick/关闭、兼容捕获、父来源布局和绘制的耗时，并细分创建、光标 setter、WGC 绘制、几何查询、图形锁等待、音频调度和场景更新，包含等待图形锁及系统调用的时间。每次记录是图形线程最近发布的一组统计；`render_sample_ms` 相同的多行是重复引用，不能重复累加耗时。后台 `sample_ms` 持续推进而图形快照时间不变，是需要进一步检查的信号。永久阻塞的调用没有返回耗时，仍需要单独手动转储。嵌套计时不能相加；WGC 内部帧到达/帧池重建需用转储核对。当前 WGC 接口只公开会话状态和图像尺寸，不提供逐帧时间戳；“有图像”不能证明画面仍在更新，也不能用静态图像没有变化来认定捕获失败。生产代码不读回像素来猜测活性。

### 冻结现场取证

先编译 `amwc-hang-dump` 开发目标，或执行一次正常工程构建。在画面不再更新时保持 OBS 运行，在仓库根目录执行：

```powershell
.\tools\collect-obs-hang.cmd
# 多个 OBS 同时运行时，明确指定异常进程，替换下面的 PID：
.\tools\collect-obs-hang.cmd -ProcessId 12345
```

使用 `.cmd` 入口可以避免 Windows PowerShell 默认 `Restricted` 策略直接拦截 `.ps1`。入口仅为这次子进程设置 `-ExecutionPolicy Bypass`，不修改 CurrentUser / LocalMachine 策略，也不能覆盖组织组策略。

输出位于新建的 `validation/runs/hang-dump-时间-PID` 目录。两份 `.dmp` 相隔至少两秒，`capture.txt` 记录时间、进程创建时间、线程栈/上下文及模块数量，`dump-hashes.json` 保存文件校验值。脚本不上传、重启或结束 OBS，不自动提权，不读取或复制推流配置。采样可能使 OBS 短暂停顿，应在故障出现后使用；不要把采样期间的延迟当作原始故障。

独立开发工具使用 Windows SDK 的 `MiniDumpWriteDump` / `MiniDumpReadDumpStream` 和系统 DbgHelp，既不链接进插件，也不作为运行依赖安装。按[微软建议](https://learn.microsoft.com/en-us/windows/win32/api/minidumpapiset/nf-minidumpapiset-minidumpwritedump)在目标进程之外执行，并以同一进程句柄完成两次采样，避免采样间 PID 复用。保留栈、CPU 上下文、模块、句柄和间接引用内存，不请求完整进程内存；转储仍可能包含私人数据，应留在本机或受控传递。

结构检查通过只表示取得了可用于分析的数据，不等于发现死锁。分析时对比两份转储中 OBS 图形线程、主界面、采集和音频线程的位置、等待对象以及锁的持有者，结合确切 DLL/PDB 和日志判断；单次 `WaitForSingleObject` 栈本身不证明异常。如果没有开发工具，可在任务管理器“详细信息”中右键异常的 `obs64.exe` 创建内存转储，仍须在结束进程前完成。

OBS 主界面仍能响应，并不保证公共图形线程仍在推进；分别记录界面状态、其他持续变化来源和当前来源的表现。停止直播后的行为未观察到时保留为未知，不由退出卡死反推冻结起点。

若转储显示 WGC `Direct3D11CaptureFramePool::Close()` 或 `GraphicsCaptureSession::Close()` 在等待 COM/RPC，还应在现场未恢复时保存 Windows 捕获服务的转储。在任务管理器“服务”页找到 `CaptureService_…`，转到其详细信息后，对对应进程创建转储；核对实际服务 PID，不沿用旧记录。此步骤沿用[微软维护者提供的诊断方法](https://github.com/microsoft/Windows.UI.Composition-Win32-Samples/issues/138)，不需要停止或重启服务。服务可能被其他捕获程序共享，转储同样只应保存在本地。跨进程等待可用 Windows SDK 的 WCT 配合确认；没有报告等待闭环不等于排除了所有锁与回调互等。

帧计数也需与实际持续时间交叉检查。在已审核的 OBS 版本中，`libobs/obs-video.c` 的 `video_sleep` 在图形循环末尾累计 `total_frames` 和 `lagged_frames`；某次循环一直没有返回时，这段等待尚未加入统计。因此，停止日志显示很低的渲染/编码延迟比例，仍可能发生末尾数分钟停顿。可用“区间秒数 − attempted 帧数 / 帧率”发现这种不一致，但启动边界、时钟变化、睡眠和重新启动输出等因素都需核对；该差值不是精确故障时间，更不能单独定位具体 API。
## 并发回归

`amwc-audio-concurrency` 使用真实 libobs 和合成内置来源，分别阻塞内置来源构造、属性枚举、同步停用通知及父来源音频回调；验证创建请求不阻塞图形线程、等待期间视频帧推进、取消及析构不会接入迟到结果，在停用通知被阻塞时，先等两次采集完成排空可能已进入的回调，再确认原生来源继续产生五个包而父来源没有新增包；再验证图形线程解绑不等待、旧回调退出前不接入新域、反复连接 50 次及析构时仍在回调中的资源所有权。另检查同步偏移的连续编辑合并、同值写入、旧回调阻塞、停用时修改、延迟提交、其他监听者取消修改和通知期间析构。数据不送到扬声器，不代替真实 WASAPI 录制测试。

```powershell
$amwcRuntime = .\tools\test-runtime.ps1
$amwcBin = Join-Path $amwcRuntime 'bin/64bit'
$env:PATH = $amwcBin + ';' + $env:PATH
.\build\windows\Release\amwc-audio-concurrency.exe $amwcBin
.\build\windows\Release\amwc-tracker-lifecycle.exe storm
python tools/validate-video-performance.py --mode auto --stall output-query --diagnostics --diagnostic-interval 1 --seconds 30 --output-dir validation/runs/output-query
```

`storm` 仅向测试进程的窗口发送高频事件，检查三秒内快照持续更新和停止延迟。`output-query` 让测试输出的统计回调等待另一线程枚举输出；若诊断仍持有全局输出列表锁，会超时失败。测试仍使用本地编码计数输出，不建立网络连接。操作前后应配合运行实际音频录制、静音/六音轨分析、视频生命周期和窗口匹配回归。

来源与子来源的释放顺序见[状态与生命周期](development.md#状态与生命周期)，系统调用的限制见[兼容性说明](compatibility.md#已知限制)。

## HDR、格式与资源验证

编译 `amwc-video-formats` 后，在 PATH 包含隔离 OBS 的 `bin/64bit` 时运行：

```powershell
$amwcRuntime = .\tools\test-runtime.ps1
.\build\windows\Release\amwc-video-formats.exe $amwcRuntime .\build\windows\Release\app-multiwindow-capture.dll .\validation\runs\formats
```

测试会启动自己的静音窗口进程，依次执行 7 种输出格式 × 3 种采集配置（WGC 自动、GDI 兼容、WGC 强制 SDR）。使用真实采集图像并叠加已知 HDR/Alpha 图案，与原生私有场景逐通道比较；检查高光 >1、半透明边缘、40 次同帧绘制只复用已完成合成、8/16 位纹理分配及停用后的释放。CSV 记录显示器是否开启 HDR；`.raw` 文件是 libobs 实际转换后的单帧，布局为 640×360、格式见文件名，不能当作已验证的 HDR 视频录制或网络推流。只有显示器 HDR 状态为 1 且实际捕获色彩为 HDR，才可将真实 HDR 采集记为通过。

### 自定义隔离测试参数

复制 `tests/performance-defaults.json`，修改 `video` 的分辨率、分数帧率、输出格式、色彩空间/范围、缩放和 GPU 转换，以及 `encoder.module`、`encoder.id`、`encoder.settings`。`settings` 原样交给 OBS，可以包含该编码器支持的全部高级键，不由测试程序筛选或覆写。无效设置可能被编码器拒绝或规范化，应核对 `effective-config.json` 及 OBS 编码器日志。

```powershell
python tools/validate-video-performance.py --config local/my-performance.json --seconds 120 --output-dir validation/runs/custom-performance
```

可选 `--fps` 优先于 JSON；分数帧率使用 JSON 的 `fps_num/fps_den`。这只是隔离测试：产品插件不创建编码器或网络输出，所有真实推流详细选项均由 OBS 设置页和对应输出服务控制。测试数据吞吐不是网络码率。

测试宿主默认命名为 obs64.exe，以匹配实际 OBS 进程对应的驱动行为；副本仍只在本次证据目录运行。使用 --host-name amwc-video-performance.exe 可保留不同进程名对照。曾观察到相同 QSV 宿主二进制在不同名称下出现首包失败差异，不能将这一对照失败归为插件独有故障。

## 无关事件与资源处理回归

`--mode geometry-delay`、`recovery-burst`、`layout-idle` 和 `render-handoff` 各自只执行指定场景。`validate-window-compatibility.py --mode synthetic` 运行完整的采集生命周期和窗口跟踪回归，包括`amwc-tracker-lifecycle storm` 和 `unrelated-storm`。后两项只启动自有窗口进程，不录音、不联网：目标进程持续产生位置事件时，3 秒内应持续发布且不超过 70 次；无关进程持续产生事件、目标保持静止时，只允许定时核对（3 秒内 2–6 次）。两种情况都检查停止耗时和旧快照不被改写。此测试适用于已登录的 Windows 桌面。

生命周期测试还阻塞测试宿主的 OBS 销毁队列，连续创建/关闭三批窗口，要求真实采集峰值不超过 64、现有主窗口保持可用、队列排空后自动补建及回收。另检查临时 GDI 缓存稳定恢复后释放。测试检查显示器/视频范围编辑不增加未变化 HWND 的采集次数、完全位于最终输出外的窗口不创建采集且移回后恢复，以及原生属性分组中的刷新/诊断回调、短状态标签和可换行正文。属性契约检查不等同于 OBS Qt 窗口的视觉验收。真实 WGC/GDI 的移动、缩放、层级、跨屏和光标像素仍由视频测试验收；使用者现场整机卡顿须结合同时段诊断分析。
