# 构建与打包

[README](../README.md) · [架构](development.md) · [测试](testing.md) · [兼容性](compatibility.md)

## 工具链

产品使用 Windows x64、MSVC 和官方 OBS Development SDK。依赖清单的 `obs` 固定 SDK 与上游源码，`toolchain` 固定构建工具，`analysis` 固定分析工具。随包许可的文件和来源另列在分发索引中。[依赖清单](../dependency-lock.json) · [分发许可索引](licenses/index.json)

准备主机工具：

- Visual Studio Build Tools 的 C++ x64 工具，可在 Installer 中导入 `tools/buildtools.vsconfig`。
- 清单指定的 Windows SDK。
- 满足清单最低版本的 Python。入口可使用仓库内的 `.venv`、系统 Python 启动器或 PATH 上的 Python。自定义解释器可通过 `AMWC_PYTHON` 或 `-Python` 指定。

CMake 可预先安装；缺失时打包入口会下载清单指定的官方便携版。Python 只用于开发和打包，一键打包仅使用其标准库。

## 从仓库恢复开发

clone 仓库后，在根目录运行：

```powershell
.\tools\package.cmd -NoPause
```

也可双击 `tools/package.cmd`。默认编译打包开发版，显式选择正式版时执行：

```powershell
.\tools\package.cmd -NoPause -ReleaseChannel stable
```

`-ReleaseChannel` 接受 `development` 和 `stable`，不修改版本清单。每次调用都会向构建和打包阶段传入本次类型；正式版打包后再次省略参数运行，会恢复为开发版，不沿用上次 CMake 缓存。入口根据自身位置确定项目目录，结束时显示结果；`-NoPause` 适用于终端和自动化。可以指定工具路径与编译并行数：

```powershell
.\tools\package.cmd -NoPause -CMake "C:\Tools\CMake\bin\cmake.exe" -Python "C:\Tools\Python\python.exe" -Jobs 4
```

打包入口、SDK 子进程和 CMake 测试优先选择 `pwsh.exe`（PowerShell 7），依次检查 PATH 和标准安装目录；没有时使用 Windows PowerShell 5.1。每次配置重新检测，避免安装新版后仍沿用旧缓存。直接在已有 PowerShell 终端中执行 `.ps1` 时沿用该终端版本。打包日志显示实际版本，`tools.json` 保存宿主及子进程路径。

打包期间统一使用 UTF-8 读取外部工具输出并保存日志，结束时恢复终端原编码。无需更改 Windows 区域设置；在 Windows PowerShell 5.1 中读取新日志时使用 `Get-Content -Encoding UTF8`。

入口依次检查工具、恢复缺失 SDK、配置编译、运行 CTest、打包与发布逻辑测试、静态审计、暂存文件并生成交付包。首次恢复需联网下载官方 OBS 源码及其构建依赖；后续复用项目内缓存。编译保持 Qt 和 OBS 前端依赖关闭。

推送的代码需包含根目录构建文件、版本清单以及 `.github`、`src`、`tests`、`tools`、`cmake`、`docs`。打包入口和其他开发脚本均位于 `tools/`，CMake 辅助脚本位于 `cmake/`，根目录不保留脚本转发入口。恢复不需要旧机器的 `.deps`、`build`、`dist`、`local` 或 `validation`。源码 ZIP 使用同一入口。

## 日常编译

以下命令从仓库根目录执行，要求 CMake、CTest 和 Python 可由终端找到：

```powershell
$amwcLock = Get-Content dependency-lock.json -Raw | ConvertFrom-Json
cmake --preset windows-tests -G $amwcLock.toolchain.generator -DAMWC_RELEASE_CHANNEL=development
if ($LASTEXITCODE) { throw '配置失败' }
cmake --build --preset windows-tests --parallel 4
if ($LASTEXITCODE) { throw '构建失败' }
ctest --preset windows-tests
if ($LASTEXITCODE) { throw '基础测试失败' }
python tests/package-tests.py
if ($LASTEXITCODE) { throw '打包测试失败' }
```

产物位于 `build/windows/Release`。MSVC 使用 `/W4 /WX /utf-8`。可通过 `AMWC_BUILD_OBS_PROBE=OFF` 关闭原生集成测试，通过 `BUILD_TESTING=OFF` 关闭基础测试；一键打包会启用这些目标。MinGW 预设只用于不依赖 OBS 的测试。

