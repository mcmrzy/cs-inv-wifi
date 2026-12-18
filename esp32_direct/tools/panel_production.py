"""Flash and provision one CS-MB-PANEL at a time on a USB factory station."""

import contextlib
import csv
import datetime
import hashlib
import json
import os
import re
import sqlite3
import time
from pathlib import Path
from types import SimpleNamespace
from uuid import uuid4

import factory_tool as factory
import flash_identify
import flash_production as flasher
import flash_single_bin
from panel_batch import LIVE_PROFILES, PROFILES, PROFILE_NAMES, archive_device_model, initialize_ledger, validate_rows
import panel_settings as runtime
from factory_servers import SERVER_CAPABILITY, SERVER_FIELDS, validate_servers


OPERATION = 'panel-production'
PANEL = runtime.PANEL
FACTORY_TEXT = {'hw_system': 15, 'hw_controller': 15, 'hw_dsp': 15, 'hw_bms': 15,
                'batch': 31, 'work_order': 31, 'station_id': 31}
ARCHIVE_COLUMNS = (
    'sn', 'hardware_number', 'mac', 'status', 'phase', 'attempts', 'production_time',
    'verified_at', 'model', 'detected_model', 'inverter_version', 'hardware_code', 'hw_system',
    'hw_controller', 'hw_comm', 'hw_dsp', 'hw_bms', 'expected_firmware', 'image_firmware',
    'actual_firmware', 'actual_elf_sha256', 'firmware_sha256', 'flash_bytes', 'port',
    'flash_baud', 'led_brightness', 'display_brightness', 'address', 'baud', 'parity', 'wiring',
    'batch', 'work_order', 'station_id', 'operator', 'remarks', 'backup_dir', 'last_error',
    *SERVER_FIELDS, 'device_model', 'display_timeout', 'board_model', 'board_version',
)
V6_ARCHIVE_COLUMNS = tuple(column for column in ARCHIVE_COLUMNS if column not in ('board_model', 'board_version'))
V5_ARCHIVE_COLUMNS = tuple(column for column in V6_ARCHIVE_COLUMNS if column != 'display_timeout')
V4_ARCHIVE_COLUMNS = tuple(column for column in V5_ARCHIVE_COLUMNS if column != 'device_model')
PREVIOUS_ARCHIVE_COLUMNS = tuple(column for column in V4_ARCHIVE_COLUMNS if column != 'hw_comm')
LEGACY_ARCHIVE_COLUMNS = tuple(column for column in PREVIOUS_ARCHIVE_COLUMNS if column != 'hardware_code' and column not in SERVER_FIELDS)
V3_ARCHIVE_COLUMNS = tuple(column for column in PREVIOUS_ARCHIVE_COLUMNS if column not in SERVER_FIELDS)


def utc_now():
    return datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def image_identity(app, *, allow_legacy=False):
    # ESP32 image header (24), first segment header (8), then esp_app_desc_t.
    if app[32:36] != b'\x32\x54\xcd\xab' or len(app) < 208:
        raise ValueError('应用镜像缺少 ESP32 版本描述')
    try:
        version = app[48:80].split(b'\0', 1)[0].decode('ascii')
    except UnicodeDecodeError as error:
        raise ValueError('应用固件版本字段无效') from error
    elf_hash = app[176:208]
    supported = runtime.CAPABILITY.encode('ascii') + b'\0' in app
    if allow_legacy:
        supported |= b'panel_batch_v2\0' in app
    if not version or not any(elf_hash) or not supported:
        raise ValueError('该面板固件不支持精简出厂配置 V3，请选择新版面板固件')
    return version, elf_hash.hex()


