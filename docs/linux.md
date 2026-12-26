# RemoteX 0.4.6 · Debian 13 amd64

安装包 `remotex_0.4.6_amd64.deb` 提供同一个 Qt 客户端和 `rxlink`。发起控制需要登录 RemoteX 账号。接收端可用设备码接收请求，需在本机解锁的 X11 桌面上逐次批准。默认平台为 [remotex.astrogate.online](https://remotex.astrogate.online)。

## 安装和启动

在安装包所在目录执行以下命令。示例使用 GNOME Keyring。已启用 Secret Service 的 KeePassXC 也可提供密钥环，使用该方案时从命令中去掉 `gnome-keyring`。

~~~sh
dpkg --print-architecture
sudo apt update
sudo apt install ./remotex_0.4.6_amd64.deb gnome-keyring fonts-noto-cjk
~~~

架构应为 `amd64`。APT 会安装 Qt、FFmpeg、SDL2 等运行库。首次安装密钥环后，重新登录图形桌面并解锁默认集合。在普通用户的桌面终端运行自检，成功时再打开应用。

~~~sh
RemoteX --self-test && RemoteX
~~~

也可以在应用菜单打开 RemoteX。启动入口为 `/usr/bin/RemoteX`，两个程序安装在 `/usr/lib/remotex/`。自检会读取图标、检查 Qt 的 TLS 支持，并使用当前用户密钥环完成加密和解密。首次运行可能提示创建或解锁密钥环。设备凭证及选择保持登录时的刷新令牌由 libsodium 加密，配置密钥由 Secret Service 保管。

## 发起和接收连接

1. 接收端另行安装带 X11 采集支持的 Linux 版 Sunshine。RemoteX 依次查找 `/usr/lib/remotex/sunshine/sunshine` 和 `/usr/bin/sunshine`。安装后退出并重新打开 RemoteX。使用 Sunshine 发行包提供的输入设备权限配置，并确认当前桌面的音频输出正常。[Sunshine 上游发行](https://github.com/SunshineStream/Sunshine/releases)
2. 在接收端选择 X11 或 Xorg 会话登录桌面，看到「可以接收连接」后，将本机 9 位设备码交给控制方。若此前暂停过接收，先点「恢复接收」。
3. 控制端登录，输入设备码并点「连接」，或从设备列表打开目标设备。接收端核对账号与设备后点「仅本次允许」。RemoteX 为该会话启动回环绑定的 Sunshine，自动完成配对，优先直连并在需要时使用 TURN。
4. 在控制窗口中按 F8 查看连接统计，F11 切换全屏。F7 的相对鼠标模式要求 Qt 的 X11 后端 `xcb`。会话内复制的新文本可双向同步，单次上限为 64 KiB UTF-8。文件通过「文件传输」访问接收端的共享目录，默认是系统下载目录里的 `RemoteX Files`，接收端可更改目录。

### 接收端检查

在接收端的图形桌面终端查看会话信息。

~~~sh
id -u
printf 'type=%s display=%s session=%s wayland=%s\n' "$XDG_SESSION_TYPE" "$DISPLAY" "$XDG_SESSION_ID" "$WAYLAND_DISPLAY"
loginctl show-session "$XDG_SESSION_ID" -p User -p Active -p Type -p Remote -p LockedHint -p Display
~~~

| 现象 | 检查项 |
|---|---|
| 页面显示「仅控制端」 | 确认 Sunshine 文件可执行，`XDG_SESSION_TYPE=x11`，`XDG_SESSION_ID` 有值，`WAYLAND_DISPLAY` 为空。Wayland 会话中运行 XWayland 应用也会触发此限制。 |
| 已允许后无法共享 | `/usr/bin/loginctl` 需返回 `Type=x11`、`Active=yes`、`Remote=no`、`LockedHint=no`。User 应等于当前非 root 用户的 UID。Display 需与本机 `DISPLAY` 一致，例如 `:0` 与 `:0.0` 视为同一屏幕。 |
| 提示 Sunshine 端口占用 | 检查已有的 Sunshine 实例。RemoteX 为每次会话启动独立进程，需可用的本机 TCP 47984、47989、48010 和 UDP 47998、47999、48000。端口绑定回环，公网无需映射这些端口。 |
| 无法安全保存凭证 | 在当前用户的桌面会话解锁 Secret Service，重新执行 `RemoteX --self-test`。 |

Linux 被控端依赖 systemd-logind 报告锁屏状态。接收前以及配对前各检查一次，共享期间每 750 毫秒检查一次。检测到锁屏、会话失活或查询失败时结束共享。解锁后需重新发起并批准。该版本的 Linux 被控端仅支持有人值守的本机桌面。

## 从源码编译

使用 Debian 13 amd64 的构建环境。安装 [Go 工具链](https://go.dev/doc/install)，项目 `server/go.mod` 指定 Go 1.26.12。准备仓库中的 `third_party/moonlight` 源码和 `third_party/dependencies` 许可证资料。以下命令从仓库根目录运行。

~~~sh
sudo apt install build-essential cmake ninja-build pkg-config dpkg-dev \
  qt6-base-dev qt6-qpa-plugins libsecret-1-dev libsodium-dev libsystemd-dev \
  libssl-dev libexpat1-dev libavcodec-dev libavutil-dev libswscale-dev \
  libopus-dev libsdl2-dev ca-certificates
go version
(cd server && go test ./cmd/rxlink ./transport)
bash client/linux/package-debian.sh
dpkg-deb --info build/linux/remotex_0.4.6_amd64.deb
sudo apt install ./build/linux/remotex_0.4.6_amd64.deb
~~~

脚本构建 Go 网络组件及 CMake Release 客户端，默认使用两个并行编译任务。需要指定目录和并行度时，可执行 `JOBS=4 bash client/linux/package-debian.sh build/linux-release`。已有从同一份源码构建的可执行 Linux amd64 网络组件时，可将环境变量 `RXLINK` 设置为其绝对路径。依赖和许可资料见 [licensing.md](licensing.md)。

## 验证范围

Debian 13 amd64 容器已通过构建、安装、Xvfb 下的客户端自检和 Linux Go 测试。在 Linux 控制端使用 Xvfb 和 SDL 虚拟音频设备，经 TURN 连到独立 Windows 接收端，验证 1080p 测试画面、鼠标和键盘回传、音频解码及 SDL 消费。此测试的服务器和控制端容器同机，容器内域名解析至该服务器内网地址，保留 HTTPS 证书验证。详见源码中的 docs/verification.md。真实 Linux 物理显示、扬声器、Linux 被控、剪贴板、文件传输及锁屏断开仍待实机联调。
