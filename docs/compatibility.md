# 兼容性

[README](../README.md) · [架构](development.md) · [构建](building.md) · [测试方法](testing.md)

## 支持环境与依赖

产品面向 Windows x64、D3D11，支持 SDR 与 HDR 工作色彩空间。版本参数统一位于 [dependency-lock.json](../dependency-lock.json)，每次构建的测试配置和结果见对应的 Actions 日志，开发版也可查看随附的验证包，复测步骤见 [测试方法](testing.md)。

| 清单字段 | 内容 |
|---|---|
| `obs.tag`、`obs.commit`、`obs.repository` | 编译用 SDK 和官方源码位置 |
| `obs.windowsArchiveSha256` | 最新正式版验收使用的官方 Windows x64 ZIP 校验和，对应 `obs.tag` |
| `template.commit` | 官方插件模板参考版本 |
| `toolchain` | MSVC、CMake、Windows SDK 与 Python 基线 |
| `windows.videoMinimum` | 视频所用捕获及光标 API 的最低系统条件 |
| `windows.audioMinimum` | 固定 OBS 内置应用音频源的系统门槛 |
| `windows.tested` | 已实机测试的系统 |
| `capture.testedObsVersions` | 已验证的 OBS 版本 |
| `capture.incompatibleObsVersions` | 已确认不兼容的完整版本与原因 |

运行依赖宿主的 libobs、libobs-d3d11、libobs-winrt、win-wasapi、Windows 系统组件及 Visual C++ x64 运行库。OBS 前端 API、Qt、Python 和开发测试工具不属于插件运行依赖。

准备官方 Development SDK 时，脚本校验上游源码压缩包的 SHA-256，并把本次生成的 `obs.lib` 摘要记入 `.deps/obs/sdks/<版本>/sdk-provenance.json`。配置插件时，CMake 用清单中的摘要核对官方视频捕获头文件。

## Windows 条件

WGC 初始化前检查捕获与光标控制能力；失败后可尝试 Windows SDK/libobs 公共 API 兼容路径，该路径另外检查 GDI 纹理能力。窗口是否可捕获还受权限、内容保护和驱动影响。音频支持检测和激活由宿主 `win-wasapi` 负责；来源存在并不表示每次激活必然成功。

