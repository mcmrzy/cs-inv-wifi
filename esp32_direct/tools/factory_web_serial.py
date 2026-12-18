"""Relay existing factory commands to a serial port selected in the browser."""

import base64
import binascii
import hashlib
import json
import re
import secrets
from threading import Condition

import factory_gui_backend as backend
import factory_tool as factory
import panel_production as production
import panel_settings
from panel_batch import PROFILES


ERASED_MIGRATION_MD5 = hashlib.md5(b'\xff' * 0xa0000).hexdigest()


def browser_port(value):
    if not isinstance(value, str) or not re.fullmatch(r'WEB-[0-9a-f]{32}', value):
        raise ValueError('请先在浏览器选择 USB 串口')
    return value


def browser_key(value):
    if not isinstance(value, str) or not re.fullmatch(r'[0-9a-f]{32}', value):
        raise ValueError('浏览器串口操作标识无效')
    return value


def flash_plan(image, first_install):
    if image.images:
        pairs = [(address, image.images[name]) for address, name in production.flasher.SEGMENTS]
        pairs.append((0x10000, image.images['ota_data_initial.bin']))
        layout = image.images['partition-table.bin']
    else:
        pairs = [(0x20000, image.app), (0x10000, b'\xff' * 0x2000)]
        layout = image.partitions
    segments = []
    for address, data in pairs:
        padded = data + b'\xff' * (-len(data) % 4)
        segments.append({'address': address, 'length': len(data), 'sha256': hashlib.sha256(data).hexdigest(),
                         'md5': hashlib.md5(padded).hexdigest()})
    return {'segments': segments, 'layout_size': len(layout), 'layout_md5': hashlib.md5(layout).hexdigest(),
            'blank_layout_md5': hashlib.md5(b'\xff' * len(layout)).hexdigest(),
            'erased_region_md5': ERASED_MIGRATION_MD5,
            'complete': image.images is not None, 'first_install': first_install}, [data for _, data in pairs]


class BrowserSerial:
    def __init__(self):
        self.changed = Condition()
        self.pending = None
        self.reply = None
        self.key = None
        self.segments = ()
        self.progress = None

    def next_command(self, port, key):
        with self.changed:
            if self.matches(port, key) and self.reply is None:
                return self.pending.copy()
            return None

    def matches(self, port, key):
        return self.pending and self.key == key and self.pending['port'] == port

    def segment(self, port, key, command_id, index):
        with self.changed:
            if (not self.matches(port, key) or self.pending['id'] != command_id
                    or self.reply is not None or not 0 <= index < len(self.segments)):
                raise FileNotFoundError('固件分段已过期')
            return self.segments[index]

    def answer(self, port, key, data):
        with self.changed:
            if not self.matches(port, key) or self.reply is not None or data.get('id') != self.pending['id']:
                return False
            if 'progress' not in data:
                packet = data.get('packet')
                if packet is not None and (not isinstance(packet, str) or len(packet) > 5500):
                    raise ValueError('串口回包超出长度限制')
                result, error = data.get('result'), data.get('error', '')
                if result is not None and not isinstance(result, dict):
                    raise ValueError('串口结果格式错误')
                if not isinstance(error, str) or len(error) > 500:
                    raise ValueError('串口错误信息格式错误')
                self.reply = (packet, result, error)
                self.changed.notify_all()
                return True
            progress = self.progress
        if progress:
            update = data['progress']
            stage, written, total = update.get('stage'), update.get('written', 0), update.get('total', 0)
            if (stage in production.flasher.FLASH_STAGES and stage != 'backup'
                    and type(written) is int and type(total) is int and 0 <= written <= total <= 0x400000):
                progress(production.flasher.flash_progress(stage, written, total))
        return True

    def execute(self, job, password):
        hardware = BrowserHardware(self, job['port'], job['browser_key'])
        operation = job['operation']
        if operation == production.OPERATION:
            return production.run_production(job, password, hardware=hardware)
        if operation == 'identify-rom':
            return hardware.rom_identity(job['port'])
        if operation == 'flash':
            image = production.prepare_firmware(job['firmware'], job['first_install'])
            if image.digest != job['firmware_sha256']:
                raise ValueError('固件已变化，请重新选择并确认')
            mac, sn = job['expected_mac'], job.get('expected_sn')
            hardware.flash(job['port'], mac, image, None, job['baud'],
                           job['first_install'] and not sn, progress=job.get('flash_progress'))
            port, snapshot = production.wait_for_boot(hardware, lambda: (job['port'], None), mac, image)
            if sn and snapshot.get('runtime_sn') != sn:
                raise RuntimeError('重启后读取的 SN 与升级前不一致')
            return {**snapshot, 'result':'OK', 'port':port, 'message':'固件已校验，重启后已读回面板身份'}
        return backend.execute(job, password, client_factory=hardware.client)

    def call(self, port, key, kind, timeout, *, parameters=None, segments=(), progress=None):
        with self.changed:
            self.pending = {'port':port, 'id':secrets.token_hex(12), 'kind':kind,
                            'timeout_ms':round(timeout * 1000), **(parameters or {})}
            self.reply, self.key, self.segments, self.progress = None, key, segments, progress
            try:
                if not self.changed.wait_for(lambda: self.reply is not None, timeout=timeout + 5):
                    raise TimeoutError('浏览器串口未收到设备应答')
                return self.reply
            finally:
                self.pending = self.reply = self.key = self.progress = None
                self.segments = ()

    def exchange(self, port, key, command, payload, timeout):
        request_id = secrets.randbelow(0xffffffff) + 1
        packet = factory.frame(command, request_id, payload)
        answer, _, error = self.call(port,key,'wire',timeout,parameters={
            'request_id':request_id,'command':command,'packet':base64.b64encode(packet).decode()})
        if not answer:
            raise OSError(error) if error else TimeoutError('浏览器串口未收到设备应答')
        try:
            raw = base64.b64decode(answer, validate=True)
        except (binascii.Error, ValueError) as failure:
            raise OSError('浏览器串口回包格式错误') from failure
        for kind, reply_id, data in factory.Parser().feed(raw):
            if kind == command | 0x80 and reply_id == request_id:
                report = json.loads(data)
                if not isinstance(report, dict):
                    raise OSError('设备回包格式错误')
                if report.get('result') != 'OK':
                    raise factory.FirmwareError(report)
                return report
        raise OSError('设备回包校验失败')