SDK 可单独准备：

```powershell
.\tools\prepare-sdk.ps1 -CMake "C:\Tools\CMake\bin\cmake.exe"
```

准备脚本校验官方源码压缩包，使用上游构建系统安装 Development 组件，并记录 `.deps/obs/sdks/<版本>/sdk-provenance.json`。上游 SDK 构建可能下载 Qt 依赖并构建前端目标，插件本身只链接 `OBS::libobs` 与 Windows SDK 库。

CMake 通过 `find_package(libobs ... EXACT CONFIG REQUIRED)` 使用正式头文件和导入库。自备依赖可设置 `CMAKE_PREFIX_PATH` 与 `OBS_SOURCE_DIR`；捕获头文件须与清单匹配。一键入口默认维护项目内 SDK。

## 目录

| 路径 | 用途 |
|---|---|
| `src/` | 产品代码 |
| `tests/` | 可重复运行的原生 fixture、单元测试、集成测试及必要替身 |
| `tools/` | `package.cmd` 一键入口，以及 SDK 准备、静态审计、运行验证与打包脚本 |
| `cmake/`、`dependency-lock.json` | 构建配置、版本与身份生成 |
| `docs/` | 用户和维护说明、许可证，不存放逐次测试结果 |
| `.deps/obs/`、`.deps/obs/sdks/<版本>/` | 已校验的官方源码及对应版本的 Development SDK |
| `.deps/obs-runtimes/<版本>/` | 从官方最新正式版恢复的 Windows x64 测试运行库 |
| `.deps/tooling/` | 便携工具与离线分析依赖 |
| `build/windows/`、`build/obs-sdk/<版本>/` | 插件和 SDK 构建目录 |
| `build/stage/`、`build/package-staging/` | 暂存安装与打包目录 |
| `local/` | 一次性实验、问题复现代码及其说明，不提交 Git |
| `validation/runs/`、`validation/history/`、`validation/reports/` | 测试日志、录制、当前及历史报告，不提交 Git |
| `dist/` | 每次独立生成的交付 |

本机配置和未准备共享的笔记放在 `local/`，现场报告放在 `validation/`，系统采样放在 `diagnostics/`。同目录需要个人覆盖时可命名为 `*.local.*`。`.gitignore` 排除这些内容。`cmake/source-layout.json` 的 `required`、`include` 与 `installData` 共同定义开发版源码包和构建指纹。CMake 和打包工具都只从 `installData` 选择要安装的仓库文件。`tests/` 和 `tools/` 只保留可重复运行且不依赖旧测试记录的工具；实验需要成为长期回归时，再整理成有明确入口与断言的测试。工程移到新位置后，应重新生成构建缓存。

## 交付

`-PinnedCMake` 强制使用版本清单中的便携 CMake，CI 使用此参数。`-ResultPath build/ci-result.json` 可向新的工作区内文件写入成功打包的输出路径、检查清单和构建身份，供自动化消费，不依赖解析控制台文字。

每次打包生成一个新的 `dist/<构建标识>-<源码短哈希>-<运行标识>/`，保留已有交付。

| 文件 | 构建通道 | 内容 |
|---|---|---|
| `*-win64.zip` | 正式版、开发版 | 插件 DLL、离线使用说明、构建记录与许可文件 |
| `app-multiwindow-capture.dll` | 正式版 | 与安装包内相同的独立 DLL |
| `SHA256SUMS.txt` | 正式版、开发版 | 正式版列出安装 ZIP 和独立 DLL 的 SHA-256，开发版列出三个 ZIP 和 `release.json` 的 SHA-256 |
| `*-source.zip` | 开发版 | 本项目维护的源码、构建脚本和 OBS 上游引用 `OBS-SOURCE.md` |
| `*-validation.zip` | 开发版 | 构建日志、本次编译的测试程序及其测试 DLL，以及显式选择的运行证据 |
| `release.json` | 开发版 | 构建身份、依赖、文件摘要和验证状态 |
| `DISTRIBUTION.txt` | 开发版 | 开发包的文件说明 |

