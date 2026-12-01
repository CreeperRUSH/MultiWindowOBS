# 许可证与第三方声明

本插件采用 GPL-2.0-or-later。项目许可证、组件索引和下列许可原文都随安装包提供。[项目许可证](../LICENSE) · [组件许可索引](licenses/index.json)

## 随附的组件声明

| 组件 | 使用方式 | 保留的声明 |
|---|---|---|
| OBS Studio / libobs、官方插件模板 | SDK、头文件辅助实现、来源与场景接口、宿主捕获组件 | GPL-2.0-or-later，根目录 `LICENSE` |
| OBS callback/util 辅助头 | 包括内置音频过程调用使用的 `calldata.h` 内联辅助函数 | [Lain Bailey 的 ISC](licenses/obs-windows-helpers-ISC.txt) |
| OBS `util_uint64.h` | 由 OBS SDK 的 `audio-io.h` 间接包含 | [Hans Petter Selasky 的 ISC](licenses/obs-util-uint64-ISC.txt) |
| C++/WinRT | Windows SDK 生成头和内联实现，产品对象包含其代码 | [Microsoft MIT](licenses/microsoft-MIT.txt) |
| DirectXMath | Windows SDK 传递头文件，使用同一 Microsoft MIT 文本 | [Microsoft MIT](licenses/microsoft-MIT.txt) |
| Microsoft C++ Standard Library、Intel x86 内建指令头 | MSVC 标准库模板和头文件实现，Intel 头标有同一 SPDX 许可 | [Apache-2.0 WITH LLVM-exception](licenses/msvc-stl-Apache-LLVM.txt) |
| MSVC 线程头 | `__msvc_threads_core.hpp`、`xthreads.h`、`xtimec.h` 另含 William E. Kempf 2001 的声明，要求在随附文档中保留署名和授权 | [Kempf 声明全文](licenses/msvc-thread-Kempf.txt) |
| MSVC 中的 Ryu 与 AMD 指令头 | `xcharconv_ryu*.h` 标有 Ulf Adams 和 Microsoft 署名，`ammintrin.h` 标有 Advanced Micro Devices 署名 | [Boost Software License 1.0 及署名](licenses/boost-software-1.0.txt) |

MSVC STL 随附的 Apache 许可文本包含 LLVM 例外。Intel 指令头含 1985–2015、1985–2023 和 2007–2025 年的 Intel Corporation 署名，使用同一许可文本。[MSVC 线程头署名](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/__msvc_threads_core.hpp) · [Ryu 头文件署名](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/xcharconv_ryu.h)

### OBS 头文件署名

以下署名来自 OBS 的 GPL 头文件，适用条款见随包的项目许可证。采用 ISC 许可的辅助头文件各自的署名与原文见上表。

| 上游文件 | 版权声明 |
|---|---|
| `obs.h`、`obs-module.h`、来源、图形和媒体接口等 | Copyright (C) 2023 by Lain Bailey <lain@obsproject.com> |
| `obs-audio-controls.h` | Copyright (C) 2014 by Leonhard Oelke <leonhard@in-verted.de> |
| `obs-hotkey.h` | Copyright (C) 2014-2015 by Ruwen Hahn <palana@stunned.de> |
| `obs-missing-files.h` | Copyright (C) 2019 by Dillon Pentz <dillon@vodbox.io> |
| `util/sse-intrin.h` | Copyright (C) 2019 by Peter Geis <pgwipeout@gmail.com> |

## 源码与分发

项目发行页的 **Source code** 下载对应标签的源码和构建脚本。源码根目录中的 `dependency-lock.json` 记录所用 OBS 版本与上游仓库。[项目发行页](https://github.com/CreeperRUSH/MultiWindowOBS/releases) · [OBS Studio](https://github.com/obsproject/obs-studio) · [OBS 插件模板](https://github.com/obsproject/obs-plugintemplate) · [C++/WinRT](https://github.com/microsoft/cppwinrt) · [Microsoft STL](https://github.com/microsoft/STL)

分发时应让对应的项目源码、构建脚本、修改说明和许可与二进制一起可得，并按适用 GPL 条款安排完整对应源码的提供方式。上游仓库链接用于定位依赖，不单独证明分发者已履行对应源码义务。依据见 [GPL 第 1–3 条](../LICENSE)。
