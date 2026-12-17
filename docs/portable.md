RemoteX 0.4.2 便携版  |  Windows 10 / 11 x64

1. 完整解压 ZIP 到有写入权限的本地目录。双击最外层的 RemoteX.exe。保留 App 目录，不要从压缩包内运行。
2. 两台电脑使用同一份原始 ZIP。接收连接的电脑打开 RemoteX，看到「可以接收连接」后，把中间的 9 位设备码交给对方即可。只有发起控制时需要登录。默认平台为 https://remotex.astrogate.online。
3. 在控制方右侧登录，输入对方设备码，点击「连接」。对方核对账号和设备后选择「仅本次允许」或「允许并信任」。信任后，下次从设备列表双击即可连接。连接进度会显示到第一帧出现，也可以在此期间取消。默认画质为「清晰 1080p」，网络带宽较低时可在连接前选择「流畅 720p」。按 F11 切换全屏，点击红色共享条可停止共享。
4. 退出账号后仍可接收连接。「暂停接收」会断开本机的入站共享，「授权管理」可撤销信任。首次登录将本机设备码绑定至当前账号。升级请保留自己的 Data 目录，设备凭证和信任由 Windows DPAPI 加密保存。分发时只发送原始 ZIP。
5. 便携版默认不注册网页协议。要从网页打开它，请在固定且可信的本地目录启动，点「网页唤起」确认。此操作只为当前 Windows 用户设置 remotex 链接关联，已有其他关联时不覆盖。移动或删除前请再次点击「网页唤起」解除。无需网页唤起时直接从客户端连接即可。
6. 关闭窗口即退出程序。彻底停用前先暂停接收、撤销授权、退出账号，解除可选网页关联，再删除便携目录。丢失设备时请在管理后台注销该设备。

便携包不安装服务、驱动或开机启动项。主机需要已登录的交互式 Windows 桌面和可用的显卡、音频设备。退出后不提供后台远控。与安装版同时运行时，不能在同一电脑同时建立两条占用相同串流端口的连接。
### Windows 锁屏连接

请先将被控端和控制端更新到 0.4.2，并部署包含数据库迁移 `006_secure_desktop.sql` 的服务端。被控端管理员可从源码仓库取得 `client/install-secure-desktop.ps1`，用管理员 PowerShell 执行：

```powershell
.\install-secure-desktop.ps1 -ClientRoot 'C:\Apps\RemoteX-Portable' -Owner 'COMPUTER\Windows用户名'
```

脚本从可信发布包复制串流组件到受保护的 Program Files 目录，并启动 `RemoteXSecureDesktop` 服务。指定的 Windows 用户须已在物理控制台登录并启动 RemoteX。锁屏后，持有该设备有效信任授权的控制端可打开 Windows 登录界面，仍由 Windows 验证用户输入的密码。首次开机尚未登录、切换到其他 Windows 用户、以及由目标临时批准的会话均不开放安全桌面。普通便携模式在被控端本地解锁后恢复画面。停用服务可由管理员执行 `Stop-Service RemoteXSecureDesktop` 和 `Set-Service RemoteXSecureDesktop -StartupType Disabled`。

本包未签名。随包提供微软 VC143 的应用本地运行库，其分发适用微软许可条款。其他组件与许可证见 App/licensing.md 和 App/Licenses。