def prepare_firmware(spec, first_install, *, allow_legacy=False):
    if spec.get('release') and not spec.get('bin_file'):
        manifest, images = flasher.load_release(Path(spec['release']), PANEL)
        app = images['app.bin']
        kind = 'release'
        digest = sha256(json.dumps({name: sha256(value) for name, value in images.items()},
                                   sort_keys=True, separators=(',', ':')).encode('ascii'))
        partitions = None
    elif spec.get('bin_file') and not spec.get('release'):
        path = Path(spec['bin_file'])
        kind = spec.get('bin_kind')
        data = path.read_bytes()
        info = flash_single_bin.describe(path, kind)
        digest = sha256(data)
        if digest != info['sha256'] or info['model'] != PANEL:
            raise ValueError('固件已变化或与 CS-MB-PANEL 型号不符')
        if kind == 'app':
            if first_install:
                raise ValueError('首次烧录需要带分区的固件目录或完整合并镜像')
            if not spec.get('layout'):
                raise ValueError('应用 BIN 需要选择面板分区模板目录')
            manifest, reference = flasher.load_release(Path(spec['layout']), PANEL)
            partitions = reference['partition-table.bin']
            digest = sha256(bytes.fromhex(digest) + bytes.fromhex(sha256(partitions)))
            app = data
            images = None
            manifest = {}  # The reference layout can belong to another version.
        else:
            # Use the merged image as a source of only the validated firmware
            # segments, not as an instruction to clone its NVS/factory data.
            app = data[0x20000:0x1c0000]
            images = {'bootloader.bin': data[:0x8000],
                      'partition-table.bin': data[0x8000:0x9000],
                      'app.bin': app, 'ota_data_initial.bin': b'\xff'*0x2000}
            flasher.validate_release_images(images)
            flasher.validate_release_metadata({'model': PANEL}, images)
            manifest, partitions = {}, None
    else:
        raise ValueError('请选择一个固件目录或一个 BIN 文件')
    version, elf_hash = image_identity(app, allow_legacy=allow_legacy)
    if manifest.get('version') and manifest['version'] != version:
        raise ValueError('固件清单版本与应用镜像不同')
    return SimpleNamespace(kind=kind, images=images, app=app, partitions=partitions,
                           digest=digest, version=version, elf_hash=elf_hash,
                           runtime_v3=runtime.CAPABILITY.encode('ascii') + b'\0' in app)


def require_usb_image(firmware):
    if not firmware.runtime_v3 or runtime.USB_CONFIG_CAPABILITY.encode('ascii') + b'\0' not in firmware.app:
        raise ValueError('所选固件不支持 USB 免密码配置，请选用新版面板固件')


def supports_display_timeout(firmware):
    return b'display_timeout\0' in firmware.app


def require_display_timeout_image(firmware, settings):
    if settings.get('display_timeout') not in ('', None) and not supports_display_timeout(firmware):
        raise ValueError('所选固件不支持 USB 设置息屏时间，请选择新版固件或保留原设置')


def optional_int(defaults, key, values, fallback=None):
    value = defaults.get(key)
    if value is None or value == '':
        return fallback
    if type(value) is str and re.fullmatch(r'[0-9]+', value.strip()):
        value = int(value)
    if type(value) is not int or value not in values:
        raise ValueError(f'{key} 参数超出范围')
    return value


def ascii_field(value, key, limit):
    if value is None:
        return ''
    if not isinstance(value, str):
        raise ValueError(f'{key} 须为文本')
    value = value.strip()
    if len(value) > limit or any(not 32 <= ord(char) <= 126 for char in value):
        raise ValueError(f'{key} 最多 {limit} 个可打印 ASCII 字符')
    return value


def archive_text(value, key, limit):
    value = str(value or '').strip()
    if len(value) > limit or any(ord(char) < 32 for char in value):
        raise ValueError(f'{key} 最多 {limit} 字且不能包含换行或控制字符')
    return value


