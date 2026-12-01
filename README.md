# 应用多窗口捕获

Windows x64 的 OBS Studio 原生插件。添加一个来源，选择主窗口和显示器，即可捕获应用的多个窗口，并通过 OBS 混音器控制应用声音。

窗口按指定显示器上的实际位置和前后层级排列。插件使用 OBS 捕获组件、Windows 窗口 API、私有场景和内置应用音频源；运行时只需要 OBS 及其系统依赖。

## 安装与卸载

从 Releases 下载 `*-win64.zip`。退出 OBS 后，将 ZIP 中的 `app-multiwindow-capture` 文件夹解压到插件目录。普通安装或 Steam 版使用 `%ProgramData%\obs-studio\plugins\`，便携版使用 `<OBS根目录>\plugins\`。卸载时退出 OBS，删除该插件文件夹。[下载版本](https://github.com/CreeperRUSH/MultiWindowOBS/releases)

## 使用

在来源列表添加“应用多窗口捕获”，选择主窗口和显示器。需要声音时，在来源属性里启用“采集应用音频”并确认进程树范围，随后通过 OBS 混音器调节音量。

窗口匹配、跨显示器行为、HDR、音轨和故障排查见[使用说明](docs/usage.md)。安装 ZIP 中可离线阅读同一份说明，位置为 `app-multiwindow-capture/data/docs/usage.md`。需要记录整机卡顿时，可使用仓库附带的[独立诊断工具](docs/diagnostics.md)。

## 自动构建与发布

所有分支的每次 push 和 PR 更新都会执行 Windows x64 编译、基础测试、静态审计及打包，产物保留在 Actions。一次 push 含多个提交时只处理最新提交；后续 push 不取消此前测试。

维护者发布 GitHub Release 时，CI 按标签的提交和版本号编译，例如 `v1.2.3` 生成 `1.2.3`。Release 附件为 Windows x64 安装 ZIP、独立插件 DLL 和 `SHA256SUMS.txt`。源码可从同一 Release 的 **Source code** 下载，构建验证记录可在对应的 Actions 运行中查看。真实音视频采集验收可在专用 Windows 测试机上手动执行。

仓库设置、下载位置和手动验收配置见 [GitHub CI](docs/ci.md)。

## 构建与开发

版本、依赖和工具链统一记录在 [dependency-lock.json](dependency-lock.json)。安装其中要求的 MSVC、Windows SDK 和 Python 后，在仓库根目录执行：

```powershell
# 开发版（默认）
.\tools\package.cmd -NoPause
# 正式版
.\tools\package.cmd -NoPause -ReleaseChannel stable
```

入口优先使用 PowerShell 7，未安装时回退到 Windows PowerShell 5.1。它恢复缺失的 CMake 和 OBS SDK，编译插件并运行基础检查，将产物写入 `dist/`。默认的 `development` 构建以 Git HEAD 标识，另生成开发用源码包和验证包。使用 `-ReleaseChannel stable` 生成正式发行文件，版本默认取 `plugin.version`，可用 `-ReleaseVersion` 指定。各通道的文件清单见[构建与交付](docs/building.md#交付)。

| 文档 | 内容 |
|---|---|
| [构建与打包](docs/building.md) | 工具准备、开发恢复、目录与交付 |
| [开发架构](docs/development.md) | 复用接口、身份、坐标、线程与生命周期 |
| [兼容性](docs/compatibility.md) | Windows 条件、OBS 接口与升级策略 |
| [测试方法](docs/testing.md) | 基础、视频、音频及主界面复测 |
| [许可证与第三方](docs/THIRD-PARTY.md) | 组件许可与分发材料 |

仓库包含构建、测试和发布所需的项目文件。本机配置与实验放在 `local/`，逐次验收记录放在 `validation/`，系统跟踪放在 `diagnostics/`。开发版源码包的收录规则见[构建与交付](docs/building.md#目录)。

本项目采用 [GPL-2.0-or-later](LICENSE)。
