# API

除健康检查、注册、登录和刷新外，接口使用 HTTP Authorization 的 Bearer 凭证。账号 Access Token 调用用户与后台 API。设备凭证调用自己的心跳、审批、信令及文件 API。客户端和服务端采用 UTC 时间。

| 方法与路径 | 输入与结果 |
|---|---|
| GET /api/health | 检查 PostgreSQL 和 Redis 是否可用 |
| POST /api/auth/register | email、password。须启用公开注册 |
| POST /api/auth/login | email、password。返回 Access、Refresh、用户 ID 和管理员标记 |
| POST /api/auth/refresh | refresh_token。轮换 Access 和 Refresh |
| POST /api/auth/logout | 撤销账号会话 |
| POST /api/auth/password | current、new。修改密码并撤销账号的登录会话 |
| POST /api/devices | name、os、version，返回新设备 ID 与一次性返回的设备凭证 |
| GET /api/devices?source=ID | 列出自有设备和授权给指定自有来源设备的对方设备 |
| PUT 或 DELETE /api/devices/{target}/grants/{source} | 目标设备所有者允许或撤销某一台来源设备 |
| DELETE /api/devices/{id} | 注销设备并撤销其授权和凭证 |
| POST /api/devices/self/heartbeat | 设备保活，Redis TTL 45 秒 |
| GET /api/devices/self/events | 当前设备最近的连接请求与审批 |
| WSS /api/devices/self/watch | 当前设备的审批列表快照，变化时发 JSON 数组。连接最多 2 分钟，客户端可重连 |
| POST /api/connections | target 为目标设备 ID，生成 pending 请求 |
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
| PATCH /api/admin/users/{id} | enabled 控制普通用户是否启用 |
| DELETE /api/admin/connections/{id} | 管理员终止连接授权 |

pending 请求有效期 90 秒，转为 approved 后允许 15 分钟的串流、信令和文件操作。expired 在读取时根据 UTC 过期时间推导。每个文件块可重试，相同块内容返回成功；同一块索引填入不同内容返回 409。文件块默认在 PostgreSQL 存储，任务创建 24 小时后由 API 后台回收。错误响应使用 error 字段并随 HTTP 状态返回。