def prepare_rows(rows, defaults, image_version, *, legacy=False, usb_no_password=False):
    rows = validate_rows(rows)
    if not usb_no_password:
        first = str(defaults.get('hardware_number_start') or defaults.get('hw_number_start') or '000001').strip()
        first = ascii_field(first, '硬件编号', 31) if legacy else archive_text(first, '硬件编号', 80)
        match = re.fullmatch(r'(.*?)([0-9]+)', first)
        if not match:
            raise ValueError('起始硬件编号须以数字结尾，例如 MB-000001')
        prefix, digits = match.groups()
        if int(digits) + len(rows) - 1 >= 10**len(digits):
            raise ValueError('硬件编号会超出设定的数字位数')
    expected = ascii_field(defaults.get('expected_firmware'), '期望软件版本', 31)
    if expected and expected != image_version:
        raise ValueError(f'选定镜像版本为 {image_version}，工单期望为 {expected}')

    settings = {key: (ascii_field(defaults.get(key), key, limit) if legacy else archive_text(defaults.get(key), key, 120))
                for key, limit in FACTORY_TEXT.items() if key != 'hw_bms' or not usb_no_password}
    settings = {k: v for k, v in settings.items() if v}
    settings['led_brightness'] = optional_int(defaults, 'led_percent', range(101), 50)
    for target in ('display_brightness', 'display_timeout', *runtime.BUS_FIELDS):
        source = 'uart_wiring' if target == 'wiring' else target
        value = optional_int(defaults, source, runtime.SETTING_VALUES[target])
        if target == 'wiring' and re.fullmatch(r'0\.6\.(10|11)-(modbus-full|bms-gw(?:-bench)?)', image_version):
            value = 2
        if value is not None:
            settings[target] = value
    settings['firmware'] = image_version
    hardware_code = ascii_field(defaults.get('hardware_code'), '硬件兼容代码', 15)
    if hardware_code:
        settings['hardware_code'] = hardware_code
    settings.update(validate_servers({key:defaults[key] for key in SERVER_FIELDS if defaults.get(key) not in (None,'')}))

    labels = {'expected_firmware': expected, 'image_firmware': image_version}
    device_model = archive_device_model(defaults.get('device_model'), allow_custom=usb_no_password)
    if device_model:
        labels['device_model'] = device_model
    hardware_comm = archive_text(defaults.get('hw_comm'), '通讯板硬件版本', 120)
    if hardware_comm:
        labels['hw_comm'] = hardware_comm
    for key, limit in (('board_model', 120), ('board_version', 80)):
        value = archive_text(defaults.get(key), key, limit)
        if value:
            labels[key] = value
    for key, limit in (('remarks', 500), ('operator', 80), ('inverter_version', 80)):
        labels[key] = archive_text(defaults.get(key), key, limit)
    if usb_no_password:
        return [{**row, 'labels': labels, 'settings': settings.copy()} for row in rows]
    return [{**row, 'labels': labels, 'settings': {
        **settings, 'hardware_number': prefix + str(int(digits)+index).zfill(len(digits))}}
        for index, row in enumerate(rows)]


@contextlib.contextmanager
def station_lock(registry):
    # Separate SQLite connection so long-running station ownership does not
    # block the ledger's small durable transactions. The OS releases it on exit.
    lock = registry.with_suffix(registry.suffix + '.station-lock')
    with contextlib.closing(sqlite3.connect(lock, timeout=0)) as db:
        try:
            db.execute('BEGIN IMMEDIATE')
        except sqlite3.OperationalError as error:
            raise RuntimeError('已有流水线在使用这个工位台账') from error
        yield


def csv_cell(value):
    if isinstance(value, str) and value.lstrip().startswith(('=', '+', '-', '@')):
        return "'" + value
    return value