本地打包和 GitHub CI 生成相同的 OBS 33 Windows 安装布局。

```text
app-multiwindow-capture/
  app-multiwindow-capture.dll
  data/
    build-info.json
    LICENSE
    docs/
      usage.md
      THIRD-PARTY.md
      licenses/
```

两个构建通道使用同一份离线使用说明。仓库 README、开发文档和依赖清单可在标签源码及开发版源码包中查阅。[使用说明](usage.md) · [第三方声明](THIRD-PARTY.md)

## 构建身份与证据

插件版本和直接使用 CMake 时的默认发布类型在 `dependency-lock.json` 的 `plugin` 对象维护：

| 字段 | 含义 |
|---|---|
| `version` | 插件版本，格式为 `主版本.次版本.修订号`，不含前导零、`v` 前缀或预发布后缀 |
| `releaseChannel` | 未指定 CMake 覆盖值时使用；`development` 为开发构建，`stable` 为正式版 |

开发模式保留 `dev-<12位HEAD>` 标识；未提交修改使用 `-dirty`，状态不可读使用 `-unknown`，无 Git 提交时为 `dev-unversioned`。`version` 仍写入构建信息，供识别当前开发目标版本。

本地可执行 `tools/package.cmd -NoPause -ReleaseChannel stable -ReleaseVersion 1.2.3` 编译指定版本。省略 `-ReleaseVersion` 使用清单中的 `plugin.version`。GitHub Releases 则以已发布标签的语义版本为准，预发布标识也会进入插件和安装包内的构建记录，例如 `v1.2.3-rc.1` 对应 `1.2.3-rc.1`。

一键入口默认生成开发版，并在每次配置时设置或清空版本覆盖值。直接使用 CMake 时，`AMWC_RELEASE_CHANNEL` 指定开发或发行构建，`AMWC_RELEASE_VERSION` 可为发行构建指定版本。

每次构建生成 `build/windows/generated/build-info.json`，包含 `buildId`、`pluginVersion`、`releaseChannel`、完整 commit、工作区状态、源码与依赖摘要。正式标记由维护者明确选择，不以 Git 标签或工作区是否干净代替该选择；从不含 Git 的源码 ZIP 也可构建正式版，记录会如实保留缺失的 commit 和 `unknown` 状态。

提交、打标签和发布 Release 由维护者执行。GitHub CI 的附件构建与上传规则见 [CI 说明](ci.md)。

打包校验源码、暂存 DLL 和检查记录是否属于同一构建。构建后修改文档也会改变源码摘要，因此应重新构建。所有 ZIP 完成后才发布交付目录；失败日志保留在 `validation/runs/package-<运行标识>`。

一键打包运行基础检查，不执行采集或录制；运行状态默认记为 `not-run`。已有实际证据时：

```powershell
.\tools\package.cmd -NoPause -Evidence "validation/runs/<本次运行>/review.json"
```

开发版验证包收录本次构建日志，以及通过 `-Evidence` 显式选择的运行材料。正式版的基础检查同样执行，结果保存在本地 `validation/runs/package-…/` 或该次 GitHub Actions 的日志产物中。

审核 JSON 包含 `buildId`、`pluginSha256`、`validation`、`knownLimits` 和 `evidenceFiles`；建议同时提供 `sourceSha256`。每份证据记录项目相对 `path` 与 `sha256`。附有证据的状态为 `provided`，具体通过、失败和未测项仍以报告内容为准。

## 故障定位

| 问题 | 处理 |
|---|---|
| 找不到编译工具或 SDK | 按版本清单补齐主机工具 |
| 找不到 Python 或 CMake | 指定命令行参数，或设置 `AMWC_PYTHON` / `AMWC_CMAKE` |
| 下载或校验失败 | 检查网络、官方来源和日志；也可提供已准备的工具 |
| 找不到 `libobsConfig.cmake` | 检查 SDK 准备结果与依赖路径 |
| 源码、DLL 或证据不一致 | 完成编辑后重新构建，使用对应 DLL 的运行记录 |
| 无法取得打包锁 | 等另一个打包进程结束，并检查目录权限 |

打包入口不安装到用户 OBS，也不执行 Git 写操作。运行测试所需的隔离 OBS 另按 [测试方法](testing.md)准备。
