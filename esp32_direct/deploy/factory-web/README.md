# Factory Web Docker deployment

This image hosts the browser workbench and shared SQLite archive at `/factory/`.
Chrome or Edge accesses the operator's USB serial port over Web Serial, after an
explicit browser permission prompt. The server validates the existing panel
protocol and stores the resulting archives and configuration changes.
The Windows shortcut opens the server URL directly.

The browser performs ROM identification, flashing, verification and runtime
readback using the bundled Espressif esptool-js 0.7.1. Firmware images are
validated on the server and authorized segments are transferred to the operator's
browser. The browser does not create a pre-write Flash backup.
For a default firmware selection, place the approved panel release files in
`bundled-firmware/` before building the image.

Create `.env` from `.env.example` and configure the access mode. Set a password for
HTTP Basic authentication. For a workbench that allows anyone who can reach its
URL to use it, set `CSERGY_ALLOW_ANONYMOUS=1` and leave the password unset.

```sh
docker compose up -d --build
docker compose ps
```

Put `nginx-location.conf` inside the existing HTTPS server block and reload
Nginx. The workbench is then available at `https://<server>/factory/`.

The container is attached to the existing `inv-monitor-prod_inv-prod-network`
and exposes no host port. Nginx reaches it by the `csergy-factory-web` service
name. The service is reached through the existing HTTPS reverse proxy.
## 3.1.0 工程资料与管理后台

- 管理后台先执行 `148_factory_catalog.up.sql`，并发布带工站对接接口的业务 API 和 Web。由工站维护板卡、整机、采购记录和附件，管理后台在线读取同一份工程档案。新型号同步为草稿，管理后台已有同类型号会更新名称。
- 工站与管理后台业务 API 配置同一个独立的 `FACTORY_CATALOG_TOKEN`。同 Docker 网络的默认地址分别为 `CSERGY_CATALOG_SYNC_URL=http://inv-api-server:8080/api/v1/internal/factory-catalog/model` 和 `FACTORY_CATALOG_URL=http://csergy-factory-web:8765/factory`。工站匿名模式下设置独立的 `CSERGY_CATALOG_PASSWORD`，工程资料页使用此口令。
- `factory_catalog.sqlite3` 保存在工位数据卷，包含采购记录和附件内容。备份工位时同时备份这份 SQLite 文件，可使用 SQLite 在线备份 API 或在停服务后复制数据卷。普通生产台账导出使用的是独立的 `factory_sn.sqlite3`。
