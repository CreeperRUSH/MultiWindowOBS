# 卡顿诊断

插件内的诊断只覆盖 OBS。全系统诊断由独立工具运行，两者都默认关闭、需要手动开始，不是插件的运行依赖。

## 复现时使用

以下命令从仓库根目录运行。命令中的 `本次目录` 替换为工具显示的会话目录。

1. 在 OBS 的“应用多窗口捕获”属性中点击“开始详细诊断”，自动停止设为 0。优先用五秒间隔；定位短时问题时可以临时用一秒。文件路径显示在属性中。
2. 解压独立诊断包，双击 `diagnose-stutter.cmd`。源码仓库中使用 `tools/diagnose-stutter.cmd`。默认每五秒采集系统计数器，持续到手动停止；证据目录会显示在窗口内。
3. 出现卡顿时，在诊断窗口按 **M** 标记时间。视频冻结时按 **D** 保存 OBS 的两份线程转储，尽量在关闭 OBS 前采集。转储会短暂停顿被检查进程，工具会标记这个观察干扰时段。
4. 复现结束后按 **S** 停止独立工具并保存，再在 OBS 来源属性中点击“停止详细诊断”。保留两边的文件。对齐时区分计数器的提供程序时间、实际返回时间及 ETL 内部事件时间，不能只看文件保存时间。

多个 OBS 同时运行时，从终端启动并指定 `-ProcessId 12345`。工具不会选择第一个进程冒充目标。若要限时采集可加 `-Seconds 120`；默认 0 表示手动停止。可用 `-OutputDirectory` 指定一个尚不存在的新目录。已有证据不会被覆盖。

独立工具附加到已运行的 OBS，按当前权限采样。独立工具可与现有插件版本一起使用；实际可取得哪些插件字段取决于已加载的 DLL。

## 深度系统跟踪

CPU/GPU 计数器是区间平均，不能确定某个线程为什么等待，也不能排除短时 DPC/ISR 卡顿。需要这些信息时，在**管理员终端**中运行独立工具，按 **T** 开启 Windows 自带 WPR 的 `GeneralProfile.Light` 跟踪，先查看调度、就绪等待和各处理器负载。再次按 T 可停止并保存一段，或按 S 保存后结束工具。只有明确选择 T 或启动参数 `-WithTrace` 才会运行 WPR。

需要图形调用栈时，用 `-TraceDetail Gpu` 启动工具，再按 T；也可与 `-WithTrace` 一起使用。该模式才启用 `GeneralProfile + GPU`。完整 GPU 跟踪会对大量图形事件采集调用栈，可能显著增加 CPU、内存及保存耗时，不适合持续开启。轻量模式不提供同等完整的调用栈。模式和具体配置名称保存在 `session.json`。

排查部分核心负载消失或长时间就绪等待时，用 `-TraceDetail Power`。它使用随工具提供的 `scheduling-power.wprp`，记录线程调度、DPC/ISR、核心空闲、核心停驻选择、温控限制和电源策略变化，并自动增加核心停驻、性能限制及 Hyper-V 计数器。可用计数器只在启动时发现一次；不支持的项目保存在 `counters/session.json`，不会冒充零值。该模式不采集调用栈或 GPU 事件，配置的循环缓冲区为 256 MiB 系统事件加 32 MiB 电源事件，实际总内存还包含 Windows 跟踪开销。它不测量硬件温度或封装功耗，需要另用 HWiNFO 等传感器工具。

Power 预设不记录每一次逐核频率切换、系统计时器分辨率变化或设备 RuntimeFx 活动，避免这些高频事件覆盖停驻和温控证据。频率趋势使用性能计数器与 HWiNFO；不能据此声称取得了完整的逐次频率转换记录。处理器电源运行掩码为 `0x2fe`，系统电源为 `0xca3`，预设更改后，应通过短记录验证停驻、温控和电源设置事件的覆盖范围。

