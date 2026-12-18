"""MAC- and SN-bound maintenance of runtime settings on a provisioned panel."""

import json
import re
import sys
import time
from pathlib import Path

import factory_tool as factory
try:
    import sn_encoder
except ModuleNotFoundError as error:
    if error.name != 'sn_encoder':
        raise
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
    try:
        import sn_encoder
    finally:
        sys.path.pop(0)
from factory_servers import SERVER_CAPABILITY, SERVER_FIELDS, validate_servers
from panel_batch import PROFILE_NAMES, PROFILES


OPERATION = 'panel-settings'
SN_CORRECTION_OPERATION = 'panel-sn-correction'
PANEL = 'CS-MB-PANEL'
NATIVE_USB = (0x303A, 0x1001)
CAPABILITY = 'panel_runtime_config_v3'
COMMAND = 23
USB_CONFIG_CAPABILITY = 'panel_usb_config_v1'
USB_CONFIG_COMMAND = 24
SN_CORRECTION_COMMAND = 25
SN_CORRECTION_CAPABILITY = 'panel_usb_sn_correction_v1'
UART_BAUDS = frozenset((1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200))
BUS_FIELDS = ('address', 'baud', 'parity', 'wiring')
DISPLAY_TIMEOUTS = ('永不息屏', '30 秒', '1 分钟', '2 分钟', '5 分钟', '10 分钟')
SETTING_VALUES = {'led_brightness': range(101), 'display_brightness': range(10, 101),
                  'display_timeout': range(len(DISPLAY_TIMEOUTS)),
                  'address': range(1, 248), 'baud': UART_BAUDS, 'parity': range(3), 'wiring': range(3)}


def require_password(password):
    if not (1 <= len(password) <= 64 and all(33 <= byte <= 126 for byte in password)):
        raise ValueError('请输入有效的设备管理员密码')


def require_sn(value):
    if not isinstance(value, str) or not re.fullmatch(r'[A-Z0-9]{16}', value):
        raise ValueError('请重新识别本台设备，缺少有效的 16 位 SN')
    return value


def correction_sn(value):
    sn = str(value or '').strip().upper()
    if re.fullmatch(r'[A-Z0-9]{15}', sn):
        sn += sn_encoder.compute_check_digit(sn)
    if not re.fullmatch(r'[A-Z0-9]{16}', sn) or not sn_encoder.validate(sn):
        raise ValueError('新 SN 应为前 15 位主体，或校验位正确的完整 16 位 SN')
    return sn


def native_ports():
    from serial.tools import list_ports
    return [(port.device, (port.serial_number, port.location, port.hwid)) for port in list_ports.comports()
            if (port.vid, port.pid) == NATIVE_USB]


def inspect_panel(port, *, client_factory=None):
    client = (client_factory or factory.Client)(port)
    try:
        return client.request(1, timeout=1.5)
    finally:
        client.close()


def send_configuration(port, mac, sn, profile, settings, password, command=COMMAND, *, client_factory=None):
    header = bytes.fromhex(mac.replace(':', '')) + bytes([profile]) + sn.encode('ascii')
    if command != USB_CONFIG_COMMAND:
        header += bytes([len(password)]) + password
    payload = header + json.dumps(settings, ensure_ascii=True, separators=(',', ':')).encode('ascii')
    client = (client_factory or factory.Client)(port)
    try:
        return client.request(command, payload, timeout=10)
    finally:
        client.close()


def send_sn_correction(port, mac, old_sn, new_sn, *, client_factory=None):
    payload = bytes.fromhex(mac.replace(':', '')) + old_sn.encode('ascii') + new_sn.encode('ascii')
    client = (client_factory or factory.Client)(port)
    try:
        return client.request(SN_CORRECTION_COMMAND, payload, timeout=10)
    finally:
        client.close()


def require_settings(snapshot, expected):
    inverter = snapshot.get('inverter') or {}
    for field, value in expected.items():
        if field in BUS_FIELDS:
            actual = inverter.get(field)
        elif field in SETTING_VALUES or field == 'hw_controller':
            actual = snapshot.get('hardware_code' if field == 'hw_controller' else field)
        elif field in SERVER_FIELDS:
            if snapshot.get(SERVER_CAPABILITY) is not True:
                raise ValueError('当前面板固件没有服务器配置能力')
            actual = (snapshot.get('server_settings') or {}).get(field)
        else:
            continue
        if actual != value or type(actual) is not type(value):
            raise RuntimeError(f'参数 {field} 读回不一致')


def check_ack(reply, mac, sn, profile, boot):
    factory.require_mac(mac, reply.get('mac', ''))
    if (reply.get('saved_sn') != sn or reply.get('configured_profile') != profile or
            reply.get('boot_session') != boot):
        raise ValueError('写入应答的 SN、机型或启动标识与本板不一致')


