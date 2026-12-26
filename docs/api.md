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
| GET /api/devices/self/events | 当前设备最近 80 条连接请求与审批，按创建时间倒序 |
| GET /api/devices/self/changes | 等待连接变化通知，最多 6 秒。收到通知后重新读取 events |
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
| GET /api/admin/settings | 管理员读取注册、连接策略与当前版本号 |
| PUT /api/admin/settings | 管理员按版本号更新策略，成功返回 204 |
| GET /api/admin/snapshot | 管理员读取全局指标和用户、设备、连接、授权、审计列表，支持按栏目分页搜索 |
| PATCH /api/admin/users/{id} | enabled 控制其他用户是否启用 |
| DELETE /api/admin/connections/{id} | 管理员终止连接授权 |

pending 请求有效期 90 秒。转为 approved 后，串流、信令和文件操作的有效期由批准时的 `minutes` 决定，默认 15 分钟。expired 在读取时根据 UTC 过期时间推导。每个文件块可重试，重复提交相同内容返回成功，同一块索引填入不同内容返回 409。文件块默认在 PostgreSQL 存储，任务创建 24 小时后由 API 后台回收。错误响应使用 `error` 字段并随 HTTP 状态返回。

同一对设备已有待审批请求或活跃连接时，重试返回 409（request_already_open）。异常退出后，若最后一次被控端统计已超过 30 秒，或没有统计且审批记录超过两分钟，原控制设备可重新发起请求。服务端在创建新请求的事务里结束旧连接并记录 connection.stale_ended。新请求仍为 pending，需重新经过接收端的本次许可或有效的受信任设备策略。未找到审批记录时仅按会话原过期时间回收。

## 设备连接变化通知

用设备凭证请求 `GET /api/devices/self/changes`，无需传设备 ID 或游标。每台设备在每个 API 进程内同时只能有一个等待请求。客户端与反向代理的超时应大于 6 秒。

| HTTP 结果 | 客户端处理 |
|---|---|
| 200 `{"changed":true}` | 立即用设备凭证读取 `GET /api/devices/self/events`，按最新状态更新界面，再继续等待 |
| 204 空响应 | 6 秒内没有收到通知，可继续等待 |
| 401 `device_authentication_required` | 检查设备凭证，停止用无效凭证循环请求 |
| 429 `already_waiting` | 保留已有等待，避免并发重试 |

创建连接请求、批准、拒绝或结束连接的事务提交后，处理该请求的进程唤醒正在等待的双方。通知不包含审批结论，也不授予权限。通知不会持久化或跨进程转发。客户端须在启动、重连后和运行期间定期读取 `events`，覆盖错过通知、会话过期和管理员终止等情况。旧服务端返回 404 或 405 时仍可轮询 `events`。

## 管理员设置

升级时按顺序应用迁移，包括 `007_admin_pages.sql` 和 `008_access_settings.sql`。设置和快照接口均使用管理员账号的 Access Token。

先读取 `GET /api/admin/settings`。保存时向 `PUT /api/admin/settings` 提交完整 JSON 对象，包含下表前五项，省略只读字段 `allow_registration`。

| 字段 | 类型和约束 | 含义 |
|---|---|---|
| `registration` | 布尔值 | 是否开放公开账号注册。仅当服务端允许且后台打开时生效，不影响管理员创建账号 |
| `connections` | 布尔值 | 是否允许新请求及批准待处理请求，默认开启 |
| `minutes` | 整数 1–15 | 批准后的有效分钟数，默认 15 |
| `limit` | 整数 0–10000 | 全平台未过期的已批准连接数上限，默认 0 表示不限 |
| `revision` | 正整数 | 使用上一次 GET 返回的版本号 |
| `allow_registration` | 布尔值，只读 | 服务端环境变量 `OPEN_REGISTRATION=true` 时为真 |

保存成功返回 204，版本号递增并记录 `settings.updated`。收到 409 `settings_changed` 时重新读取并核对其他管理员的改动。缺少必填项、值超出范围或服务端不允许公开注册时尝试开启，返回 400 `invalid_settings`。传入未知字段返回 400 `invalid_json`。

暂停新连接时，创建请求和批准待处理请求均返回 409 `connections_paused`，仍可拒绝或结束连接。服务端在批准时检查并发数，已批准但还未串流的连接也占用名额，达到上限返回 409 `capacity_reached`。策略变更不追溯调整已经批准的连接。

## 管理员快照

用 `GET /api/admin/snapshot?section=connections&state=live&page=1&page_size=20` 读取当前待处理及已批准连接的第一页。响应包含全局 `totals`、以栏目名命名的数组（此处为 `connections`）、筛选后记录数 `total`、`page` 和 `page_size`。页码超过最后一页时返回空数组并保留实际记录数。

| 参数 | 取值与约束 |
|---|---|
| `section` | `users`、`devices`、`connections`、`grants` 或 `audit`。分页和筛选时必填 |
| `page` | 1–10000000，默认 1 |
| `page_size` | 1–100，默认 10 |
| `q` | 去除首尾空白后最多 256 个 UTF-8 字节，不含空字符。忽略大小写，按字面子串搜索，9 位设备码可带空格 |
| `state` | 仅适用于 `connections`，支持 `pending`、`approved`、`denied`、`ended`、`expired`。`live` 合并未过期的 pending 和 approved，不能据此判断画面是否已传输 |

用户可按 ID、账号搜索。设备可按 ID、设备码、名称、所属用户 ID 或账号、系统和版本搜索。连接和授权支持搜索两端设备的 ID、名称、设备码及账号，连接还可搜连接 ID 与状态。审计支持搜索记录 ID、用户 ID、事件、对象和操作账号。无效筛选返回 400 `invalid_filter`。

不传查询参数时兼容旧控制台，返回 `totals` 和全部五个栏目，不含分页字段。`users`、`devices`、`connections`、`grants`、`audit` 分别最多返回 250、500、150、1000、250 条。

**全局指标**不随搜索或分页变化，`totals` 内的字段名区分大小写。

- `Users`、`Devices`、`Grants` 统计用户、设备、设备授权总数。`OnlineDevices` 要求设备有凭证、已有心跳、未被禁用、所属账号有效（如有），且 Redis 在线标记仍有效。`OnlineUsers` 按这些设备的所属账号去重，免登录接收设备仅计入设备数。
- `Pending` 和 `Approved` 只统计未过期的对应连接。`P2P` 和 `TURN` 只统计过去 10 秒内有链路样本的已批准有效连接，任一端候选类型为 `relay` 即计入 TURN，否则计入 P2P。
- `connections[].stats` 是最近一次链路上报，无样本时为 `null`。可查看 `local_type`、`remote_type`、`rtt_us`（微秒）、`kbps`、`sent`、`received`（字节）、`lost`、`packets` 和 `measured_at`。`Sent` 和 `Received` 汇总全部连接最后一次上报的累计字节，包含历史连接。

## 账号、设备与可信连接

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