`windows.audioMinimum` 记录固定 OBS `plugins/win-wasapi/plugin-main.cpp` 的判断，Microsoft 激活参数文档的门槛另记为 `windows.audioParameterDocumentedMinimumBuild`。运行结果以系统实际提供的能力为准。参考 [OBS 应用音频说明](https://obsproject.com/kb/application-audio-capture-guide)与 [Windows 光标捕获 API](https://learn.microsoft.com/en-us/uwp/api/windows.graphics.capture.graphicscapturesession.iscursorcaptureenabled)。

编译 SDK 的版本不是运行系统的最低版本。当前的旧 Windows 支持仅有接口门槛依据，尚未完成 Windows 10 实机验收。

## 接口边界

| 接口层 | 使用方式 | 升级时的约束 |
|---|---|---|
| libobs 公共 SDK | 正式头文件、导入库及 `OBS::libobs` | OBS 拒绝用比宿主更新的主版本或次版本 SDK 构建的模块，补丁版本不参与这项比较。加载还需满足实际 DLL 导入 |
| OBS 内置应用音频源 | 来源 ID、`window` / `priority` 设置 | 来源设置不等同于公共 SDK 的跨版本稳定承诺 |
| libobs-winrt 视频接口 | 官方 `winrt-capture.h` 声明，运行时按名绑定 | 属于内部模块边界，需维护已验证及已知不兼容记录 |
| 兼容视频路径 | Windows SDK 的 GetDC/BitBlt；libobs 公共 GDI 纹理 API | 正式 SDK/导入库调用，不调用 win-capture 私有函数；运行时检查能力及返回值 |
| Windows API | Windows SDK 声明和系统组件 | 需满足系统条件并处理初始化失败 |

公开 SDK 与视频适配器均使用官方声明。`src/sdk-function.hpp` 将函数标识同时用于类型和查找名称；没有推断 DLL 签名或重建导入库。音频的来源创建、回调连接、注销及标准输入均使用公共 SDK；不调用 `reroute_audio`、`get_hooked` 或音频私有 DLL 函数。

## 加载策略

视频适配器从已加载的 `obs.dll` 所在目录定位捕获组件，确认路径，再查询九个必需导出。它们负责能力检查、光标能力、窗口初始化、释放、活动状态、绘制、图像宽高及 `winrt_capture_get_color_space`。完成检查后，才在图形上下文执行初始化。保留光标能力检查以确保能在初始化时关闭系统光标；运行过程中不再调用会话光标属性。

| 宿主状态 | 行为 |
|---|---|
| 已验证版本 | 继续检查模块、接口及系统能力 |
| 未验证版本 | 与已验证版本执行相同的模块、接口及能力检查；不因版本号不同弹窗或显示警告，普通启动日志记录 SDK 和宿主版本 |
| 已知不兼容版本 | 禁用不兼容的 WGC 调用，尝试公共 API 兼容捕获，保留设置 |
| 捕获模块或必要导出缺失 | 报告具体缺失项，尝试公共 API 兼容捕获 |
| 内置音频源或必要设置缺失 | 音频不可用，视频独立运行 |

`incompatibleObsVersions` 使用 `{"version":"完整版本字符串","reason":"原因"}`，并要求原因非空。只有这张不兼容表编译进插件。已测试版本列表记录验证覆盖，更新它不会改变加载行为。

每次加载按名称查询当前函数入口，不记录固定地址、RVA 或序号。因此在调用签名、行为及运行依赖保持兼容的前提下，DLL 其他代码、元数据和函数位置变化不会触发拒绝。入口位置的变化与接口签名或语义的变化分别处理。

PE 导出表不足以检查完整 C/C++ 签名。编译期类型检查不能证明未知 DLL 的同名导出仍兼容，OBS 加载器也不逐函数核验签名。未记录的 ABI 或语义变化可能在调用时失败；取消版本提示不表示自动证明了未知版本兼容；实际缺失接口、已记录的不兼容和初始化失败仍会报告。

在本次对照的两个宿主中，九个必需 WGC 声明、捕获实现及内置 WASAPI 来源实现一致。较新宿主把监听改为独立开关。插件沿用私有来源默认关闭监听的设置，用户通过宿主混音器控制父来源的监听与输出音轨。版本清单和对应的测试记录列出实际覆盖范围。

## 升级审核

1. 在版本清单固定目标官方 tag/commit，准备对应 SDK。
2. 核对视频声明、共享线程所有权、设备恢复、图像尺寸/色彩和次级窗口行为。
3. 核对内置音频来源 ID、匹配设置、公共音频回调的数据格式和来源输入语义。
4. 运行编译、静态审计、来源加载与捕获失败路径回归。
5. 复测同名窗口、几何、遮挡、生命周期、音频范围和实际录制。
6. 将通过的版本或确认不兼容的版本及原因写入集中记录，保存对应 DLL 与环境的证据。

本项目不维护 OBS 采集实现副本。兼容路径是本项目编写的少量 API 适配，采集能力来自 Windows 系统，纹理与合成由 libobs 提供。上游改动主要影响视频适配器或音频来源契约；无需同步本地 WASAPI 或 WGC 实现。

## 格式与验证边界

WGC 使用官方 `force_sdr` 参数及色彩空间查询；默认不强制 SDR。视频子源与父来源声明 `OBS_SOURCE_SRGB` 并实现 `video_get_color_space`。私有场景沿用 OBS 色调映射，最终目标通过公共 `gs_get_format_from_space` / `gs_texrender_begin_with_color_space` 创建。SDR 是 RGBA8，HDR 工作空间是 RGBA16F；实际编码格式与 Rec.709 / Rec.2100 PQ / HLG、范围等由 OBS 设置决定。插件不自行转换 YUV、不编码、不实现色调映射着色器。

隔离验证覆盖 NV12/709、I420/601、I444/709 全范围、BGRA/sRGB、I010/PQ、P010/PQ、P010/HLG；分别使用真实 WGC、兼容捕获与强制 SDR 的 WGC。合成数值测试使用已知 HDR 浮点图案，核对高光、Alpha、透明边界和 OBS 转换后的实际输出帧。这证明合成/转换链，不能替代 Windows HDR 已开启时对真实 HDR 应用的采集验收。测试程序在 CSV 明确记录显示器 HDR 状态；编码器、容器和推流服务是否支持所选 HDR 格式须分别验证。

## 已知限制

- 兼容捕获只包含客户区。不能可靠表达的透明度、非矩形区域及受保护内容会保持透明并报告原因。
- WGC 的可用状态和尺寸不能证明像素正确；黑屏或冻结但接口正常时，需要手动选择兼容捕获。兼容方式也不保证所有 GPU 绘制应用都有正确图像。
- 音频使用宿主的窗口匹配和进程树范围，不能保证同名实例的任意重连隔离，也不提供树内进程或窗口级声音排除。
- 修改同步偏移后，插件在设置停止变化约 250ms 后停用旧输入，待其回调退出并再间隔至少 500ms 后自动重连，使 OBS 重新建立输入时间关系；这会产生一次短暂静音。重连仍受系统采集初始化时间影响。偏移值、时间戳、混音和缓冲由 OBS 处理；窗口移动、标题变化或重复写入相同偏移不会触发此重连。
- 来源最多同时绘制 32 个视频窗口和一个原生匹配的音频进程树。HDR 捕获依赖 Windows/显示器的 HDR 状态；兼容路径只能提供 SDR。暂停和待回收视频引用也计入每来源 64 个的暂存上限。
- 视频重置后，插件及时释放重建失败的 WGC 对象，避免它们跨过下一次重置。此处理使用 OBS 公开通知；它不接管宿主共享线程或驱动恢复，不能据此宣称真实 GPU 设备丢失已验证。
- WGC 初始化、绘图/驱动调用以及 GDI 复制仍可能同步等待；现有接口没有安全的调用超时。将 DWM/鼠标命中查询移到跟踪线程、取消运行期 WGC 光标切换以及限制后续初始化，可以减少已知的阻塞入口和恢复时负载，不能证明系统或驱动停顿已经消除。跟踪查询延迟时沿用最近确认的窗口布局，不因信息年龄清空图像或重建会话；已确认的隐藏、最小化、身份失效和范围变化仍停止绘制。查询恢复前，相对位置和显示器归属可能暂时滞后；新会话按每来源至少 100ms 间隔启动，大量窗口同时出现时需要等待。
- Windows 捕获服务可能在关闭窗口会话时阻塞 `Direct3D11CaptureFramePool::Close`，继而停住 OBS 视频线程。插件对暂时不可绘制和已失效窗口分开处理，采用两秒延后回收减少关闭竞争；这不能保证系统 Close 永远返回，尤其不构成来源删除、设备恢复或退出时的取消机制。已卡住的系统调用不能由新 DLL 热修复；恢复运行后可选择兼容捕获绕开 WGC，但须核对该应用的实际图像。

声明的系统/API 门槛不等于完整环境验收。发布前应按实际目标覆盖 Windows/OBS 版本、不同及混合 DPI、显示器热插拔、特殊窗口、设备恢复、身份复用、长时间资源与音画漂移；验收记录应注明受测 DLL 的 SHA-256，保存在对应的手动验收运行或本地报告中。