class Ledger:
    def __init__(self, db, destination):
        self.db, self.destination = db, destination
        initialize_ledger(db)
        with db:
            db.execute('''CREATE TABLE IF NOT EXISTS panel_production(
                sn TEXT PRIMARY KEY, mac TEXT NOT NULL UNIQUE, hardware_number TEXT NOT NULL UNIQUE,
                plan_hash TEXT NOT NULL, phase TEXT NOT NULL, details TEXT NOT NULL)''')
        self.archive_rows = self.read_archive()

    def get(self, sn):
        row = self.db.execute('SELECT phase,plan_hash,details FROM panel_production WHERE sn=?', (sn,)).fetchone()
        return (row[0], row[1], json.loads(row[2])) if row else None

    def used_mac(self, mac, sn):
        return bool(self.db.execute('SELECT 1 FROM devices WHERE mac=? AND sn<>?', (mac, sn)).fetchone()
                    or any(entry['mac'] == mac and entry['sn'] != sn for entry in self.archive_rows.values()))

    def check_row(self, row, plan_hash):
        sn, number = row['sn'], row['settings'].get('hardware_number')
        current = self.get(sn)
        if current and current[1] != plan_hash:
            raise ValueError(f'{sn} 已分配到不同的硬件编号、固件或工单参数，请使用原工单续跑')
        if number and self.db.execute('SELECT 1 FROM panel_production WHERE hardware_number=? AND sn<>?', (number, sn)).fetchone():
            raise ValueError(f'硬件编号 {number} 已存在于工位台账')
        if number and self.db.execute("SELECT 1 FROM sqlite_master WHERE name='station_meta' AND type='table'").fetchone():
            used = self.db.execute("SELECT 1 FROM station_meta WHERE sn<>? AND json_extract(details,'$.hardware_number')=?",
                                   (sn, number)).fetchone()
            if used:
                raise ValueError(f'硬件编号 {number} 已存在于工位台账')
        if not current and self.db.execute('SELECT 1 FROM devices WHERE sn=?', (sn,)).fetchone():
            raise ValueError(f'{sn} 已存在于其他出厂记录')
        for entry in self.archive_rows.values():
            if entry['sn'] == sn and not current:
                raise ValueError(f'{sn} 已存在于 CSV，续跑须使用原工位数据目录')
            if number and entry['hardware_number'] == csv_cell(number) and entry['sn'] != sn:
                raise ValueError(f'硬件编号 {number} 已存在于 CSV 档案')
        if row['mac'] and self.used_mac(row['mac'], sn):
            raise ValueError(f'{row["mac"]} 已分配给其他 SN')

    def reserve(self, row, mac, plan_hash, details):
        sn = row['sn']
        # The existing database column is NOT NULL UNIQUE. A control-character prefix
        # cannot appear in an assigned hardware number, and is never put into details.
        storage_number = row['settings'].get('hardware_number') or '\x1f' + sn
        with self.db:
            self.db.execute('BEGIN IMMEDIATE')
            present = self.get(sn)
            if present:
                if present[1] != plan_hash or present[2]['mac'] != mac:
                    raise ValueError('待恢复的 SN、硬件编号、固件或 MAC 与原工单不同')
                return present[2]
            if self.db.execute('SELECT 1 FROM devices WHERE sn=? OR mac=?', (sn, mac)).fetchone():
                raise ValueError('此 SN 或 MAC 已存在于工位台账')
            factory.reserve_identity(self.db, sn, mac, commit=False)
            self.db.execute('INSERT INTO panel_production VALUES(?,?,?,?,?,?)',
                            (sn, mac, storage_number, plan_hash, 'RESERVED', json.dumps(details, ensure_ascii=False)))
        self.export()
        return details

    def checkpoint(self, details, phase, **fields):
        details.update(fields, phase=phase)
        with self.db:
            self.db.execute('UPDATE panel_production SET phase=?,details=? WHERE sn=? AND mac=?',
                            (phase, json.dumps(details, ensure_ascii=False), details['sn'], details['mac']))
            if phase == 'VERIFIED':
                self.db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=?',
                                ('readback_verified', details['sn'], details['mac']))
        self.export()

    def read_archive(self):
        destination = self.destination
        if destination and destination.exists():
            with destination.open(encoding='utf-8-sig', newline='') as source:
                reader = csv.DictReader(source, strict=True)
                supported = (ARCHIVE_COLUMNS, V6_ARCHIVE_COLUMNS, V5_ARCHIVE_COLUMNS, V4_ARCHIVE_COLUMNS, PREVIOUS_ARCHIVE_COLUMNS,
                             V3_ARCHIVE_COLUMNS, LEGACY_ARCHIVE_COLUMNS)
                if tuple(reader.fieldnames or ()) not in supported:
                    raise ValueError('已选 CSV 不是流水线硬件档案，请选择专用文件')
                rows, macs, numbers = {}, set(), set()
                for row in reader:
                    sn, mac, number = row['sn'], row['mac'], row['hardware_number']
                    if (None in row or None in row.values() or not re.fullmatch(r'[A-Z0-9]{16}', sn or '')
                            or factory.require_mac(mac) != mac
                            or sn in rows or mac in macs or number and number in numbers):
                        raise ValueError('CSV 档案中有损坏或重复的 SN、MAC 或硬件编号')
                    rows[sn] = row
                    macs.add(mac)
                    numbers.add(number)
                return rows
        return {}

    def export(self):
        destination = self.destination
        if destination is None:
            return
        prior = self.archive_rows.copy()
        by_mac = {row['mac']: row['sn'] for row in prior.values()}
        by_number = {row['hardware_number']: row['sn'] for row in prior.values() if row['hardware_number']}
        for (raw,) in self.db.execute('SELECT details FROM panel_production ORDER BY rowid'):
            entry = json.loads(raw)
            sn, mac, number = entry['sn'], entry['mac'], csv_cell(entry.get('hardware_number', ''))
            if (by_mac.get(mac, sn) != sn or number and by_number.get(number, sn) != sn or
                    (sn in prior and (prior[sn]['mac'] != mac or prior[sn]['hardware_number'] != number))):
                raise ValueError('现有 CSV 档案与本工位数据库的 SN、MAC 或硬件编号冲突')
            prior[sn] = {key: csv_cell(entry.get(key, '')) for key in ARCHIVE_COLUMNS}
        destination.parent.mkdir(parents=True, exist_ok=True)
        temp = destination.with_name(f'.{destination.name}.{uuid4().hex}.tmp')
        try:
            with temp.open('w', encoding='utf-8-sig', newline='') as out:
                writer = csv.DictWriter(out, fieldnames=ARCHIVE_COLUMNS)
                writer.writeheader()
                writer.writerows(prior.values())
                out.flush()
                os.fsync(out.fileno())
            temp.replace(destination)
        finally:
            temp.unlink(missing_ok=True)
        self.archive_rows = prior


