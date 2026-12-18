# 固件和 App 域名迁移

迁移分两次发布。先部署配置服务，再发布支持迁移的面板固件和 App。客户端初次启动时继续使用已配置的地址。确认存量客户端升级后，再从管理后台分批发布新地址。

本次计划使用 `https://api.my123.fun/api/v1`、`mqtt.my123.fun:8883` 和备用配置入口 `https://config.my123.fun`。三个子域均已解析到 `101.43.90.25`。2026-12-04 直连检查时，两个 HTTPS 入口证书与域名不匹配，MQTT 证书已过期，部署前需更换并重新核对。

## 上线前准备

1. 让新旧 API 地址同时指向同一个网关及业务系统，确认两边使用同一套登录和设备数据。让新旧 MQTT 地址接入同一个 Broker 集群，沿用设备账号、主题和访问控制。
2. 为新 API、MQTT 和备用配置域名部署各自有效的 TLS 证书。通过新旧 API 和备用配置入口验证签名配置的读取，配置请求应直接返回结果。
3. 在服务器的密钥管理系统保存端点配置的 Ed25519 签名私钥。在面板固件和 App 中配置对应公钥及备用 HTTPS 配置入口。测试和生产用各自的密钥。
4. 发布新版本并核对客户端覆盖率。保留旧入口，直到离线设备和仍在用旧版本的 App 有明确的恢复途径。

## 发布配置

- 系统端应用数据库迁移 `147_endpoint_migrations.up.sql`，通过部署环境提供 `ENDPOINT_MIGRATION_SIGNING_SEED`。在管理后台打开「客户端域名迁移」。
- 面板使用 `CONFIG_PANEL_ENDPOINT_MIGRATION=y`、`CONFIG_PANEL_ENDPOINT_CONFIG_ORIGIN` 和 `CONFIG_PANEL_ENDPOINT_CONFIG_PUBLIC_KEY`。
- App 使用 `--dart-define=ENDPOINT_CONFIG_ORIGIN=...` 和 `--dart-define=ENDPOINT_CONFIG_PUBLIC_KEY=...`。首轮保留现有 `API_BASE_URL`。
- 公钥使用 Ed25519 32 字节原始公钥的小写十六进制字符串。构建时只传公钥，生产版使用独立生产公钥。

## 下发和确认

- **面板**。用一台测试设备的 SN 创建迁移批次，点该设备的「MQTT 下发」。新旧 MQTT 地址须同时可用。后台看到 `received` 表示面板已接收配置，看到 `applied` 表示面板已在新地址连接并保存。再核对该面板能持续上报并响应命令。
- **App**。先在测试环境发布 API 迁移配置，用 Android 和 iOS 验证登录态、设备列表、实时数据、通知和固件下载。新 API 必须能直接提供同一份签名配置，客户端以它确认新入口可用。生产灰度可从 5% 开始。App 保存随机分组，在获取和验证配置时使用相同分组。生产发布前核对 App 自更新的下载域白名单。
- **异常演练**。在小批次中验证 DNS 或证书错误、新 Broker 鉴权失败、迁移中掉电及开机恢复。确认失败的设备继续使用原地址，并能接收下一版本配置。

## 暂停、回退和退役

出现异常时，先停止扩大目标范围，再发布一份版本号更高、指回旧地址的签名配置。分别确认设备回执与业务恢复。设备和 App 已迁移且长期离线对象的恢复方式落实后，再撤下旧入口。

## 接口与回执

配置由 `GET /api/v1/config/endpoints/v1/app` 或 `GET /api/v1/config/endpoints/v1/panel/{sn}` 获取。面板也可从原 MQTT 的 `cs_inv/{sn}/cmd` 收到 `endpoint_migration_v1` 命令。配置中只有公共端点、版本号和面板目标 SN。

签名输入为 ASCII 字节 `CSERGY-ENDPOINTS-V1\n` 后接 `payload` 解码所得的原始 JSON 字节。`payload` 使用无填充 Base64URL，`signature` 使用小写十六进制。版本号必须递增，回退也发布新版本。

面板使用 `cs_inv/{sn}/cmd/response` 上报 `cmd`、`revision` 和 `status`。状态为 `received`、`applied`、`rolled_back` 或 `failed`，通信端以主题中的 SN 归属回执。
