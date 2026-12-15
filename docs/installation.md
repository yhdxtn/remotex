# 自托管部署与 Windows 安装

## 已部署站点

访问 [管理后台](https://remotex.astrogate.online) 和 [服务健康检查](https://remotex.astrogate.online/api/health)。本次实际部署目录为 /opt/remotex，站点文件在 /var/www/remotex。已启用宿主 Nginx、Certbot 和独立 Compose 项目。使用 deploy/compose.nginx.yml 作为服务器 compose.yml，配套 deploy/Dockerfile.binary、turnserver.conf、init-database.sql 和 Go Linux amd64 构建的 remotex-api。Nginx 配置见 deploy/remotex.nginx，证书的 webroot 是 /var/www/remotex-acme，续期后执行 deploy/scripts/renew-remotex.sh。TCP/UDP 53479 供 STUN 和 TURN 入口，UDP 49160–49200 供中继分配。宿主已运行其他站点，只更新 RemoteX 对应目录。以下默认 Caddy 部署适用于新服务器。

首次部署时按下文创建管理员。建议使用普通账号进行日常共享。管理员无需打开公开注册，可在服务器 Bash 终端中执行以下命令创建用户，将邮箱换成自己的地址。每个用户只需创建一次。

~~~bash
cd /opt/remotex
read -rs -p '输入用户密码（至少 12 字节）' rx_password
printf '\n'
printf '%s\n' "$rx_password" | docker compose exec -T api /remotex create-user user@example.com
unset rx_password
~~~

## 新服务器部署

准备一台安装 Docker Engine 和 Compose v2 的 Linux 服务器，确认域名 remotex.astrogate.online 指向该服务器公网地址，开放 TCP 80 和 443。Caddy 根据域名自动申请 HTTPS 证书。反向代理和 API 在同一网络命名空间内，只有代理的端口映射到宿主机。PostgreSQL、Redis 和 API 端口供内部使用。

将源码放到服务器上。在仓库根目录执行：

~~~sh
sh deploy/scripts/init-env.sh remotex.astrogate.online
sh deploy/scripts/start.sh
docker compose ps
~~~

初始化命令会生成随机数据库密码与 TURN 密钥，并拒绝覆盖现有 .env。以下命令从终端秘密读取首个管理员密码，密码不经过命令行参数。使用至少 12 个字节的密码，将邮箱换成自己的实际地址。

~~~bash
read -rs -p '首个管理员密码: ' rx_password; printf '\n'
printf '%s\n' "$rx_password" | docker compose exec -T api remotex create-admin admin@example.com
unset rx_password
~~~

打开 https://remotex.astrogate.online 并用管理员邮箱登录。访问 /api/health 可以检查 API、PostgreSQL 和 Redis。

默认关闭公开注册。需要允许两位测试者自行注册时，将 .env 中的 OPEN_REGISTRATION 设置为 true，执行 docker compose up -d --wait，然后分别提交注册：

~~~sh
curl --request POST 'https://remotex.astrogate.online/api/auth/register' \
  --header 'Content-Type: application/json' \
  --data-binary @account.json
~~~

account.json 的字段为 email、password。该文件包含密码，限制文件权限，注册完成后清理；桌面客户端输入密码登录。可在注册完成后关闭公开注册。联系服务器管理员管理新账号。

## Windows

客户端在 Windows 11 x64 上构建，目标为 Windows 10/11 x64。构建用 Qt 6.8.3 MSVC 2022 x64、Visual Studio 2022 C++ Desktop 工具链、CMake 3.25+、Ninja、PowerShell 7、Go 1.26.12 和 WiX 4。终端需继承 MSVC x64 开发环境。打包脚本自动下载并校验固定版本的 Moonlight 依赖和 Sunshine。也可用 -NativeArchive 和 -SunshineArchive 传入已下载的对应 ZIP。

~~~powershell
pwsh -File client/package-windows.ps1 -QtPrefix D:/Qt/6.8.3/msvc2022_64 -WorkingDirectory D:/rx-build -OutputFile D:/Rx-Windows-x64.msi
~~~

需要 Microsoft Visual C++ 2015–2022 x64 Redistributable。安装 MSI 后通过开始菜单的 RemoteX 启动，或打开 %LOCALAPPDATA%\RemoteX\bin\RemoteX.exe。签名证书和安装发布由部署方提供。[微软运行库下载](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist)

## 设备共享、审批和文件

1. 两台 Windows 电脑各登录一个账号。首次登录为当前 Windows 用户自动注册当前设备。
2. 发起方点击「复制本机 ID」并将 ID 发给接收方。接收方在自己的客户端点「添加授权」，填写来源设备 ID。
3. 发起方双击对方设备或选中后点「连接桌面」。被控端选中待审批请求并同意，检查来源 ID 后再次确认。保持两端客户端打开。首轮编码器初始化可能耗时数十秒。画面出现后用 F11 切换全屏。被控端可随时点红色停止按钮，控制端可关闭远程窗口。反向授权需要交换角色并重复操作。
4. 任一方选中这条已批准请求并打开「文件传输」，主动选择本地文件发送。另一方刷新文件列表并选择保存在本机的位置。传输经过 HTTPS 服务端。单文件上限 512 MiB，每条批准窗口最长 15 分钟。中断后可使用同一任务和同一原始文件继续上传。
5. 目标设备撤销授权后，已有会话的后续信令和文件请求会停止。账号禁用和设备注销可以在后台完成。

## 数据与更新

启动时自动应用嵌入迁移。也可手工运行 docker compose run --rm api migrate。日志通过 docker compose logs -f api edge 收集，部署方可用 Docker 日志选项配置轮转。

~~~sh
sh deploy/scripts/backup.sh /srv/backups/remotex.dump
sh deploy/scripts/update.sh
sh deploy/scripts/restore.sh /srv/backups/remotex.dump --replace
~~~

恢复会替换当前业务数据，并清空专用 Redis 的在线状态。恢复前另存当前数据库。备份包含密码哈希、审批和文件数据，保存于受限目录。恢复脚本采用单事务，恢复失败时应用保持停止，便于检查错误后重试。生产恢复后应检查账号、设备授权、域名和系统健康。

新服务器使用根目录 Compose 时，在 .env 中设置 TURN_EXTERNAL_IP 为公网 IPv4，配置 STUN_URI=stun:你的域名:3478 和 TURN_URI=turn:你的域名:3478?transport=tcp，保留生成的 TURN_SECRET，并设置 COMPOSE_PROFILES=turn。开放 TCP/UDP 3478 和 UDP 49160–49200，运行 docker compose up -d --wait。若云服务做了 1:1 NAT，建议参照 deploy/compose.nginx.yml 的 host 网络和外网/内网 IP 映射。本次双机实测使用后者，入口为 53479。

