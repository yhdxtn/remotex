# 自托管部署与 Windows 安装

## 已部署站点

访问 [管理后台](https://remotex.astrogate.online) 和 [服务健康检查](https://remotex.astrogate.online/api/health)。本次实际部署目录为 /opt/remotex，站点文件在 /var/www/remotex。已启用宿主 Nginx、Certbot 和独立 Compose 项目。使用 deploy/compose.nginx.yml 作为服务器 compose.yml，配套 deploy/Dockerfile.binary、turnserver.conf、init-database.sql 和 Go Linux amd64 构建的 remotex-api。Nginx 配置见 deploy/remotex.nginx，证书的 webroot 是 /var/www/remotex-acme，续期后执行 deploy/scripts/renew-remotex.sh。TCP/UDP 53479 供 STUN 和 TURN 入口，UDP 49160–49200 供中继分配。宿主已运行其他站点，只更新 RemoteX 对应目录。以下默认 Caddy 部署适用于新服务器。

首次部署时按下文创建管理员。建议使用普通账号进行日常共享。管理员可直接在「用户管理」中点击「新增用户」。账号支持邮箱或 3 至 64 位字母、数字、下划线、连字符和点，首字符须为字母或数字。密码为 12 至 128 字节。也可以在服务器 Bash 终端中使用以下命令。每个用户只需创建一次。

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

## Windows 便携包

下载 Windows x64 便携 ZIP，解压到可写目录，双击 RemoteX-Portable 下的 RemoteX.exe。App 与入口程序须放在一起，无需安装服务、驱动或系统级 VC++ 运行库。使用同一份干净 ZIP 分别解压到两台机器。已经使用过的 Data 目录内含受当前用户保护的设备凭据，不应与他人共享。详见[使用说明](portable.md)。

便携版使用与 MSI 相同的编译环境，跳过 WiX。需具备 Visual Studio 许可并安装 x64 VC143 可再发行组件。在 VS 2022 x64 开发终端中使用 PowerShell 7 构建。若未设置 VCToolsRedistDir，可使用 -CrtDirectory 指定 VC/Redist/MSVC/版本号/x64/Microsoft.VC143.CRT。请为新构建提供尚不存在的输出文件名。

~~~powershell
pwsh -File client/package-windows.ps1 -Portable -QtPrefix D:/Qt/6.8.3/msvc2022_64 -WorkingDirectory D:/rx-build -OutputFile D:/RemoteX-Portable.zip
pwsh -File client/test-portable.ps1 -Package D:/RemoteX-Portable.zip -WorkingDirectory D:/rx-test
~~~

脚本从新目录打包，检查核心 DLL 和入口，排除测试配置和本机凭据，在带中文与空格的目录中解压并自检。默认不改动当前用户的网页关联。便携版与 MSI 版独立保存设备身份与信任，首次使用时需要在目标电脑上信任新的控制端 ID。

## Windows MSI

客户端在 Windows 11 x64 上构建，目标为 Windows 10/11 x64。构建用 Qt 6.8.3 MSVC 2022 x64、Visual Studio 2022 C++ Desktop 工具链、CMake 3.25+、Ninja、PowerShell 7、Go 1.26.12 和 WiX 4。终端需继承 MSVC x64 开发环境。打包脚本自动下载并校验固定版本的 Moonlight 依赖和 Sunshine。也可用 -NativeArchive 和 -SunshineArchive 传入已下载的对应 ZIP。

~~~powershell
pwsh -File client/package-windows.ps1 -QtPrefix D:/Qt/6.8.3/msvc2022_64 -WorkingDirectory D:/rx-build -OutputFile D:/Rx-Windows-x64.msi
~~~

需要 Microsoft Visual C++ 2015–2022 x64 Redistributable。安装 MSI 后通过开始菜单的 RemoteX 启动，或打开 %LOCALAPPDATA%\RemoteX\bin\RemoteX.exe。签名证书和安装发布由部署方提供。[微软运行库下载](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist)

## 设备共享、审批和文件

1. 两端分别解压便携版或安装新版 MSI 并登录。首次登录为当前系统用户注册设备。设备列表支持按名称或 ID 搜索、复制完整 ID。
2. 在被控端选中来源设备，点「信任设备」并核对 ID。跨账号时可在被控端选中本机、点「信任设备」后粘贴控制端的设备 ID。信任后，允许该控制端直接收看当前桌面、收听声音和操作键鼠。两端都要保持登录。
3. 控制端双击目标设备或选中后点击「连接桌面」。已信任的请求自动通过。原有的「逐次授权」模式仍须对方同意。也可以在管理员网页点「设备管理 → 连接」，需本机安装新版 MSI 或在便携版开启「网页唤起」，并登录与网页相同、已被目标设备授权的账号。浏览器可能提示允许启动客户端。便携版仅在手动启用后为当前用户注册协议，不覆盖已有的 remotex 关联。连接票据 45 秒内有效且只能使用一次。红色共享条可随时停止，撤销请用「查看授权」或网页「授权管理」。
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

