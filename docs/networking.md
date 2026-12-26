# GameStream 与 ICE/TURN

## 源码研究

| 层 | 上游实现和集成影响 |
|---|---|
| 设备发现、应用和配对 | Sunshine 的 nvhttp 和 confighttp，Moonlight Qt 的 NvHTTP 和 NvPairingManager。Moonlight 通过 Common C 配对状态机生成请求，使用 PIN 和客户端密钥做挑战应答，并在成功后保存主机证书。Sunshine 配置端点可以精确批准对应 pairing_id。 |
| 会话启动 | Sunshine 的 HTTPS 应用目录、launch/resume 和 RTSP 建立分别走不同连接。Sunshine 返回 sessionUrl0，Moonlight Common C 使用独立 TCP 或兼容模式完成 RTSP 协商。 |
| 音视频与输入 | Common C 的 AudioStream、VideoStream、ControlStream 分别持有 UDP 或 ENet 套接字，处理 RTP、纠错、加密及控制。InputStream 处理键鼠输入。上游编码器、解码器及线程控制应由原模块保有。 |
| 显示与恢复 | Sunshine Windows 的捕获实现有 Desktop Duplication 和 Windows Graphics Capture 分支，显示变化受配置和当前交互用户会话影响。Moonlight Common C 提供连接终止回调，上层需要协调新的路径、配对有效性与重新发起会话。 |

源码入口：

