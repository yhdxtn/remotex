# RemoteX 0.4.0 · Windows 与 Vue 管理后台

[管理后台](https://remotex.astrogate.online) 支持个人账号与登录会话管理、新建用户、调整角色、重置密码、用户下线、设备重命名、暂停或恢复、注销、授权撤销和查看当前连接。管理员可管理资源。远程桌面访问仍由目标设备主人决定。

## 同一个客户端收发连接

1. 两台 Windows 电脑分别解压同一个[便携包](docs/portable.md)并双击根目录 RemoteX.exe，或安装 MSI 版。接收方打开软件即可看到本机 9 位设备码，保持窗口运行即可接收请求。
2. 发起方在右侧登录，输入对方的设备码并点击「连接」。接收方核对请求中的账号、设备名和设备码，选择「拒绝」「仅本次允许」或「允许并信任」。
3. 信任后，发起方可在设备列表中双击对方设备，或选中后点击「连接桌面」。同一账号也可通过管理后台唤起已登录的 Windows 客户端。便携版需先开启「网页唤起」。
4. F11 切换全屏。点击红色共享条可停止本次连接。「授权管理」可撤销信任。退出控制账号后，本机仍可接收连接。要停止接收，请点击「暂停接收」或关闭软件。

0.4.0 服务端要求控制方同时提供登录会话和本机设备凭证。升级时先部署服务端，再更新两端客户端。便携版保留原 Data 目录。首次登录会绑定当前免登录接收设备，切换账号时使用各账号独立的设备凭证。

本版集成 Moonlight Common C 源码和独立 Sunshine 引擎，支持 H.264 720p、键鼠、立体声音频、审批后文件分块交换。P2P 和公网 coturn 回退均有双机串流记录。详见[实测与限制](docs/verification.md)。公开注册默认关闭。管理员初始化及普通账号创建见[部署说明](docs/installation.md)。

尚未验收跨运营商实网、已建链路中途迁移、全新系统安装及长期运行。系统登录前的无人值守、Windows 服务自启动、多屏切换、双向剪贴板和签名自动更新仍待开发。

| 目录 | 内容 |
|---|---|
| server | Go API、PostgreSQL 迁移、Redis 在线状态、WebSocket、文件块 API、ICE 组件及测试 |
| web | Vue 3、TypeScript、Element Plus 管理后台 |
| client | Windows Qt 6 桌面客户端、DPAPI 和 WiX 构建 |
| deploy | HTTPS 代理、coturn 示例、启动、备份和恢复脚本 |
| docs | 部署、接口、协议、安全和许可证 |

- [首次部署、安装和操作](docs/installation.md)
- [开发与测试](docs/development.md)
- [接口和状态](docs/api.md)
- [GameStream 与 ICE/TURN 调研](docs/networking.md)
- [安全边界](docs/security.md)
- [开源和对应源码](docs/licensing.md)

- [已运行的验证](docs/verification.md)