已经确认停驻、需要追查提示来源时，选择 `-TraceDetail PowerStacks`。它在同一份 Power 基础配置的会话副本中，只为 `Microsoft-Windows-Kernel-Processor-Power` 的事件 132（ParkNodeParkHintChange）设置 `Stack="true"` 和包含式 `StackFilters`；调度、电源关键词及缓冲区保持一致，不为全部 CPU 调度事件采集栈。普通 Power 模式不附带这个过滤器。过滤方式依据 [微软 StackFilters 文档](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/stackfilters)，配置被 WPR 接受仍不等于实际取得调用栈。

PowerStacks 会把实际使用的预设复制到 Evidence 目录，`session.json` 记录请求的提供程序和事件 ID，`parking-hint-schema.json` 保存本机公开事件清单中的对应版本及字段。该模式不变更停驻策略、不主动制造高负载。操作系统或提供程序可能无法附带可用栈；若栈止于异步系统工作线程，也不能据此认定最早的请求者。

若 GPU 性能提供程序返回很慢，可加 `-SkipGpuCounters`，保留 CPU、内存、磁盘、网络和进程采样，停止查询 GPU 通配计数器；缺失的 GPU 计数器不代表零负载。优先用五秒间隔复现，再按需要选择更详细的采样。

WPR 使用内存循环模式，不持续增长磁盘文件；保留的时间跨度取决于事件量。建议在预计复现前开始，出现问题后尽快停止。停止时会生成 ETL，体积可能明显大于计数器日志。`trace-stop-requested` 记录发出停止请求的时刻，`trace-saved` 记录合并压缩完成的时刻，两者之间不等于仍在采集。ETL 实际事件范围仍以文件内部元数据和事件为准。跟踪会有测量开销，不能把开启前后的单轮结果当作严格性能排名。

加上 `-SaveTraceOnMark` 后，按 M 会先标记，再立即停止并保存当前 WPR 段，计数器和 HWiNFO 仍可继续记录。恢复后应尽快按 M；无需等所有工具一起停止。需要下一段跟踪时再按 T。保存 ETL 的合并/压缩也有开销，应将 `trace-stop-requested` 之后的时间与原始故障区分。默认不加该参数时，M 仍只作标记。

每次使用唯一的 WPR 实例名，只停止本次实例，不取消其他诊断会话。按 S 结束时先请求停止采样并保存 ETL，再等待计数器返回，避免阻塞的计数器额外覆盖故障环形记录。请用 S 正常结束，不要直接关闭窗口。若控制台被强制关闭，证据目录中的 `trace-recovery.txt` 给出仅保存该实例的恢复命令；计数器子目录中新建空文件 `STOP` 可结束剩余采样。没有管理员权限时，工具明确记录 WPR 未启动，普通采样继续。

ETL 可用 Microsoft Windows Performance Analyzer 查看 CPU Usage (Precise/Sampled)、DPC/ISR 和 GPU 队列，并用 markers.jsonl 的 UTC 时间对齐插件 CSV。分析工具需另装 Windows Performance Toolkit；采集端只调用系统自带的 WPR。转储和 ETL 可能含进程内存、路径等信息，保存在本地，不自动上传。

## 两边各记录什么

| 位置 | 内容 |
|---|---|
| 插件 CSV | OBS 基础/输出分辨率、fps_num/fps_den、图形线程 ID；窗口发现/绘制/就绪数；捕获创建、关闭、光标、绘制、几何、场景更新、图形锁等待及音频接入耗时；正在执行的调用；OBS 渲染延迟、编码跳帧、输出字节/丢帧/拥塞/重连 |
| 独立工具 | CPU 各核使用率、DPC/ISR 占用、处理器性能计数、内存/分页、磁盘延迟/队列、网卡与 TCP 重传、GPU 各引擎/PID、进程资源快照、手动时间标记；明确选择后才有转储和 WPR |