class BrowserClient:
    def __init__(self, serial, port, key):
        self.serial = serial
        self.port = browser_port(port)
        self.key = browser_key(key)

    def request(self, command, payload=b'', timeout=8):
        return self.serial.exchange(self.port, self.key, command, payload, timeout)

    def close(self):
        pass


class BrowserHardware:
    def __init__(self, serial, port, key):
        self.serial, self.port, self.key = serial, port, key

    def command(self, kind, timeout, **options):
        _, result, error = self.serial.call(self.port, self.key, kind, timeout, **options)
        if error or not result:
            raise RuntimeError(error or '浏览器烧录没有返回结果')
        return result

    def client(self, port):
        return BrowserClient(self.serial, port, self.key)

    def ports(self):
        result = self.command('presence', 3)
        token = result.get('connection')
        return [(self.port, token)] if isinstance(token, str) and token and result.get('native') is True else []

    def inspect(self, port):
        return panel_settings.inspect_panel(port, client_factory=self.client)

    def rom_identity(self, port):
        result = self.command('identify-rom', 20)
        if result.get('chip') != 'esp32c3' or result.get('flash_bytes') != 0x400000:
            raise ValueError('请选择 ESP32-C3 / 4 MB 面板')
        return {'result':'OK','chip':'esp32c3','flash_bytes':0x400000,
                'mac':factory.require_mac(result.get('mac')), 'identification_mode':'rom'}

    def flash(self, port, mac, firmware, backup_dir, flash_baud, first_install, *, progress=None):
        plan, segments = flash_plan(firmware, first_install)
        result = self.command('flash', 300, parameters={**plan, 'mac':mac, 'baud':flash_baud},
                              segments=segments, progress=progress)
        factory.require_mac(mac, result.get('mac'))
        if result.get('verified') is not True:
            raise RuntimeError('浏览器未确认固件写入校验完成')
        return ''  # The browser workflow does not create a pre-write Flash backup.

    def configure(self, port, mac, row, settings, password, *, legacy=False, usb_no_password=False):
        return panel_settings.send_configuration(port, mac, row['sn'], PROFILES[row['model']], settings, b'',
                                                command=panel_settings.USB_CONFIG_COMMAND, client_factory=self.client)
