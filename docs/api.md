# API

除健康检查、账号或接收设备注册、登录和刷新外，接口使用 HTTP Authorization 的 Bearer 凭证。账号 Access Token 调用用户与后台 API。设备凭证调用自己的心跳、审批、信令及文件 API。客户端和服务端采用 UTC 时间。

| 方法与路径 | 输入与结果 |
|---|---|
| GET /api/health | 检查 PostgreSQL 和 Redis 是否可用 |
| POST /api/auth/register | email、password。须启用公开注册 |
| POST /api/auth/login | email、password。返回 Access、Refresh、用户 ID 和管理员标记 |
| POST /api/auth/refresh | refresh_token。轮换 Access 和 Refresh |
| POST /api/auth/logout | 撤销账号会话 |
| POST /api/auth/password | current、new。修改密码并撤销账号的登录会话 |
| POST /api/receivers | 免登录提交 name、os、version，返回本机 id 和 credential。每个 IP 每小时最多 20 次 |
| POST /api/devices | 登录后提交 name、os、version，附带可选 receiver 设备凭证将免登录设备绑定到本账号并保留设备码。返回 id 和 credential |
| GET /api/devices?source=ID | 列出自有设备和授权给指定自有来源设备的对方设备 |
| PUT 或 DELETE /api/devices/{target}/grants/{source} | 目标设备所有者允许或撤销某一台来源设备 |
| DELETE /api/devices/{id} | 注销设备并撤销其授权和凭证 |
| POST /api/devices/self/heartbeat | 提交 version 和 paused。返回本机 id 和 9 位 code。接收开启时 Redis TTL 45 秒 |
| POST /api/devices/self/pause | 立即撤下接收在线标识，终止本机收到的待处理和已授权连接 |
| DELETE /api/devices/self/trust/{source} | 目标设备撤销入站授权并结束相应连接 |
| GET /api/devices/self/events | 当前设备最近的连接请求与审批 |
| WSS /api/devices/self/watch | 当前设备的审批列表快照，变化时发 JSON 数组。连接最多 2 分钟，客户端可重连 |
| POST /api/connections | Bearer 设备凭证及 X-RemoteX-Access 登录令牌须属于同一用户。提交已授权设备的 target 或 9 位 code 二者之一，生成有效期 90 秒的 pending 请求。注销控制账号会话会结束关联的请求和连接 |
| PATCH /api/connections/{id} | state 为 approved、denied 或 ended。目标设备可以审批；双方可结束 |
| POST /api/connections/{id}/signals | type 为 offer、answer 或 candidate，value 为信令字符串 |
| GET /api/connections/{id}/signals?after=N | 读取对端信令，after 是消息 ID 游标 |
| GET /api/connections/{id}/link | 获批双方凭设备令牌读取角色、截止时间、STUN 与临时 TURN 参数 |
| POST /api/connections/{id}/statistics | 仅获批目标端上报 local、remote、rtt（微秒）、sent、received（字节）、kbps、lost、packets。后台 snapshot 的 connections[].stats 保存最后一次结果 |
| POST /api/connections/{id}/files | name、size 创建单文件任务，返回 ID 和 chunk_size |
| GET /api/connections/{id}/files | 已批准会话的文件任务 |
| GET /api/connections/{id}/files/{file} | 文件状态及已存储块的 SHA-256 |
| PUT /api/connections/{id}/files/{file}/chunks/{index} | 发送 1 MiB 的二进制数据块及 X-Chunk-SHA256，最后一块可以更小 |
| GET /api/connections/{id}/files/{file}/chunks/{index} | 下载完成任务的文件块及 X-Chunk-SHA256 |
| DELETE /api/connections/{id}/files/{file} | 取消任务并删除文件块 |
| GET /api/admin/snapshot | 管理员读取数据库指标、用户、设备、审批和审计 |
| PATCH /api/admin/users/{id} | enabled 控制其他用户是否启用 |
| DELETE /api/admin/connections/{id} | 管理员终止连接授权 |

pending 请求有效期 90 秒，转为 approved 后允许 15 分钟的串流、信令和文件操作。expired 在读取时根据 UTC 过期时间推导。每个文件块可重试，相同块内容返回成功；同一块索引填入不同内容返回 409。文件块默认在 PostgreSQL 存储，任务创建 24 小时后由 API 后台回收。错误响应使用 error 字段并随 HTTP 状态返回。


## 0.3.0 账号、设备与可信连接

账号字段 email 兼容邮箱和用户名。授权接口沿用 Bearer 令牌，设备令牌与登录令牌分别校验。

| 接口 | 访问范围和请求 |
|---|---|
| GET /api/auth/sessions | 当前账号有效登录会话 |
| DELETE /api/auth/sessions/{id} | 注销本人的其他登录 |
| POST /api/admin/users | 管理员创建用户，字段 email、password、role（user 或 admin） |
| POST /api/admin/users/{id}/password | 重置普通用户密码，字段 password |
| POST /api/admin/users/{id}/role | 切换其他账号角色，字段 role |
| POST /api/admin/users/{id}/logout | 注销其他账号所有登录并结束连接，传空 JSON 对象 |
| PATCH /api/admin/devices/{id} | 修改 name 或 enabled，两者一次仅传一项。注销后不能恢复原设备密钥 |
| GET /api/devices/self/grants | 被控端用设备令牌查看入站授权 |
| PUT /api/devices/self/trust/{source} | 被控端用本机设备令牌信任指定来源，返回 trust_id，须存入 DPAPI |
| POST /api/devices/{id}/launch | 用户登录令牌签发 45 秒单次连接票据 |
| POST /api/devices/self/launch | 本地控制端用设备令牌兑换 ticket，成功后由客户端调用原有连接接口 |

对待处理的可信连接，被控端在 PATCH /api/connections/{id} 中携带 state=approved 和 trust_id。服务端再次核对目标设备令牌、设备对、信任标识与待处理状态。撤销授权会移除信任标识并结束连接。管理员可以撤销授权，不能以管理权限直接为其他设备建立信任。
