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

1. 用户登录、设备心跳和持久授权独立校验。来源端申请后，目标端核对已保存的信任标识并自动确认，普通授权则要求本次同意。两个设备从获批会话的 link 接口获取过期时间和临时 TURN 凭证。rxlink 每 2 秒检查授权，失败时停止连接。
2. 双方用 HTTPS 信令交换 Pion ICE 凭据、候选和临时证书的 SHA-256 指纹。优先 UDP 直连，受限时使用服务器下发的 TURN。当前生产地址为 stun:remotex.astrogate.online:53479 和 turn:remotex.astrogate.online:53479?transport=tcp，客户端与 coturn 之间使用 TCP，中继分配使用 UDP。正式测试的直接候选和中继候选同时存在。
3. QUIC 使用 TLS 1.3、双方临时证书和固定指纹。双方用 TLS exporter 和会话 ID 独立导出一次性配对码。配对码不经过信令，主机端用 Sunshine 的标准输入配对，控制端调用 LiNextPairingStep 完成挑战应答和证书固定。平台受信任，若信令服务器本身失陷，指纹交换的安全保证也受影响。
4. 主机每次使用独立临时状态，限制在 127.0.0.1，关掉 UPnP，强制串流加密。Windows Job 在桥接进程退出时结束引擎。为了避免转发无关服务，发现关键 TCP 端口已被占用会停止启动。控制侧监听 127.0.0.2，TCP 47989/47984/48010 分别通过 QUIC Stream 传递。UDP 47998/47999/48000 使用带通道和序号的 QUIC Datagram，按最大 1100 字节分片并在远端重组。未转发 Sunshine 管理端口。
5. 客户端只启动 Desktop。目标参数为 H.264 1280×720、30 FPS、6500 kbps，实际帧率和编码速率随画面变化。Qt 使用 FFmpeg 解码显示，Opus 解码后交给 SDL 播放。键鼠由 Moonlight Common C 输入接口回传。
6. 管理页读取主机上报的最新候选对和 QUIC 统计。只要任一候选为 relay 即为 TURN。丢包率取发送方向累计丢包数除以累计包数，发送速率按两次采样字节差计算，包含 QUIC 重传，不含外层 TCP/UDP 和 IP 头。RTT 取 QUIC 平滑值。已结束会话保留最后一次结果。未经上报的记录显示「未上报」。这类遥测依赖客户端诚实上报。

测试覆盖建连时无法直连的自动回退。已建立连接因切网中断后仍需重新请求和审批。当前用户交互桌面必须可用，不能控制 Windows 登录页或安全桌面。