class Hardware:
    def ports(self):
        return runtime.native_ports()

    def inspect(self, port):
        return runtime.inspect_panel(port)

    def rom_identity(self, port):
        rom = flash_identify.open_rom(port)
        try:
            return flash_identify.read_identity(rom, require_4mb=True)
        finally:
            rom._port.close()

    def flash(self, port, mac, firmware, backup_dir, flash_baud, first_install, *, progress=None):
        if firmware.images is not None:
            backup, staged = flasher.stage_release(port, backup_dir, firmware.images)
            args = SimpleNamespace(port=port, baud=flash_baud, model=PANEL, first_install=first_install)
            with flasher.flash_session(port, flash_baud, mac, start_app=True, progress=progress) as run:
                flasher.flash_validated(args, firmware.images, backup, staged, run)
        else:
            backup = backup_dir/(port.replace('/', '_').replace('\\', '_')+'_'+uuid4().hex)
            backup.mkdir(parents=True, exist_ok=False)
            staged = backup/'selected_firmware.bin'
            staged.write_bytes(firmware.app)
            job = {'port': port}
            info = {'kind': 'app', 'offset': 0x20000, 'model': PANEL}
            with flasher.flash_session(port, flash_baud, mac, start_app=True, progress=progress) as run:
                flash_single_bin.execute_validated(job, info, firmware.partitions, backup, staged, flash_baud, run)
        return str(backup)

    def configure(self, port, mac, row, settings, password, *, legacy=False, usb_no_password=False):
        command = runtime.USB_CONFIG_COMMAND if usb_no_password else 22 if legacy else runtime.COMMAND
        return runtime.send_configuration(port, mac, row['sn'], PROFILES[row['model']], settings,
                                          password, command=command)


def snapshot_requirements(snapshot, mac, firmware, *, usb_no_password=False):
    if firmware.runtime_v3:
        runtime.require_runtime_snapshot(snapshot, mac, usb_no_password=usb_no_password)
    else:
        factory.require_mac(mac, snapshot.get('mac', ''))
        if (snapshot.get('model') != PANEL or snapshot.get('panel_batch_v2') is not True or
                type(snapshot.get('boot_session')) is not int):
            raise RuntimeError('设备未启动支持原工单的流水线 V2 固件')
    if (snapshot.get('firmware') != firmware.version or
            str(snapshot.get('elf_sha256', '')).lower() != firmware.elf_hash):
        raise RuntimeError('运行中的固件版本或 ELF 指纹与已校验镜像不符')


def verify_snapshot(snapshot, row, settings, previous_boot, *, legacy=False):
    inverter = snapshot.get('inverter') or {}
    sn, profile = row['sn'], PROFILES[row['model']]
    if (snapshot.get('saved_sn') != sn or snapshot.get('runtime_sn') != sn or
            snapshot.get('identity_pending_reboot') is not False or
            (previous_boot is not None and snapshot['boot_session'] == previous_boot)):
        raise RuntimeError('写入后重启的 SN 或身份读回不一致')
    if inverter.get('configured_profile') != profile:
        raise RuntimeError('逆变器配置机型读回不一致')
    if legacy:
        identity = factory.verify_runtime_identity(snapshot)
        if identity.get('sn') != sn:
            raise RuntimeError('原工单生产身份 SN 读回不一致')
        for field, value in settings.items():
            if field in FACTORY_TEXT or field in ('hardware_number', 'production_time'):
                key = 'controller_sn' if field == 'hardware_number' else field
                if identity.get(key) != value:
                    raise RuntimeError(f'生产身份字段 {key} 读回不一致')
        runtime.require_settings(snapshot, {key: value for key, value in settings.items() if key != 'hw_controller'})
    else:
        runtime.require_settings(snapshot, settings)
    live = inverter.get('live_profile')
    if profile and live in LIVE_PROFILES and live != profile:
        raise RuntimeError('当前接入的逆变器实际机型与工单不一致')
    return PROFILE_NAMES.get(live, '') if live in LIVE_PROFILES else ''


