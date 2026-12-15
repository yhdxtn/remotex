# RemoteX 0.3.1 · Windows 与 Vue 管理后台

[管理后台](https://remotex.astrogate.online) 支持个人账号与登录会话管理、新建用户、调整角色、重置密码、用户下线、设备重命名、暂停或恢复、注销、授权撤销和查看当前连接。管理员可管理资源。远程桌面访问仍由目标设备主人决定。

## 登录后点击连接

1. 两台 Windows 电脑分别解压[便携包](docs/portable.md)并双击根目录 RemoteX.exe，或安装 MSI 版，然后登录账号。软件自动注册设备。使用同一账号时，列表会列出自己的设备。
2. 在被控端选中控制端，点击「信任设备」并核对 ID。跨账号时，先由控制端点击「复制本机 ID」，在被控端选中本机并点击「信任设备」，填入控制端 ID。此设置只做一次。
3. 控制端双击已获信任的设备，或选中后点击「连接桌面」。被控端保持登录，无需再次同意或输入 PIN。也可在同账号管理后台的「设备管理」点击「连接」，通过 Windows 的 remotex 协议唤起本机客户端。便携版需主动开启「网页唤起」才会注册协议，浏览器首次可能询问是否打开外部应用。
4. F11 切换全屏。点击被控端红色共享条可停止本次连接。「查看授权」可撤销已信任的设备。需要每次人工审批时，使用「逐次授权」。0.2.0 的旧授权保留逐次确认，升级后可由被控端改为信任。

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