插件 CSV 中 `render_sample_ms` 不前进而 `sample_ms` 前进，表示图形线程的快照没有更新；结合 `*_inflight_ms`、`graphics_tid` 和转储查阻塞位置。计时区间可嵌套，不能相加；`obs_frame_ms` 是 OBS 平均值，不是最慢一帧。第一份有效图形快照前配置字段为 0，不能当作实际帧率。

GPU 各引擎不能简单相加成“GPU 总使用率”。某些驱动/调度模式对视频编码引擎的暴露不完整；计数器低占用不等于驱动无等待。无效计数器保留状态，不当作零。延迟返回后出现的超出合理范围的 GPU 百分比，不能当作真实饱和度。线程等待与驱动归属需要 ETL/转储。

启用 Hyper-V/WSL 时，普通宿主 CPU 和 Idle 统计不能完整表示物理处理器负载。遇到部分核心显示空闲、线程却长时间就绪的情况，还需对照 Hyper-V Hypervisor Logical Processor 与 Root Virtual Processor 的运行时间。默认采样不包含这组计数器；Power 和 PowerStacks 模式会启用它们，单独运行采样器时使用 `-SchedulingCounters`。不能仅凭宿主 Idle 判定核心停放或温度降频。参见 [微软 CPU 统计说明](https://learn.microsoft.com/en-us/windows-server/administration/performance-tuning/role/hyper-v-server/configuration)。

计数器记录中的 `utc` 是性能提供程序的样本时间，`receivedUtc` 与单调时钟 `elapsed` 是工具实际收到样本的时刻，`deliveryDelayMs` 是两者的间隔，包含提供程序处理和线程调度延迟。进程资源快照另有 `processSnapshotStartedUtc`、`processSnapshotCompletedUtc` 和 `processSnapshotCompletedElapsed`，计算 CPU 增量时使用该区间，不将其回填到较早的 `utc`。`timing.flags` 另外标记晚到、提供者时间空档、接收时间空档、时间倒退和墙钟跳变。晚到超过所选采样周期的行不能用于瞬时先后排序；计数器状态有效不代表采集及时，未标记的行也不是全部传感器的原子快照。

计数器日志最多四卷，每卷 4 MiB，长期运行会覆盖最早数据；插件 CSV 另有四卷、每卷 1 MiB 的上限。全系统工具只在显式运行时采样，不能放进插件的日常后台任务。常驻进程不存在；若 Windows 性能提供程序本身不返回，STOP 等待其返回，不强杀系统组件。

## 平台策略与其他可能原因

已经观察到能力清零、需要补充 IPF/DTT 决策线索时，在独立工具上增加 `-PlatformPolicy`。未指定 `-TraceDetail` 时采用 Power；显式指定时只接受 Power 或 PowerStacks。普通采集不查询这些平台接口或启用 Intel 事件。

该开关探测并保存本机公开事件清单，再按清单创建会话预设：IpfCore、IpfUmdf、IpfSvc 使用 Default 类别，EsifUmdf2 使用 Default、DPTF、ThermalAPI、Power、Arbitration（掩码 `0x4880003`）。可用提供程序由实际安装的驱动注册。没有匹配提供程序时明确报告缺失，继续保留 Windows 电源证据。

Intel 事件使用单独的 16 MiB 内存循环缓冲，避免覆盖 Power 原有的调度/电源缓冲；不启用全部模块、逐次寄存器读写或额外调用栈。事件量仍决定实际保留时长。提供程序存在、WPR 启动成功均不能证明驱动输出了策略输入和原因，必须检查短记录。

平台模式还在主控制进程中每秒记录一次供电状态与心跳，独立于 Get-Counter 子进程，保留 API 读取起止和单调时钟间隔。Get-Counter 阻塞时，能对照心跳判断是否只有采样器延迟；整个系统停顿时两者仍可能同时延迟。心跳不代表 CPU 每核硬件状态。WPR 保存或手动转储也会暂停控制循环，要用 `markers.jsonl` 排除这些测量操作造成的空档。供电读取使用 [Windows SDK GetSystemPowerStatus](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-getsystempowerstatus)，不访问私有驱动接口。

| 怀疑方向 | 可以取得的记录 | 仍缺少或不能据此证明的内容 |
|---|---|---|
| IPF/DTT 自动策略或传感器异常 | 新增 Intel 定向 ETW 文本；现有 Windows 限制请求、目标设备及能力变化；开始时保存 PCI/ACPI 路径对应关系 | 发行版驱动可能不输出传感器、策略原因或仲裁值；无事件不能认定正常 |
| 核心过热、整机/外壳热约束 | HWiNFO 的 DTS/热标志；开始与结束尝试读取 ACPI 热区及阈值；现有温控事件 | ACPI 不一定暴露核心、VR 或外壳传感器；无权限明确记为 unavailable；实际 TCC Offset/Tau 无标准 SDK 读取路径 |
| EDP、供电/电流约束 | HWiNFO 已暴露的 EDP/Other、功耗与 PL1/PL2；可能的厂商限制文本 | 不拆解合并标志；ICCmax、PL4、CEP、VR 电压/电流、Psys 原始值仍需厂商支持的遥测 |
| 插电状态、省电模式变化 | 独立心跳的 AC/DC、电池电量及省电标志；实际 Windows 叠加模式前后快照；现有电源事件 | AC=1 不证明适配器额定功率、USB-C PD 协议或供电轨没有瞬态波动 |
| 固件限频、硬件错误 | 同期 Kernel-Processor-Power、WHEA 和 Kernel-Power 系统事件 | 没有 WHEA 不排除正常限流、固件策略或未上报的故障 |
| PCIe/磁盘超时、显示驱动复位 | 同期 stornvme、storahci、disk、Display、UMDF 事件；已有磁盘延迟/队列采样 | 未发生复位的 GPU 等待需另选 GPU 跟踪；端口冷却请求不代表 SSD 自身过热 |
| 内存压力、换页与磁盘拥塞 | 已有可用内存、提交量、换页读入、磁盘延迟/队列及进程内存快照 | 秒级汇总不能锁定单次缺页的归属；仅有内存压力也不能直接解释 HGS 能力清零 |
| 本机转推/网络背压 | 已有网卡错误、TCP 重传和流量采样；同期 OBS 与中转程序日志 | 汇总计数不能确定哪条连接；没有重传也不能排除对端暂停读取。工具不主动推流 |
| OBS 插件锁等待、GPU/捕获阻塞 | 插件已有详细诊断与快照年龄；系统调度区分 Ready/Wait；必要时另选 GPU 跟踪或手动转储 | 转储会短暂停顿被测进程，应单独标记；插件日志停更不能单独证明插件造成了整机卡顿 |
| 线程饥饿、DPC/ISR、Hyper-V 争用 | 现有 Power 调度、DPC/ISR 与 Hyper-V 计数器 | 聚合占用不能替代线程 Ready/Wait 分析；不把缺失的性能值当零 |
| 测量软件自身延迟 | 版本 3 时间质量标记、独立心跳、线程调度、插件渲染快照年龄 | HWiNFO CSV 没有逐字段读取时间；不得填补缺测期或给缓存值虚构时间 |

`platform-start.json` / `platform-end.json` 保存只读平台、驱动和热区快照及每项读取结果。停止后保存 `platform-event-logs.json`：只读取本来存在的系统/应用事件通道，不启用诊断通道；各提供程序最多 256 条，并标记截断。心跳最多四卷、每卷 512 KiB。工具不安装驱动，不写 MSR、EC、SMBus，不修改功率/温度限制，不关闭保护或重启 IPF/DTT。

首次使用先在**管理员 PowerShell**执行 30 秒短验证，保持现有应用和电源模式，无需主动制造高负载：

```powershell
.\tools\diagnose-stutter.cmd -WithTrace -PlatformPolicy -SkipGpuCounters -Interval 2 -Seconds 30 -SaveTraceOnMark
```

看到 `trace-started` 后等待 `trace-saved`、`Saved:`。按 S 可提前停止；按 M 保存当前 ETL，计数器仍继续。非管理员运行会明确记录 WPR 未启动，不能将这种运行当作策略采集验收。30 秒从入口启动跟踪、进入控制循环后计时，不包含初始平台查询时间；性能计数器子进程还可能有启动延迟，必须检查实际样本数量。

用 PowerShell 7 和已恢复的可选 TraceProcessor SDK 检查本次 ETL：

```powershell
./tools/inspect-platform-trace.ps1 -Trace '.\diagnostics\本次目录\system-0.etl'
```

分析器使用同目录 `platform-providers.json` 中保存的事件格式，仅对匹配的单个 UTF-16 字符串模板解码。输出 `platform-events.csv` 和 `result.json`，统计每个提供程序的数量、时间范围、可读文本、格式问题及丢失计数。最多导出 20,000 条或 8 MiB，超限明确标记。退出码 0 只表示取得可读文本，仍需阅读是否包含温度、阈值、限制来源和仲裁/释放原因；退出码 3 表示无平台事件，2 表示其他不完整/未验证格式等状态。文本关键词统计仅用于定位，不自动判定策略异常。

只有短记录确认有用内容后，再去掉 `-Seconds 30` 等待自然复现，恢复后尽快按 M，随后用 S 结束。若驱动不输出所需字段，继续延长同样记录没有意义，应转向 OEM 支持的策略/传感器诊断。采集器成功运行与取得根因证据分开验收。

## P/E 核调度问题的联合采集流程

首次使用该预设，先在管理员 PowerShell 做一次短验证，无需同时启用 HWiNFO 日志或插件详细诊断：

```powershell
.\tools\diagnose-stutter.cmd -WithTrace -TraceDetail Power -Interval 1 -SkipGpuCounters -Seconds 60
```

等待 `trace-saved` 和 `Saved:` 后检查生成的 ETL：两项内核电源提供程序必须有运行期事件，且各自与线程调度都覆盖短记录的大部分时段。不能只检查事件总量、启动成功或 lostEvents=0。验证通过后再按以下步骤等待复现；若预设没有更改且已经完成该验证，无需每轮重复。

1. 保持原有电源模式、OBS 设置和应用窗口数量，记下插电/电池状态、Windows 与厂商性能模式。启动 HWiNFO 的 Sensors-only（仅传感器），在传感器设置中将 Global Polling Period 设为 1000 ms，Logging Cycle 设为 1（每次采样记录）。保留各核 Effective Clock、使用率、能提供的 C0/C-state 驻留率、温度、CPU Package Power、Thermal Throttling、Power Limit Exceeded、PROCHOT/IA/GT 限制标志，以及核显频率、功耗和负载；以本机实际可用项目为准。
2. 在 OBS 来源的“状态与诊断”中设为一秒采样、自动停止为 0，点击“开始详细诊断”，记下界面给出的目录。
3. 手动打开**管理员 PowerShell**，在本机仓库执行下面的命令。Windows 的内核跟踪需要管理员权限；工具不会自行提权。`-Seconds` 默认是 0，持续到手动停止。

   ```powershell
   .\tools\diagnose-stutter.cmd -WithTrace -TraceDetail Power -Interval 1 -SkipGpuCounters -SaveTraceOnMark
   ```

4. 等待 `trace-started` 和 `Evidence: ...`。若显示 `trace-start-failed`、`trace-unavailable` 或采样器退出，保存当前目录和提示信息；不要把未开始的跟踪当作成功。HWiNFO 点击 Start Logging（开始记录），将 `hwinfo.csv` 保存到这次 Evidence 目录中。日志保留原始表头、单位和时间戳。
5. 先保留约 30–60 秒正常运行，再按平常方式使用。卡顿恢复后立即在诊断窗口按 **M**，标记并保存当前 WPR 段；记下卡顿实际开始和恢复的大致时间。不要等待几分钟后才保存，也不要为标记额外安装全局热键工具。出现 `trace-saved` 后，计数器、HWiNFO 和插件仍继续记录，可再保留约 30 秒。本轮不要按 D，转储会短暂停顿 OBS，影响调度时间线。
6. HWiNFO 点击 Stop Logging（停止记录），在诊断窗口按 **S**，等待 `Saved:`，然后在 OBS 属性中停止详细诊断。若此前没有按 M，S 会一并保存 WPR。若出现 `trace-stop-failed`，保留目录并使用其中 `trace-recovery.txt` 指向的本次实例恢复命令，不要取消其他 WPR 会话。
7. 保留整个 Evidence 目录、OBS 来源界面显示的详细诊断文件和同一时段的 OBS 日志。普通安装的 OBS 日志在 `%APPDATA%\obs-studio\logs`，便携模式以实际目录为准。附上卡顿开始/恢复的大致本地时间、电源状态和是否影响整个系统。缺失或延迟返回的样本原样保留，不补成零。

有效频率包含核心休眠时段，接近零不能单独证明核心被关闭；需与停驻和调度数据对照。HWiNFO 的采样周期与日志周期不同，实际 CSV 时间间隔还包括读取传感器的时间。仅提供最大值截图无法确定限制发生的时刻。参见 [有效频率](https://hwinfo.com/forum/threads/effective-clock-vs-instant-discrete-clock.5958/) 和 [轮询与日志周期](https://www.hwinfo.com/forum/threads/polling-period-global-vs-logging-cycle.6610/)。

先不要同时运行多套硬件监控或使用 100 ms 高频轮询。HWiNFO 传感器设置中的 General → Show columns → Profiling Time 可查看读取耗时；若无关的 EC、硬盘 SMART 项明显缓慢，禁用其监测，而不仅是隐藏显示。参见 [官方监测延迟说明](https://www.hwinfo.com/forum/threads/known-issues.412/)。全系统诊断始终由独立工具运行，不加入插件日常后台工作。

## 停驻提示调用栈的验证

先在管理员 PowerShell 做 60 秒短验证。保持正常工作负载，无需为了这一步开启 HWiNFO 或插件详细诊断：

```powershell
.\tools\diagnose-stutter.cmd -WithTrace -TraceDetail PowerStacks -Interval 1 -SkipGpuCounters -Seconds 60
```

等待 `trace-saved` 和 `Saved:`，保留整个 Evidence 目录。短记录首先验证调度和电源事件覆盖；事件 132 可能没有自然发生，此时只能确认基础采集有效，不能宣称栈采集已验证。不要为了产生该事件修改电源配置或强制停驻核心。

基础覆盖通过后，需要等待自然复现时使用以下命令。其余 HWiNFO、插件诊断和手动保存步骤沿用上面的联合采集流程：

```powershell
.\tools\diagnose-stutter.cmd -WithTrace -TraceDetail PowerStacks -Interval 1 -SkipGpuCounters -SaveTraceOnMark
```

恢复后立即按 M 保存，随后按 S 结束；也可以随时按 S 手动保存停止。Windows 要求管理员令牌才能开启这类系统跟踪，工具不会弹出提权请求。

分析端可用 Windows Performance Analyzer 的 Generic Events 表，按上述提供程序和事件 ID 过滤，检查 Stack 列并在需要时加载符号。事件上下文中的 PID/TID 只是记录事件的线程；完整地址或函数名也不保证包含异步请求的原始发起者。

仓库还提供只读离线检查器 `tools/verify-power-trace.ps1`。它需要 PowerShell 7 x64 和微软 TraceProcessor SDK，版本统一记录在 `dependency-lock.json` 的 `analysis.traceProcessor`；不属于插件构建或采集端依赖。本机已经安装了这些分析组件。其他开发机可用 NuGet CLI 从清单指定源恢复 `Microsoft.Windows.EventTracing.Cpu`（连同 Processing、Metadata、Processes 依赖）及 `Microsoft.Windows.EventTracing.Processing.Toolkit`，各自使用清单中的 `version` / `toolkitVersion`，输出目录为 `.deps/tooling/traceprocessor-<version>`；也可通过 `-TraceProcessorRoot` 指定相同 NuGet 包目录布局。仓库不附带这些 SDK 二进制，遵循其包许可。

在 PowerShell 7 中运行，路径换为本次 ETL：

```powershell
./tools/verify-power-trace.ps1 -Trace '.\diagnostics\本次目录\system-0.etl'
```

默认核对整段短记录。长时间循环记录应增加 `-StartSeconds` / `-EndSeconds`，指定 ETL 起始时间之后的故障区间秒数，避免将正常覆盖掉的开头误判为故障证据缺失。检查器创建新目录，输出 `result.json` 和输入校验信息，不覆盖原始文件、不下载符号、不启动录制。

| 结果 | 解释 |
|---|---|
| `CoveragePassed=false`，退出码 2 | 调度或电源事件未覆盖要求区间、有丢失事件，或目标事件导出达到上限；不能确认完整证据 |
| `event-not-observed`，退出码 3 | 覆盖有效但没有事件 132；栈能力尚待验证 |
| `event-observed-no-inline-stack`，退出码 4 | 发生了目标事件，但检查器未取得附带栈地址；用 WPA 检查是否有单独编码的栈，不能报成功 |
| `partial-stack-coverage` / `malformed-stack-data`，退出码 4 | 部分事件缺栈或栈数据不能按 SDK 格式解析 |
| `stack-addresses-observed`，退出码 0 | 覆盖有效，区间内每个目标事件都有非零栈地址；函数归属与原始发起者仍需分析 |

检查器按 Windows SDK 的 `EVENT_EXTENDED_ITEM_STACK_TRACE32/64` 解码附带栈，保留 MatchId、分段、地址顺序和事件时间，地址以十六进制字符串导出，避免 JSON 数字精度损失。不自行推测尚未符号化的函数，也不拼出不存在的异步调用链。[微软结构定义](https://learn.microsoft.com/en-us/windows/win32/api/evntcons/ns-evntcons-event_extended_item_stack_trace64)。

## OBS 配置与本地试验

插件没有独立的推流地址、编码器、码率或输出帧率。视频 tick/render 由 libobs 调度，画布读自 `obs_get_video_info`；音频使用 OBS 采样格式和标准输出链。实际帧率和推流参数在 OBS“设置”中调整。诊断只读这些配置，不覆盖它们。

`validate-video-performance.py` 是另一个仅供开发的隔离测试宿主。默认条件来自 `tests/performance-defaults.json`，用 `--config 路径` 可替换视频参数、编码器和任意编码器设置；`--fps` 可额外覆盖该次试验帧率。参数及实际生效值分别保存为 `requested-config.json` / `effective-config.json`，不改变用户 OBS。它不联网，编码包吞吐不能当作网络发送码率。比较时保持电源、HAGS、驱动、后台负载和诊断开关一致，并重复交叉测试。

## 采集完整性

独立采集工具配套使用 `scheduling-power.wprp`、`platform-diagnostics.ps1`、`collect-system-performance.ps1` 与 `diagnose-stutter.ps1`。离线平台分析使用 `inspect-platform-trace.ps1`、`PlatformTraceInspector.cs` 和依赖清单指定的 TraceProcessor SDK。安装 SDK 后可在 PowerShell 7 中运行离线解码回归。[回归脚本](../tests/power-trace-tests.ps1)

核对线程调度和每项必要提供程序在故障区间的首末事件、丢失计数及采样延迟。循环缓冲区可能覆盖较早的事件，即使 `lostEvents` 为零，仍需确认各时间线覆盖了故障。