- [Sunshine GameStream 服务](https://github.com/LizardByte/Sunshine/blob/10177802d16b2d97aadfaaa90717232412ebe4d3/src/nvhttp.cpp) · [配置端配对](https://github.com/LizardByte/Sunshine/blob/10177802d16b2d97aadfaaa90717232412ebe4d3/src/confighttp.cpp)
- [Moonlight Qt 配对管理](https://github.com/moonlight-stream/moonlight-qt/blob/127e1d24eafaa192054fe326f1a5211cb0e5c19d/app/backend/nvpairingmanager.cpp)
- [Moonlight Common C 源码](https://github.com/moonlight-stream/moonlight-common-c/tree/31e90a8afe4f2572db7437c15c725bee5d5c3d7f/src)
- [ICE RFC 8445](https://www.rfc-editor.org/rfc/rfc8445) · [TURN RFC 8656](https://www.rfc-editor.org/rfc/rfc8656)

## 已实现的验证

server/transport 使用 Pion ICE 收集地址、交换 ICE 凭据、连接和读取实际被选候选对。测试将真实 UDP 包发往对端。含 host 与 relay 候选的测试选择 host↔host。只允许 relay 候选的测试通过本机 Pion TURN 分配中继，实际选择 relay↔relay。程序依据 ICE 候选类型判断中继。通过 REMOTEX_TEST_TURN_URI、REMOTEX_TEST_TURN_USER 和 REMOTEX_TEST_TURN_PASSWORD 可以改用自有 TURN 服务运行相同测试。启动 coturn 配置前设置 TURN_EXTERNAL_IP 和 TURN_SECRET，再执行 docker compose --profile turn up -d coturn。测试两端须能直接访问 coturn 公告的分配地址和 UDP 49160–49200。

## Windows 端连接过程

1. 用户登录、设备心跳和持久授权独立校验。来源端申请后，目标端核对已保存的信任标识并自动确认，普通授权则要求本次同意。两个设备从获批会话的 link 接口获取过期时间和临时 TURN 凭证。rxlink 每 2 秒检查授权。读取 link 和信令时，超时或响应意外截断可以在原有 6 秒总期限内重试一次。拒绝授权、校验证书失败、到期或第二次读取失败均终止会话。写入操作不重放。
2. 双方用 HTTPS 信令交换 Pion ICE 凭据、候选和临时证书的 SHA-256 指纹。两端确认支持增量候选时，先交换已有地址并开始连通性检查，同时补发后续 STUN 和 TURN 候选。和旧版对接时仍发送完整候选列表。每个方向合计最多 64 个候选。优先 UDP 直连，受限时使用服务器下发的 TURN。当前生产地址为 stun:remotex.astrogate.online:53479 和 turn:remotex.astrogate.online:53479?transport=tcp，客户端与 coturn 之间使用 TCP，中继分配使用 UDP。正式测试的直接候选和中继候选同时存在。
3. QUIC 使用 TLS 1.3、双方临时证书和固定指纹。双方用 TLS exporter 和会话 ID 独立导出一次性配对码。配对码不经过信令，主机端用 Sunshine 的标准输入配对，控制端调用 LiNextPairingStep 完成挑战应答和证书固定。平台受信任，若信令服务器本身失陷，指纹交换的安全保证也受影响。
4. Windows 被控端通过会话授权后，将创建密钥、写配置和启动 Sunshine 与网络协商并行执行。QUIC 身份验证通过后才能向本次进程提交配对码。主机每次使用独立临时状态，限制在 127.0.0.1，关掉 UPnP，强制串流加密。Windows Job 在桥接进程退出时结束引擎。为了避免转发无关服务，发现关键 TCP 端口已被占用会停止启动。控制侧监听 127.0.0.2，TCP 47989/47984/48010 分别通过 QUIC Stream 传递。UDP 47998/47999/48000 使用带通道和序号的 QUIC Datagram，按最大 1100 字节分片并在远端重组。未转发 Sunshine 管理端口。
5. 客户端只启动 Desktop。0.4.7 按连接前选定的画质请求 H.264 串流。「清晰 2K」上限为 2560 × 1440、60 FPS、30 Mbps，「流畅 60 帧」为 1920 × 1080、60 FPS、12 Mbps，「电竞 120 帧」为 1920 × 1080、120 FPS、28 Mbps。实际帧率和码率随画面内容、两端性能及网络状况变化。FFmpeg 解码视频，Qt 绘制画面，SDL 播放 Opus 解码后的立体声音频。Moonlight Common C 回传键鼠输入，默认使用桌面绝对坐标，按 F7 可切换到 Windows Raw Input 相对位移模式。
6. 管理页读取主机上报的最新候选对和 QUIC 统计。只要任一候选为 relay 即为 TURN。丢包率取发送方向累计丢包数除以累计包数，发送速率按两次采样字节差计算，包含 QUIC 重传，不含外层 TCP/UDP 和 IP 头。RTT 取 QUIC 平滑值。已结束会话保留最后一次结果。未经上报的记录显示「未上报」。这类遥测依赖客户端诚实上报。

测试覆盖建连时无法直连的自动回退。已建立连接因切网中断后仍需重新请求和审批。普通便携模式需要已解锁的 Windows 交互桌面。已登录的物理控制台锁屏后，受信任设备访问 Windows 登录界面的条件见[锁屏连接说明](portable.md#windows-锁屏连接)。

## 0.4.7 的网络与画质调整

- 默认平台仅在 HTTPS 标准端口提供备用入口 1.14.93.149。Qt 通过独立连接池连接，系统 DNS 异步刷新，启动时可使用备用地址，TLS 校验和 HTTP Host 保留 remotex.astrogate.online。rxlink 只在首次直连平台时遇到解析超时或失败才尝试备用地址，取得连接后再发送请求，不重复发起授权。自托管域名走原有解析流程。默认域名换 IP 后需同步修改 client/platformroute.h 与 server/cmd/rxlink/platform.go 中的备用地址。
- 若平台直接连接且证书验证通过，复用已连接的 IPv4 地址解析平台同域的普通 STUN/TURN。代理、其他主机、stuns 和 turns 沿用原地址。
- Windows 的 NVENC 使用 P3 和空间自适应量化。静止桌面的最小刷新目标为 8 FPS，活动画面仍由协商帧率、采集和实际带宽决定。测试记录不以静态重复帧代表运动性能。
- 四个及以上逻辑处理器在 60 FPS 起用独立色彩转换线程。转换与显示各保留最新待处理帧，避免等待队列积累。每个档位均监测收包和解码进度，收包但解码停滞时补请求关键帧，随后限频。连续 3 秒没有新画面时暂停输入并显示恢复提示，恢复视频后自动解除。

## 控制端性能面板

两端通过信令声明测速能力。双方均支持时，rxlink 在已认证的 QUIC 连接上测量主机到控制端的有效吞吐量，每次最多发送 512 KiB，窗口 650 ms，与 Sunshine 启动并行。控制端用估算值的 60% 作为本次 GameStream 码率预算，最低请求 700 kbps，最高为对应画质档的上限。未协商测速能力的旧端使用原档位参数。已协商但测速失败时将码率保守限制到 1800 kbps，不将该上限作为实测下行速度显示。测速仅在建立连接时进行，运行中的速率以实际收包为准。

预算低于 9 Mbps 时，电竞档最高请求 60 FPS。低于 2.1 Mbps 时流畅、电竞档降至 720p 等量像素。低于 1.3 Mbps 时三档均最多请求 30 FPS。两端已知的刷新率均限制请求帧率。低于 4 Mbps 时请求 576 字节的视频包，降低每帧至少两个纠错包带来的固定开销。其他情况请求 1072 字节。Sunshine 还会为音频、纠错和控制流量分配预算。

按 F8 切换性能面板（HUD）。开启后每秒采样一次。解码帧率统计 FFmpeg 输出的帧，绘制帧率统计 Qt 实际绘制的新画面。界面忙时只保留最新待绘制帧，因此两者可能不同。「入队到绘制」统计已绘制帧从进入 Moonlight 解码队列到 Qt 完成绘制的平均耗时。

面板的 RTT 取自 Moonlight Common C 的往返时延估计，视频接收速率由 RTP 视频接收字节增量计算。管理页使用 QUIC 层统计，两处指标的采样范围不同。
