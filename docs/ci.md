# GitHub CI 与 Release 附件

[构建](building.md) · [测试](testing.md) · [README](../README.md)

## 触发条件

| 事件 | Windows x64 构建 | 交付位置 |
|---|---|---|
| 任意分支 push，包括 `main` | 该次推送的最新提交，开发版 | Actions Artifact |
| PR 更新 | GitHub 提供的合并提交，开发版 | Actions Artifact |
| 手动运行 Windows CI | 所选提交，开发版 | Actions Artifact |
| GitHub Release 发布，包括从草稿发布预发布版 | 该 Release 的标签提交，正式版（`stable`），版本号来自标签 | Actions Artifact 和该 Release 的附件 |

普通 CI 显式选择 `development` 通道，构建编号为 `dev-<提交的前 12 位>`。两个通道均使用 MSVC 的 `Release` 编译配置。托管构建使用依赖清单指定的 Python、CMake 和 OBS SDK。Windows 任务以只读权限运行编译、CTest、打包回归、发布回归和静态审计。各次 push 的测试独立完成。工作流文件和固定 Action 引用也由 actionlint 检查。Actions 产物和构建日志保留 14 天。

## 发布一个版本

1. 将包含工作流的代码推到 GitHub。在 Releases 页面选择正确的标签和目标提交，点击 **Publish release**。标签可用 `v1.2.3`、`1.2.3` 或 `v1.2.3-rc.1` 等语义版本；Release 标题可自由填写。
2. Windows CI 取出事件对应的提交，将标签去掉可选的 `v` 前缀后写入插件和安装包内的 `data/build-info.json`。若标签以 `+` 引入构建元数据，插件保留完整版本，ZIP 文件名将分隔符写为 `_`。
3. 检查通过后，CI 将 Windows 安装 ZIP 和 `app-multiwindow-capture.dll` 上传到该 Release，最后上传列有两个文件摘要的 `SHA256SUMS.txt`。安装包提供离线使用说明与许可文件，独立 DLL 与包内 DLL 完全相同。构建验证记录保存在该次 Actions 运行的 `logs-…` 产物中。GitHub 在 Release 页面按标签提供源码 ZIP 和 tar.gz。[GitHub Release 说明](https://docs.github.com/en/repositories/releasing-projects-on-github/about-releases)

仓库需允许 GitHub Actions 使用官方 Actions，并向附件上传任务授予 `contents: write`。分支推送、标签推送和保存草稿都不会创建 Release。若由另一工作流创建 Release，GitHub 对内置 `GITHUB_TOKEN` 产生的事件有递归触发限制。[GitHub 事件说明](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows#release) · [工作流触发规则](https://docs.github.com/en/actions/how-tos/write-workflows/choose-when-workflows-run/trigger-a-workflow)

GitHub 的不可变 Release 在发布后禁止新增附件。本流程仍编译并保留 Actions Artifact，附件缺失时上传任务会报告平台限制。使用该仓库设置的维护者需要在公开草稿前准备附件。[GitHub 不可变 Release 说明](https://docs.github.com/en/repositories/releasing-projects-on-github/managing-releases-in-a-repository#editing-a-release)

## 重试与核验

上传前后均核对标签指向的提交，支持轻量标签和附注标签。上传任务按 Release ID 串行执行，复用同名且摘要一致的附件。上传中断时，选择 **Re-run failed jobs** 可用原构建产物补齐附件。若遇到同名冲突，任务保留原文件并报告原因。若完整重跑产生不同字节，任务会核对已发布的校验值，并从原安装 ZIP 读取版本、提交和源码摘要，判断该构建是否已经交付。[GitHub 附件 API](https://docs.github.com/en/rest/releases/assets)

云端结果覆盖编译、静态检查和打包。真实 WGC/GDI 采集和音频录制可在下面的专用测试机上手动运行。

## 手动真实采集验收

`.github/workflows/capture-acceptance.yml` 只响应手动运行，并只接受 main。它独立于 Release 附件构建。使用具有 self-hosted、Windows、X64、amwc-capture 标签的专用机器。

准备测试机：

- Windows 11 x64、可用 D3D11/WGC 的显卡及驱动、两个已启用的显示器。桌面保持登录且解锁。音频测试另需可用的默认播放设备。
- 按构建文档安装 MSVC、Windows SDK、PowerShell 7。Runner 在已登录用户的桌面中通过 run.cmd 启动，不安装为系统服务；锁屏或无输入桌面时预检失败。
- 默认从官方最新正式版恢复测试运行库，校验 Windows x64 ZIP 的 SHA-256，并核对实际宿主与编译 SDK 的版本。已有完整解压目录时可将其绝对路径设为仓库变量 `AMWC_TEST_OBS_ROOT`。每次任务将该版本的 `bin`、`data`、`core` 复制到独立的 `build/ci-runtime` 子目录。
- 将机器专用于经审阅的测试代码，不接收自动 PR 任务。任务只具备仓库读取权限。执行前关闭其他 OBS 实例；不要同时进行人工录制或其他采集测试。

在 Actions 中选择 Manual capture acceptance → Run workflow，分支选择 main。默认运行视频验收；audio 选项会播放测试音并录制多个音轨。seconds 选择本地编码计数持续时间。工具预检桌面、两个显示器、OBS 版本及其他 OBS 进程，使用会话互斥保证本工具不同时运行多套测试。

视频部分复用已有自动/WGC 路径和强制 GDI 的真实像素、移动缩放、遮挡、跨屏、身份与生命周期回归，再执行动态窗口编码计数。音频部分执行 full + scope 并分析生成的 Matroska 文件；音量、静音、音轨或同步偏移断言失败时，任务保持失败。既有音频限制不会自动豁免，也不会把有电平或生成了文件视作通过。

本次 capture Artifact 保留 7 天，包含验收摘要、命令日志、像素对照图、性能采样，以及明确启用音频时的测试录制。acceptance.json 记录产品摘要、环境和未覆盖项。失败时的内存转储、线程栈及临时宿主二进制留在测试机。测试不向直播服务器发送数据，不请求麦克风或桌面音频；音频范围由自有测试进程控制。测试产生的 OBS 副本和录制会占用测试机磁盘，定期在无任务运行时清理对应的 build/ci-runtime 和 validation/runs 目录。

此入口验证真实 libobs 采集/录制路径，尚不自动操作 OBS 前端主界面；真实 HDR 显示器、设备重置、热插拔和小时级稳定性也不能据此记为通过。需要这些项目时仍按 testing.md 完成相应验收。

## 本地核对

```powershell
python tests/ci-release-tests.py
python tests/package-tests.py
.\tools\package.cmd -NoPause -PinnedCMake -ResultPath build/ci-result.json
python tools/ci-capture.py --preflight-only
# 在专用桌面上手动启动；加入 --audio 会实际播放和录制测试音
python tools/ci-capture.py --output-dir validation/runs/manual-lab --seconds 180
```

`ci-release.py verify` 可核对已有的 CI 交付，`--version 1.2.3` 选择指定发行版本。离线回归使用模拟 Release API，可复核附件校验和重试逻辑。上传命令读取 GitHub 提供的已发布 Release 事件。
