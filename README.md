# RemoteX 0.2.0 · Windows 双机联调版

平台地址为 [remotex.astrogate.online](https://remotex.astrogate.online)。登录后自动注册设备。首次共享时，控制端复制本机 ID，被控端在「添加授权」中填写此 ID。随后控制端双击已授权设备或点「连接桌面」。被控端选中请求，点击「同意」并确认共享范围。客户端自动协商网络、完成 GameStream 配对并打开画面。F11 切换全屏，点击红色共享条立即停止。

本版集成 Moonlight Common C 源码和独立 Sunshine 引擎，支持 H.264 720p、键鼠、立体声音频、审批后文件分块交换。P2P 和公网 coturn 回退均有双机串流记录。详见[实测与限制](docs/verification.md)。公开注册默认关闭。管理员初始化及普通账号创建见[部署说明](docs/installation.md)。

尚未验收跨运营商实网、已建链路中途迁移、全新系统安装及长期运行。无人值守、Windows 服务自启动、多屏切换、双向剪贴板和签名自动更新仍待开发。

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
