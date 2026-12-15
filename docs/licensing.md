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