def require_runtime_snapshot(snapshot, mac, *, usb_no_password=False):
    factory.require_mac(mac, snapshot.get('mac', ''))
    if snapshot.get('model') != PANEL or snapshot.get(CAPABILITY) is not True:
        raise ValueError('当前面板固件不支持运行参数 V3，请先更新面板固件')
    if usb_no_password and snapshot.get(USB_CONFIG_CAPABILITY) is not True:
        raise ValueError('当前面板固件不支持 USB 免密码配置，请先用固件维护升级面板')
    if type(snapshot.get('boot_session')) is not int:
        raise ValueError('设备缺少启动标识，请重新识别面板')


def normalized_readback(snapshot, mac, sn, port, *, usb_no_password=False):
    require_runtime_snapshot(snapshot, mac, usb_no_password=usb_no_password)
    if (snapshot.get('saved_sn') != sn or snapshot.get('runtime_sn') != sn or
            snapshot.get('identity_pending_reboot') is not False):
        raise ValueError('设备已写入且正在使用的 SN 与工单不一致，请重新识别面板')
    inverter = snapshot.get('inverter') or {}
    profile = inverter.get('configured_profile')
    if type(profile) is not int or profile not in PROFILE_NAMES:
        raise ValueError('设备没有返回受支持的逆变器配置机型')
    version, elf_hash = snapshot.get('firmware'), snapshot.get('elf_sha256')
    if not isinstance(version, str) or not version or not isinstance(elf_hash, str) or not re.fullmatch(r'[0-9a-fA-F]{64}', elf_hash):
        raise ValueError('设备缺少固件版本或 ELF 指纹，请重新识别面板')
    evidence = {'mac': mac, 'sn': sn, 'port': port, 'model': PROFILE_NAMES[profile],
                'configured_profile': profile, 'boot_session': snapshot['boot_session'],
                'firmware': version, 'elf_sha256': elf_hash.lower()}
    for field, choices in SETTING_VALUES.items():
        value = (inverter if field in BUS_FIELDS else snapshot).get(field)
        if type(value) is int and value in choices:
            evidence[field] = value
    hardware_code = snapshot.get('hardware_code')
    if isinstance(hardware_code, str):
        evidence['hardware_code'] = hardware_code
    if snapshot.get(SERVER_CAPABILITY) is True:
        evidence.update({key:value for key,value in (snapshot.get('server_settings') or {}).items()
                         if key in SERVER_FIELDS})
    return evidence


def _read_for_settings(inspect, port, usb, deadline):
    while True:
        try:
            return inspect(port)
        except factory.FirmwareError as failure:
            if not usb or failure.code not in ('BUSY', 'USB_NO_MEMORY') or time.monotonic() >= deadline:
                raise
            time.sleep(1)


def _write_usb_settings(send, inspect, before, profile, delta, deadline):
    port, mac, sn = before['port'], before['mac'], before['sn']
    settings = {**delta, 'firmware': before['firmware'], 'restart': True}
    for attempt in range(6):
        try:
            return send(port, mac, sn, profile, settings, b'', command=USB_CONFIG_COMMAND)
        except OSError:
            # USB may be gone because the write triggered a reboot. Never resend.
            return None
        except factory.FirmwareError as failure:
            # Old BUSY also covers a failed reply *after* storage was updated.
            # Only reconsider a network-only change with complete NVS readback.
            legacy_busy = (failure.code == 'BUSY' and profile == before['configured_profile']
                           and delta and delta.keys() <= SERVER_FIELDS.keys() and delta.keys() <= before.keys())
            rejected = failure.code in ('ADMIN_BUSY', 'ADMIN_RETRY', 'ADMIN_NOT_READY',
                                        'WEATHER_BUSY', 'BUS_BUSY', 'USB_NO_MEMORY')
            if not (legacy_busy or rejected) or attempt == 5 or time.monotonic() >= deadline:
                raise
            time.sleep(min(1 + attempt, 4))
            snapshot = _read_for_settings(inspect, port, True, deadline)
            current = normalized_readback(snapshot, mac, sn, port, usb_no_password=True)
            if current != before:
                raise RuntimeError('面板身份、启动状态或参数已变化，已停止重试。请重新识别并核对设置。')
            if time.monotonic() >= deadline:
                raise