def wait_for_boot(hardware, native_candidate, mac, firmware, previous_boot=None, seconds=24, *, usb_no_password=False):
    deadline = time.monotonic()+seconds
    last_error = None
    while time.monotonic() < deadline:
        port, _ = native_candidate()
        if port:
            try:
                snapshot = hardware.inspect(port)
                snapshot_requirements(snapshot, mac, firmware, usb_no_password=usb_no_password)
                if previous_boot is None or snapshot['boot_session'] != previous_boot:
                    return port, snapshot
            except (OSError, ValueError, RuntimeError) as error:
                last_error = error
        time.sleep(0.35)
    raise RuntimeError('未读取到同一块板重启后的固件，请保留本板重启并继续同一工单'
                       + (f'（{last_error}）' if last_error else ''))


def inspect_if_running(hardware, port):
    try:
        return hardware.inspect(port)
    except (OSError, factory.FirmwareError):
        return None


def require_board_available(snapshot, sn, resumed):
    if snapshot is None:
        return
    if snapshot.get('model') != PANEL:
        raise ValueError('当前 USB 设备不是 CS-MB-PANEL 面板')
    identity = snapshot.get('identity') or {}
    saved = snapshot.get('saved_sn') or identity.get('sn')
    if saved and saved != sn and not (resumed and identity.get('sn') == sn):
        raise ValueError(f'本板已有不同 SN {saved}，请换上待生产板')
    if saved and not resumed:
        raise ValueError(f'本板已经写入 SN {saved}，请使用原工位工单续跑或换上待生产板')
    if identity.get('locked') and not resumed:
        raise ValueError('本板出厂身份已锁定，请换上待生产板')


def fingerprint(row, image, first_install):
    return sha256(json.dumps([row, image.digest, first_install], sort_keys=True,
                             ensure_ascii=True, separators=(',', ':')).encode('ascii'))


def device_settings(row, production_time, legacy):
    saved = row['settings']
    if legacy:
        return {**saved, 'production_time': production_time, 'restart': True}
    settings = {key: saved[key] for key in (*runtime.SETTING_VALUES, *SERVER_FIELDS) if key in saved}
    if 'hardware_code' in saved:
        settings['hw_controller'] = saved['hardware_code']
    return {**settings, 'firmware': saved['firmware'], 'restart': True}


