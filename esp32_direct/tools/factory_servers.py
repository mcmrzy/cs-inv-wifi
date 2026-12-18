"""Portable, credential-free configuration of panel network endpoints."""

import re
from urllib.parse import urlsplit


SERVER_FIELDS = {
    'mqtt_host': 'MQTT 主机', 'mqtt_port': 'MQTT TLS 端口',
    'weather_forecast_url': '天气预报 HTTPS 地址', 'weather_city_url': '城市搜索 HTTPS 地址',
    'weather_location_url': 'IP 定位 HTTPS 地址', 'ota_origin': 'OTA 下载服务器 HTTPS 源',
}
SERVER_CAPABILITY = 'panel_server_config_v1'


def hostname(value):
    return bool(value and len(value) <= 63 and all(
        re.fullmatch(r'[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?', part)
        for part in value.split('.')))


def validate_servers(values):
    result = {}
    for key, raw in values.items():
        if key not in SERVER_FIELDS:
            raise ValueError('配置单含未知服务器字段')
        if key == 'mqtt_port':
            value = int(raw) if re.fullmatch(r'[0-9]{1,5}', str(raw)) else -1
            if not 0 <= value <= 65535:
                raise ValueError('MQTT 端口须为 1–65535，0 恢复固件默认')
        else:
            if not isinstance(raw, str):
                raise ValueError(f'{SERVER_FIELDS[key]}须为文本')
            value = raw.strip()
            if not value:
                result[key] = ''
                continue
            if key == 'mqtt_host':
                if not hostname(value):
                    raise ValueError('MQTT 主机须为 DNS 名称或 IPv4 地址，端口单独填写')
            else:
                limit = 95 if key == 'ota_origin' else 159
                if len(value)>limit or not re.fullmatch(r"[A-Za-z0-9:/?&=._~%+!,*;()\-]+", value):
                    raise ValueError(f'{SERVER_FIELDS[key]}格式无效或超过 {limit} 字符')
                parsed = urlsplit(value)
                if (not value.startswith('https://') or not hostname(parsed.hostname) or
                        parsed.port == 0 or parsed.username is not None or parsed.password is not None):
                    raise ValueError(f'{SERVER_FIELDS[key]}须使用 HTTPS')
                if key == 'ota_origin':
                    if parsed.path not in ('', '/') or '?' in value:
                        raise ValueError('OTA 源只填写协议、主机和可选端口，例如 https://ota.example.com')
                    value = value.rstrip('/')
                elif key != 'weather_location_url' and '?' in value:
                    raise ValueError(f'{SERVER_FIELDS[key]}的查询参数由固件添加')
        result[key] = value
    return result