def run_settings(job, password, *, inspect=inspect_panel, send=send_configuration, ports=native_ports):
    usb_no_password = job.get('usb_no_password') is True
    if not usb_no_password:
        require_password(password)
    mac = factory.require_mac(job.get('expected_mac'))
    sn = require_sn(job.get('expected_sn'))
    port = str(job.get('port') or '').strip()
    if not port:
        raise ValueError('请先识别面板串口')
    requested = job.get('settings', {})
    if not isinstance(requested, dict) or requested.keys() - SETTING_VALUES.keys() - SERVER_FIELDS.keys():
        raise ValueError('发现不支持的运行参数')
    servers = validate_servers({key:value for key,value in requested.items() if key in SERVER_FIELDS})
    for field, value in requested.items():
        if field in SETTING_VALUES and (type(value) is not int or value not in SETTING_VALUES[field]):
            raise ValueError(f'{field} 参数超出范围')
    requested = {**requested, **servers}
    model = str(job.get('model') or '').strip().upper()
    if model and model not in PROFILES:
        raise ValueError('请选择可用的面板逆变器机型')
    if not model and not requested:
        raise ValueError('请至少选择一项要修改的运行参数')

    busy_deadline = time.monotonic() + 20
    initial = _read_for_settings(inspect, port, usb_no_password, busy_deadline)
    if servers and initial.get(SERVER_CAPABILITY) is not True:
        raise ValueError('当前面板固件没有服务器配置能力')
    before = normalized_readback(initial, mac, sn, port, usb_no_password=usb_no_password)
    if 'display_timeout' in requested and 'display_timeout' not in before:
        raise ValueError('当前固件不支持 USB 设置息屏时间，请先升级面板固件')
    profile = PROFILES[model] if model else before['configured_profile']
    delta = {key: value for key, value in requested.items() if before.get(key) != value}
    changed = profile != before['configured_profile'] or bool(delta)
    after = before.copy()
    if changed:
        if usb_no_password:
            reply = _write_usb_settings(send, inspect, before, profile, delta, busy_deadline)
        else:
            settings = {**requested, 'firmware': before['firmware'], 'restart': True}
            try:
                reply = send(port, mac, sn, profile, settings, password)
            except OSError:
                reply = None  # A received write can restart USB before the ACK is read.
        if reply is not None:
            check_ack(reply, mac, sn, profile, before['boot_session'])
        deadline = time.monotonic() + 24
        while time.monotonic() < deadline:
            candidates = dict.fromkeys((port, *(path for path, _ in ports())))
            for candidate in candidates:
                try:
                    snapshot = inspect(candidate)
                except (OSError, ValueError, factory.FirmwareError):
                    continue
                if (str(snapshot.get('mac') or '').upper() != mac or
                        snapshot.get('boot_session') == before['boot_session']):
                    continue
                after = normalized_readback(snapshot, mac, sn, candidate, usb_no_password=usb_no_password)
                if (after['firmware'], after['elf_sha256']) != (before['firmware'], before['elf_sha256']):
                    raise RuntimeError('重启后的固件与修改前不同，无法确认本次设置')
                if after['configured_profile'] != profile:
                    raise RuntimeError('逆变器配置机型读回不一致')
                require_settings(snapshot, requested)
                break
            else:
                time.sleep(0.35)
                continue
            break
        else:
            raise RuntimeError('未读取到原面板重启后的参数，请保留原板并重新识别')
    changes = {**requested, 'model': PROFILE_NAMES[profile]} if model else requested.copy()
    return {'result': 'OK', 'mac': mac, 'sn': sn, 'runtime_sn': sn, 'model': after['model'],
            'firmware': after['firmware'], 'before': before, 'after': after, 'changes': changes,
            'changed': changed}


def run_sn_correction(job, *, inspect=inspect_panel, send=send_sn_correction, ports=native_ports):
    mac = factory.require_mac(job.get('expected_mac'))
    old_sn = require_sn(job.get('expected_sn'))
    new_sn = correction_sn(job.get('target_sn'))
    if new_sn == old_sn:
        raise ValueError('新 SN 与当前 SN 相同')
    port = str(job.get('port') or '').strip()
    if not port:
        raise ValueError('请先识别面板串口')
    before_snapshot = inspect(port)
    require_runtime_snapshot(before_snapshot, mac, usb_no_password=True)
    if before_snapshot.get(SN_CORRECTION_CAPABILITY) is not True:
        raise ValueError('当前面板固件不支持 USB 更正 SN，请先更新固件')
    if before_snapshot.get('runtime_sn') != old_sn:
        raise ValueError('设备当前 SN 与原档案不一致，请重新识别')
    boot_session = before_snapshot['boot_session']
    try:
        reply = send(port, mac, old_sn, new_sn)
    except OSError:
        reply = None
    if reply is not None:
        factory.require_mac(mac, reply.get('mac', ''))
        if reply.get('previous_sn') != old_sn or reply.get('saved_sn') != new_sn:
            raise ValueError('SN 更正应答与工单不一致')
        if reply.get('boot_session') != boot_session:
            raise ValueError('SN 更正应答的启动标识与本板不一致')
    deadline = time.monotonic() + 24
    while time.monotonic() < deadline:
        for candidate in dict.fromkeys((port, *(path for path, _ in ports()))):
            try:
                current = inspect(candidate)
            except (OSError, ValueError, factory.FirmwareError):
                continue
            if str(current.get('mac') or '').upper() != mac or current.get('boot_session') == boot_session:
                continue
            if current.get('runtime_sn') != new_sn or current.get('identity_pending_reboot') is not False:
                continue
            after = normalized_readback(current, mac, new_sn, candidate, usb_no_password=True)
            return {'result':'OK','operation':SN_CORRECTION_OPERATION,'mac':mac,'previous_sn':old_sn,
                    'sn':new_sn,'runtime_sn':new_sn,'verified_sn':new_sn,'verified_mac':mac,
                    'before':{'sn':old_sn,'mac':mac},'after':after,
                    'message':'SN 已更正并通过重启读回，档案已同步'}
        time.sleep(0.35)
    raise RuntimeError('未读取到原面板以新 SN 重启，请保留设备并重新识别')
