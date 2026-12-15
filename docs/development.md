# 开发和测试

## 服务端

~~~sh
cd server
go test ./...
go vet ./...
~~~

完整 API 测试需设置 REMOTEX_TEST_DATABASE_URL 和 REMOTEX_TEST_REDIS_URL。使用专用测试数据库和 Redis。测试建立临时 PostgreSQL schema，结束后删除；数据库迁移执行两次检查幂等。测试会创建独立设备在线键和短时限流键。

TestControlPlane 覆盖注册、真实登录、管理员权限、设备注册及心跳、跨账号共享、设备拒绝越权、目标审批、WebSocket、信令、文件分块传输、上传进度、冲突处理、令牌轮换和重放、撤销与注销。TestICEDataPaths 使用两个独立 ICE Agent，并验证直连和中继选定路径及双向随机负载的完整性。

## 管理后台

~~~sh
cd web
npm ci
npm run build
~~~

开发时运行 npm run dev，开发代理默认转发到本机 8080。生产镜像构建 Vue 静态文件，由 Caddy 提供页面与 API 入口。

## Windows

client/package-windows.ps1 会调用 CMake 构建、Qt 部署工具、客户端自检和 WiX。应用参数 --self-test 验证 Windows DPAPI 加解密往返和 Qt TLS 支持。真实安装后也可运行同一个参数。代码使用 Qt 6 Widgets 和 Qt Network。

## 双机验收

客户端依赖 Go 1.26.12、Qt 6.8.3、MSVC 2022 以及 package-windows.ps1 固定的 v23 依赖。常规 MSI 构建强制关闭 RX_WINDOWS_PROBE。下面只用于两台已获授权的专用 Windows 测试设备。

1. 各准备一个临时账号（邮箱域 example.test），调用登录、注册设备和授权接口，授予控制端 ID 到目标端的单向访问。两端工作目录分别创建 probe.json，字段为 email、password、credential、peer 和布尔值 host。peer 是对端设备 UUID。该文件仅用于实验，含测试机密，限制 ACL，测试后撤销临时设备、禁用临时账号并删除文件。
2. 用 cmake -S client -B build-probe -G Ninja -DRX_WINDOWS_PROBE=ON -DNATIVE=D:/native -DCMAKE_PREFIX_PATH=D:/Qt/6.8.3/msvc2022_64 -DCMAKE_BUILD_TYPE=Release 和 cmake --build build-probe 构建 Probe.exe。把它放入两台测试机各自的独立 MSI 解包镜像 bin 目录。以含 probe.json 的目录为当前目录，分别运行 bin/Probe.exe。测试驱动只对指定测试设备审批，显示全屏测试色块并播放测试音，匹配图像后向测试窗发送一次点击和 F15。不要在日常使用中的桌面运行。
3. 先验证正常路径。随后只在主机的独立测试副本中用 go build -tags rx_dropudp -o D:/lab/bin/rxlink.exe ./cmd/rxlink（工作目录 server）替换网络组件并重复。记录 probe.log 以及主机的 ice-fault.log。此开关丢弃直接 UDP 发送，保留默认的 ICE 候选选择过程，目标是观察 relay 和真实媒体。无需修改防火墙。测试后恢复 MSI 中的 rxlink.exe。
4. 双方退出码应为 0。查看日志中画面匹配、帧数、音频消费、鼠标和按键，核对管理后台的路径。原始记录见 docs/evidence。

0.3.0 可信设备联调可在专用被控端测试配置加入布尔字段 trusted=true。首次测试成功后改为 reuse=true，保持同一 Windows 用户和测试配置目录，在控制端设置 launch=true 即可验证重复登录后以单次网页票据发起串流。该模式测试票据签发、客户端解析和实际连接，不包含浏览器外部应用打开提示。