def run_production(job, password, hardware=None):
    usb_no_password = job.get('usb_no_password') is True
    if not usb_no_password:
        runtime.require_password(password)
    first_install = job.get('first_install', False)
    if type(first_install) is not bool:
        raise ValueError('首次装机须为布尔值')
    flash_baud = optional_int(job, 'flash_baud', flasher.BAUD_RATES, flasher.DEFAULT_BAUD)
    archive = Path(job['ledger']).resolve() if job.get('ledger') else None
    firmware = prepare_firmware(job['firmware'], first_install, allow_legacy=archive is not None)
    require_display_timeout_image(firmware, job.get('defaults', {}))
    if usb_no_password:
        require_usb_image(firmware)
    if job.get('firmware_sha256') not in (None, firmware.digest):
        raise ValueError('选定固件在确认后发生变化，请重新选择')
    legacy = not firmware.runtime_v3
    rows = prepare_rows(job['rows'], job.get('defaults', {}), firmware.version, legacy=legacy,
                        usb_no_password=usb_no_password)
    if any(key in rows[0]['settings'] for key in SERVER_FIELDS) and (
            legacy or SERVER_CAPABILITY.encode('ascii')+b'\0' not in firmware.app):
        raise ValueError('所选面板固件缺少服务器配置能力')
    plans = [fingerprint(row, firmware, first_install) for row in rows]
    registry, backup_dir, progress, stop = (Path(job[key]).resolve() for key in
        ('registry', 'backup_dir', 'progress', 'stop_file'))
    paths = [registry, backup_dir, progress, stop] + ([archive] if archive else [])
    if len(set(paths)) != len(paths):
        raise ValueError('工位数据库、CSV、备份、进度与暂停文件路径须各不相同')
    registry.parent.mkdir(parents=True, exist_ok=True)
    if archive:
        archive.parent.mkdir(parents=True, exist_ok=True)
    hardware = hardware if hardware is not None else Hardware()
    selected_port = job.get('port', '').strip().upper()
    records = []

    def candidate():
        ports = hardware.ports()
        if len(ports) == 1 and (not selected_port or ports[0][0].upper() == selected_port):
            return ports[0]
        return '', None

    def publish(state, message, index, row=None, mac='', port='', flash=None):
        factory.save(progress, dict(state=state, message=message, index=index, total=len(rows),
                                    sn=row['sn'] if row else '', mac=mac, port=port,
                                    hardware_number=row['settings'].get('hardware_number', '') if row else '',
                                    completed=len(records), flash=flash))

    def report(result, state, message, index, row=None, mac='', port=''):
        publish(state, message, index, row, mac, port)
        return dict(result=result, state=state, message=message, ledger=str(archive or ''), registry=str(registry),
                    completed=len(records), total=len(rows), rows=records)

    with contextlib.ExitStack() as stack:
        # Locks are acquired in a stable order across processes. The CSV may be
        # shared even when operators have selected different DB directories.
        for path in sorted([registry, archive] if archive else [registry]):
            stack.enter_context(station_lock(path))
        db = stack.enter_context(contextlib.closing(sqlite3.connect(registry, timeout=15)))
        ledger = Ledger(db, archive)
        if legacy and not (archive and any(ledger.get(row['sn']) for row in rows)):
            raise ValueError('旧 V2 固件仅支持使用原工位数据和 CSV 续跑已登记工单')
        for row, plan in zip(rows, plans):
            ledger.check_row(row, plan)
        ledger.export()
        previous_mac = ''
        previous_connection = None

        for index, (row, plan) in enumerate(zip(rows, plans), 1):
            existing = ledger.get(row['sn'])
            if existing and existing[0] == 'VERIFIED':
                records.append(existing[2])
                continue
            details = existing[2] if existing else None
            expected = details['mac'] if details else row['mac']
            port, mac = '', expected
            published = None
            try:
                while True:
                    if stop.exists():
                        return report('OK', 'stopped', '流水线已暂停，重新启动同一工单可继续',
                                      index, row, mac, port)
                    port, token = candidate()
                    connection = (port, token) if port else None
                    waiting = '请只连接一块待生产面板' if not port else ''
                    if not port:
                        previous_connection = None
                    else:
                        snapshot = inspect_if_running(hardware, port)
                        attached_mac = factory.require_mac(snapshot.get('mac')) if snapshot else ''
                        if attached_mac and (attached_mac == previous_mac or ledger.used_mac(attached_mac, row['sn'])):
                            waiting = '上一块或已登记板仍连接，请更换待生产板'
                        elif not attached_mac and connection == previous_connection:
                            waiting = '等待拔下已完成的板并连接下一块'
                        elif attached_mac and expected and attached_mac != expected:
                            waiting = f'请连接本行绑定的板卡 {expected}'
                        else:
                            require_board_available(snapshot, row['sn'], bool(existing))
                            break
                    status = waiting, port
                    if status != published:
                        publish('waiting', waiting, index, row, mac, port)
                        published = status
                    time.sleep(0.35)

                # Stop requests raised during idle inspection still prevent the next flash.
                if stop.exists():
                    return report('OK', 'stopped', '流水线已暂停，重新启动同一工单可继续',
                                  index, row, mac, port)

                phase = existing[0] if existing else 'RESERVED'
                if phase == 'RESERVED':
                    publish('identifying', '读取并确认芯片 MAC', index, row, mac, port)
                    rom = hardware.rom_identity(port)
                    mac = factory.require_mac(rom.get('mac'))
                    if expected:
                        factory.require_mac(expected, mac)
                    if attached_mac:
                        factory.require_mac(attached_mac, mac)
                    if ledger.used_mac(mac, row['sn']):
                        raise ValueError('ROM 确认本板 MAC 已登记给其他 SN，请换板后续跑')
                    if details is None:
                        details = ledger.reserve(row, mac, plan, {
                            **row['labels'], **{k: v for k, v in row['settings'].items() if k != 'firmware'},
                            'sn': row['sn'], 'mac': mac, 'model': row['model'], 'port': port,
                            'firmware_sha256': firmware.digest, 'flash_bytes': rom['flash_bytes'],
                            'flash_baud': flash_baud, 'production_time': utc_now(),
                            'status': 'IN_PROGRESS', 'phase': 'RESERVED', 'attempts': 0,
                        })

                ledger.checkpoint(details, phase, attempts=details['attempts']+1, status='IN_PROGRESS',
                                  flash_baud=flash_baud, port=port, last_error='')
                if phase == 'RESERVED':
                    publish('flashing', '准备烧录固件', index, row, mac, port)
                    def flash_update(update):
                        # A transient sharing error on the status file must not stop a flash transfer.
                        with contextlib.suppress(OSError):
                            publish('flashing', update['message'], index, row, mac, port, update)
                    backup = hardware.flash(port, mac, firmware, backup_dir, flash_baud, first_install,
                                            progress=flash_update)
                    phase = 'FLASHED'
                    ledger.checkpoint(details, phase, backup_dir=backup)

                publish('inspecting', '读取固件并复核同一块板的芯片 MAC', index, row, mac, port)
                port, snapshot = wait_for_boot(hardware, candidate, mac, firmware, usb_no_password=usb_no_password)
                require_board_available(snapshot, row['sn'], bool(existing))
                settings = device_settings(row, details['production_time'], legacy)
                previous_boot = details.get('write_boot')
                detected = None
                if phase == 'WRITE_PENDING' and previous_boot is not None:
                    try:
                        detected = verify_snapshot(snapshot, row, settings, previous_boot, legacy=legacy)
                    except RuntimeError:
                        pass
                if detected is None:
                    previous_boot = snapshot['boot_session']
                    phase = 'WRITE_PENDING'
                    ledger.checkpoint(details, phase, write_boot=previous_boot, port=port)
                    publish('writing', '写入出厂参数与板卡身份', index, row, mac, port)
                    try:
                        if usb_no_password:
                            reply = hardware.configure(port, mac, row, settings, b'', usb_no_password=True)
                        else:
                            reply = hardware.configure(port, mac, row, settings, password, legacy=legacy)
                    except OSError:
                        # A disappearing USB device can mean the write succeeded
                        # and restart won the race with receipt of the reply.
                        reply = None
                    if reply is not None:
                        runtime.check_ack(reply, mac, row['sn'], PROFILES[row['model']], previous_boot)
                    publish('verifying', '等待重启并读回身份、机型和参数', index, row, mac, port)
                    port, snapshot = wait_for_boot(hardware, candidate, mac, firmware, previous_boot,
                                                   usb_no_password=usb_no_password)
                    detected = verify_snapshot(snapshot, row, settings, previous_boot, legacy=legacy)

                actual_bus = snapshot.get('inverter') or {}
                readback = {field: actual_bus.get(field, '') for field in ('address', 'baud', 'parity', 'wiring')}
                ledger.checkpoint(details, 'VERIFIED', status='VERIFIED', port=port, last_error='',
                                  verified_at=utc_now(), actual_firmware=snapshot['firmware'],
                                  actual_elf_sha256=snapshot['elf_sha256'], detected_model=detected,
                                  display_brightness=snapshot.get('display_brightness', ''),
                                  display_timeout=snapshot.get('display_timeout', ''),
                                  hardware_code=snapshot.get('hardware_code', ''), **readback)
                records.append(details.copy())
                previous_mac, previous_connection = mac, connection
                publish('verified', '本板已复核并存档，可以更换下一块板', index, row, mac, port)
            except Exception as error:
                message = str(error)
                if details and details['phase'] != 'VERIFIED':
                    try:
                        ledger.checkpoint(details, details['phase'], status='FAILED', last_error=message)
                    except Exception as archive_error:
                        message += f'；档案同步失败：{archive_error}'
                return report('ERROR', 'failed', message, index, row, mac, port)

    return report('OK', 'complete', f'{len(records)} 块面板已复核，硬件档案已保存', len(rows))
