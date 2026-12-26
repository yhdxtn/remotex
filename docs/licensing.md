# 许可证和对应源码

RemoteX 自有源码按 GPL-3.0-only 交付，许可证正文见根目录 LICENSE。本文记录本仓库使用和调研的组件。源码包保留 Common C、ENet、nanors 的编译源码和许可文本。MSI 包含独立的原版 Sunshine、RemoteX Qt 程序和网络组件。

| 组件 | 版本或提交 | 许可证与源码 |
|---|---|---|
| Sunshine | v2026.914.233613 | [GPL-3.0，上游源码](https://github.com/SunshineStream/Sunshine/tree/v2026.914.233613) |
| Moonlight Qt | 127e1d24eafaa192054fe326f1a5211cb0e5c19d | [GPL-3.0，上游源码](https://github.com/moonlight-stream/moonlight-qt/tree/127e1d24eafaa192054fe326f1a5211cb0e5c19d) |
| Moonlight Common C | 31e90a8afe4f2572db7437c15c725bee5d5c3d7f | [GPL-3.0，上游源码](https://github.com/moonlight-stream/moonlight-common-c/tree/31e90a8afe4f2572db7437c15c725bee5d5c3d7f) |
| Qt Base | 6.8.3，MSVC x64，动态链接 | [模块许可证](https://doc.qt.io/qt-6/qtcore-index.html#licenses-and-attributions) · [对应源码](https://download.qt.io/archive/qt/6.8/6.8.3/submodules/qtbase-everywhere-src-6.8.3.tar.xz) |
| coturn | 4.7.0 | [BSD-3-Clause，上游源码](https://github.com/coturn/coturn/tree/4.7.0) |
| PostgreSQL | 18.6 / 生产 18.7 | [PostgreSQL License，上游源码](https://github.com/postgres/postgres/tree/REL_18_6) |
| Redis Open Source | 8.6.6 | [AGPLv3、RSALv2 或 SSPLv1，上游源码](https://github.com/redis/redis/tree/8.6.6) |
| Vue | 3.5.47 | [MIT，上游源码](https://github.com/vuejs/core/tree/v3.5.47) |
| Element Plus | 2.13.3 | [MIT，上游源码](https://github.com/element-plus/element-plus/tree/2.13.3) |
| Caddy | 2.11.2 | [Apache-2.0，上游源码](https://github.com/caddyserver/caddy/tree/v2.11.2) |
| WiX | 4.0.6，构建工具 | [MS-RL，上游源码和许可证](https://github.com/wixtoolset/wix/tree/v4.0.6) |

Qt 上游 SDK 的 SPDX 清单位于 third_party/licenses/Qt。WiX 生成的 MSI 动态装载 Qt DLL，Qt 本身无 RemoteX 源码修改。MSI 使用系统中的 Windows C++ 运行库，便携包使用 VS 2022 VC143 目录的应用本地运行库。构建方式见 installation.md。Go 和 npm 传递依赖的版本、解析地址和许可证资料见锁文件及 third_party/dependencies。镜像基础系统包和正式二进制发行物仍需按最终发布内容核对。

## 0.4.6 的 Debian 13 amd64 发行包

`client/linux/package-debian.sh` 在 `/usr/lib/remotex` 安装 Qt 主程序和 Go 网络组件。包内的 `/usr/share/doc/remotex/` 保存 RemoteX 许可证、Moonlight 两份 GPL 文本及 Go 模块清单和许可资料。Linux 构建步骤与安装条件见 [linux.md](linux.md)。

### 随程序编译的源码

* 客户端从仓库的 `third_party/moonlight` 静态编译上表所列 Common C、本节所列 ENet、nanors 和其目录内的 OBL 实现。编译文件、预处理选项和链接方式见 `client/stream.cmake`。Linux 适配包括 Qt 键盘映射、X11 鼠标、Secret Service 凭据存储及系统剪贴板。版本和来源见下方的 Moonlight 构建记录。
* ENet 使用 MIT 许可，版权归 Lee Salzman（2002–2020）。nanors 使用 MIT 许可，版权归 Joseph Calderon（2021）。打包脚本从 `third_party/moonlight/enet/LICENSE` 和 `third_party/moonlight/nanors/LICENSE` 复制原文到包内文档目录的 `ENet-MIT.txt` 和 `nanors-MIT.txt`。
* `rxlink` 使用 Go 1.26.12，Linux 构建设置 `CGO_ENABLED=0`。直接编入的 Pion ICE v4.4.10、STUN v4.0.1、TURN v5.1.2、相关 Pion 模块及 quic-go v0.66.0 使用 MIT 许可。Google UUID、anet、Go 运行库和所用 `golang.org/x` 模块使用 BSD 三条款许可。完整仓库模块记录见 `third_party/dependencies/go.json`，实际链接模块由 `go version -m /usr/lib/remotex/rxlink` 列出。[Go 许可证](https://go.dev/LICENSE)
* Sunshine 由被控端另行安装。RemoteX 在 `server/cmd/rxlink/host.go` 生成临时证书和配置，在 `host_linux.go` 核验 X11 会话并启动引擎。记录部署时所用的 Linux 引擎版本、源码标签及补丁。上表的 Sunshine 版本对应 Windows 打包输入。[Sunshine 源码和发行记录](https://github.com/SunshineStream/Sunshine/releases)

### 系统运行库

以下库通过 Debian 的软件包依赖动态装载。表中列出主要许可证和包的 ABI 名称。构建选项、各文件的版权声明及例外条款以安装版本的 `/usr/share/doc/<包名>/copyright` 为准。

| 软件包或组件 | 主要许可和上游说明 |
|---|---|
| Qt Base 6.8+，含 Core、Gui、Widgets、Network 和平台插件 | 开源许可含 LGPLv3、GPLv3 等，逐模块核对。[Qt 许可](https://doc.qt.io/qt-6/licensing.html) · [Debian Qt 源码包](https://packages.debian.org/source/trixie/qt6-base) |
| libsecret-1-0、libglib2.0-0t64、libsystemd0 | LGPL 系列。libsecret 和 libsystemd 主体为 LGPL-2.1-or-later。[libsecret](https://gnome.pages.gitlab.gnome.org/libsecret/) · [GLib](https://docs.gtk.org/glib/) · [systemd](https://github.com/systemd/systemd/blob/main/LICENSES/README.md) |
| libsodium23、libssl3t64、libexpat1 | 依次为 ISC、Apache-2.0、MIT。[libsodium](https://github.com/jedisct1/libsodium/blob/master/LICENSE) · [OpenSSL](https://github.com/openssl/openssl/blob/master/LICENSE.txt) · [Expat](https://github.com/libexpat/libexpat/blob/master/COPYING) |
| FFmpeg 的 libavcodec61、libavutil59、libswscale8 | 基础代码为 LGPL-2.1-or-later，启用 GPL 组件时适用 GPL。按 Debian 源码包构建选项核对。[FFmpeg 许可说明](https://www.ffmpeg.org/legal.html) |
| libopus0、libsdl2-2.0-0 | Opus 参考实现使用 BSD 许可，SDL2 使用 zlib 许可。[Opus](https://opus-codec.org/license/) · [SDL](https://libsdl.org/license.php) |
| libc6、libstdc++6、libgcc-s1 | glibc 主体使用 LGPL，GCC 运行库适用 GPLv3 及 GCC Runtime Library Exception。[glibc](https://www.gnu.org/software/libc/) · [GCC 运行库](https://gcc.gnu.org/onlinedocs/libstdc++/manual/license.html) |

以下命令在已安装软件包的机器上记录实际版本和源码包标识。启用相应版本的 Debian 源码仓库后，可用 `apt source 源码包名=源码包版本` 取得对应源码和 Debian 补丁。

~~~sh
dpkg-query -W -f='${binary:Package}\t${Version}\t${source:Package}\t${source:Version}\n' \
  libc6 libstdc++6 libgcc-s1 libqt6widgets6 libqt6network6 libqt6gui6 \
  libqt6core6t64 qt6-qpa-plugins libsecret-1-0 libglib2.0-0t64 libsodium23 \
  libsystemd0 libssl3t64 libexpat1 libavcodec61 libavutil59 libswscale8 \
  libopus0 libsdl2-2.0-0 ca-certificates
~~~

发行对应源码时保存本次构建的仓库提交、实际补丁、`client/`、`server/`、`third_party/`、构建脚本和依赖版本记录。桌面密钥环、字体及系统证书由 Debian 管理，随部署镜像分发时一并归档所选包的版权文件。

## 0.2.0 的构建输入和改动

* [Sunshine 上游发行](https://github.com/SunshineStream/Sunshine/releases/tag/v2026.914.233613) 使用原版 AMD64 lite ZIP。third_party/upstream 保留标签源码快照。独立构建时先递归检出，按其 docs 和 CI 脚本构建。tar.gz 快照不含 Git 子模块。RemoteX 在 server/cmd/rxlink/host_windows.go 管理其生命周期、临时配置、配对、端口和权限。Sunshine 可执行文件未修改。
* Moonlight Qt 的 NvHTTP、IdentityManager、NvPairingManager 为 client/gamestream.cpp 的适配来源。RemoteX 使用一次性证书和回环桥接，自行实现 Qt 显示、FFmpeg 解码、SDL 音频和输入事件处理。Common C、ENet dc2b340ad5014bdda041b331a118410569475e04 和 nanors 5438d0e7a3740edd3986b3d844a0988113bfa228 的编译输入位于 third_party/moonlight。构建清单见 client/stream.cmake。
* [moonlight-qt-deps v23](https://github.com/moonlight-stream/moonlight-qt-deps/tree/fe5d9cbbb2190cc06b54d89c809f4fd9d162e1b7) 的构建脚本快照随附。Windows x64 DLL 来自同标签发行包。FFmpeg、OpenSSL、Opus、SDL3、sdl2-compat、dav1d 和 Expat 的源码版本以及许可位于 third_party/licenses/native。包的 SHA-256 见 client/package-windows.ps1。
* [Microsoft Visual C++ 运行库部署说明](https://learn.microsoft.com/en-us/cpp/windows/redistributing-visual-cpp-files?view=msvc-170)。MSI 不包含微软运行库。便携包附带微软 VC143 的 msvcp140、msvcp140_1、msvcp140_2、vcruntime140、vcruntime140_1。分发时须确认 Visual Studio 许可及[再分发清单](https://learn.microsoft.com/en-us/visualstudio/releases/2022/redistribution)。对外发行前还需完成递归子模块、引擎内部依赖、系统镜像和对应源码的再分发审核和归档。

~~~sh
git clone --recursive --branch v2026.914.233613 https://github.com/SunshineStream/Sunshine.git
git clone --recursive --branch v23 https://github.com/moonlight-stream/moonlight-qt-deps.git
git clone https://github.com/moonlight-stream/moonlight-qt.git
git -C moonlight-qt checkout 127e1d24eafaa192054fe326f1a5211cb0e5c19d
~~~
