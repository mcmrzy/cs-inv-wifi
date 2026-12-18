"""Validate browser requests and serialize hardware work for the local station."""

import json
import math
import re
import threading
import time
from copy import deepcopy
from pathlib import Path
from uuid import uuid4

import factory_gui_backend as backend
import flash_single_bin
import panel_production as production
import panel_settings
from factory_production_sn import generate_production_rows, generate_structured_rows, parse_production_rows
from factory_servers import SERVER_FIELDS, validate_servers
from factory_station import TEST_PURPOSES, now, write_text
from factory_web_serial import browser_key, browser_port
from panel_batch import PROFILES


MAX_ROWS = 9999
OPERATIONS = frozenset(('inspect', 'identify-rom', 'live', 'diagnostic-start', 'diagnostic-stop',
                        'test', panel_settings.OPERATION, panel_settings.SN_CORRECTION_OPERATION, 'flash'))
TEST_FIELDS = frozenset(('display', 'buzzer', 'led', 'keys'))
DIAGNOSTIC_FIELDS = ('polls', 'read_errors', 'crc', 'nak', 'no_rx')
SERIAL_FIELDS = ('manufacturer_type', 'site', 'country', 'grade', 'year', 'month',
                 'customer_start', 'sequence_start')
PRODUCTION_FIELDS = frozenset((*production.FACTORY_TEXT, *SERVER_FIELDS, 'model', 'led_percent', 'display_brightness',
                              'display_timeout',
                              'uart_wiring', 'address', 'baud', 'parity', 'hw_comm', 'hardware_code',
                              'device_model', 'inverter_version', 'expected_firmware', 'remarks', 'operator')) - {'hw_bms'}


def object_value(value, field):
    if not isinstance(value, dict):
        raise ValueError(f'{field}格式无效')
    return value


def numeric_value(value, field, choices):
    if type(value) is str and re.fullmatch(r'[0-9]{1,8}', value.strip()):
        value = int(value)
    if type(value) is not int or value not in choices:
        raise ValueError(f'{field}参数超出范围')
    return value


def flag(payload, field):
    value = payload.get(field, False)
    if type(value) is not bool:
        raise ValueError(f'{field}须为布尔值')
    return value


def usb_port(value, *, optional=False):
    name = write_text(value, '串口', 80)
    if name.upper().startswith('COM'):
        name = name.upper()
    if not name and optional:
        return ''
    if not re.fullmatch(r'(COM[1-9][0-9]{0,3}|/dev/(tty(ACM|USB)[0-9]+|cu\.usb(modem|serial)[A-Za-z0-9._-]+))', name):
        raise ValueError('请选择实际 USB 串口')
    return name


def serial_rows(payload):
    """Preview and production use the same normalization and ordering."""
    payload = object_value(payload, '工单')
    source = object_value(payload.get('sn', payload), 'SN 来源')
    settings = object_value(payload.get('settings', {}), '出厂设置')
    model = write_text(source.get('model') or settings.get('model') or 'AUTO', '机型', 24).upper()
    if model not in PROFILES:
        raise ValueError('请选择可用的逆变器机型')
    method = source.get('source')
    if method == 'text':
        rows = parse_production_rows(write_text(source.get('text'), 'SN 文本', 2_000_000, required=True), model)
    elif method in ('fields', 'existing'):
        count = numeric_value(source.get('count'), 'SN 数量', range(1, MAX_ROWS+1))
        if method == 'existing':
            seed = write_text(source.get('first_sn'), '起始 SN', 16, required=True)
            rows = generate_production_rows(seed, count, model)
        else:
            raw = object_value(source.get('fields'), 'SN 生成字段')
            fields = {}
            for key in SERIAL_FIELDS:
                value = raw.get(key)
                if type(value) is int:
                    value = str(value)
                fields[key] = write_text(value, key, 80, required=True)
            rows = generate_structured_rows(fields, count, model)
    else:
        raise ValueError('请选择 SN 来源')
    if len(rows) > MAX_ROWS:
        raise ValueError(f'每批最多 {MAX_ROWS} 条 SN')
    return rows


def active_serial(snapshot):
    sn = snapshot.get('runtime_sn')
    saved = snapshot.get('saved_sn') or (snapshot.get('identity') or {}).get('sn')
    if sn and saved == sn and snapshot.get('identity_pending_reboot') is False:
        try:
            return panel_settings.require_sn(sn)
        except ValueError:
            pass
    return ''


def finite_number(value):
    if type(value) not in (int, float):
        return False
    try:
        return math.isfinite(value)
    except OverflowError:
        return False


def measurements(payload, key):
    settings = object_value(payload.get(key, {}), key)
    if len(settings) > 64 or any(not re.fullmatch(r'[a-zA-Z0-9_]{1,40}', name) for name in settings):
        raise ValueError('检测参考值或容差项目无效')
    for value in settings.values():
        if key == 'references':
            if not finite_number(value):
                raise ValueError('检测参考值须为数字')
        elif (not isinstance(value, dict) or not value or value.keys() - {'absolute', 'relative_percent'} or
              any(not finite_number(limit) or limit < 0 for limit in value.values())):
            raise ValueError('检测容差须为非负数')
    return settings


class Jobs:
    def __init__(self, root: Path, station, execute=backend.execute, *, browser_usb=False):
        self.root = Path(root).resolve()
        self.station = station
        self.execute = execute
        self.browser_usb = browser_usb
        self._lock = threading.RLock()
        self._status = None
        self._progress = None
        self._stop_file = None
        self._thread = None
        self._diagnostic = None
        self._diagnostic_deadline = 0
        self._browser_access = None
        self._pending_production = station.pending_production_job()
        if self._pending_production:
            _, started_at, details = self._pending_production
            self._status = {'operation': production.OPERATION, 'running': False, 'stopping': False,
                            'started_at': started_at, 'finished_at': now(), 'result': None, 'error': '',
                            'production_mode': details['production_mode'],
                            'progress': {'state': 'stopped', 'message': '有未完成的生产工单，可按原进度继续'}}

    @property
    def busy(self):
        with self._lock:
            return bool(self._status and self._status['running'])

    def status(self, browser_connection=''):
        with self._lock:
            if self._status is None:
                return None
            if self.browser_usb and self._diagnostic:
                if browser_connection == self._diagnostic['port']:
                    self._diagnostic_deadline = time.monotonic() + 30
                elif not self.busy and time.monotonic() > self._diagnostic_deadline:
                    self._diagnostic = None
            if self._progress:
                try:
                    self._status['progress'] = json.loads(self._progress.read_text(encoding='utf-8'))
                except (OSError, json.JSONDecodeError):
                    pass
            pending = None
            if self._pending_production:
                _, _, details = self._pending_production
                pending = {'count': len(details['rows']), 'first': details['rows'][0]['sn'], 'port': details['port'],
                           'mode': details['production_mode'], 'pause_boundary': details['pause_boundary']}
            return deepcopy({**self._status, 'diagnostic': self._diagnostic, 'pending_production': pending,
                             'can_resume': pending is not None and not self._status['running'] and not self._diagnostic})

    def _require_idle(self):
        if self.busy:
            raise RuntimeError('工位有设备操作正在进行')

    def browser_active(self, port, key):
        with self._lock:
            return self.busy and self._browser_access == (port, key)

    def _start(self, job):
        self._require_idle()
        operation = job['operation']
        if operation == production.OPERATION:
            self._progress, self._stop_file = Path(job['progress']), Path(job['stop_file'])
        else:
            self._progress = self._stop_file = None
        self._status = {'operation': 'flash' if operation == 'flash-bin' else operation,
                        'running': True, 'stopping': False,
                        'started_at': now(), 'progress': None, 'result': None, 'error': ''}
        if self.browser_usb:
            self._browser_access = (job['port'], job['browser_key'])
        if operation == production.OPERATION:
            self._status['production_mode'] = job['production_mode']
        if operation in ('flash', 'flash-bin'):
            def flash_update(update):
                with self._lock:
                    self._status['progress'] = {'message': update['message'], 'flash': update,
                                                'mac': job.get('expected_mac'), 'port': job.get('port')}
            job['flash_progress'] = flash_update
        accepted = self.status()
        self._thread = threading.Thread(target=self._run, args=(job,), name='factory-device-worker')
        self._thread.start()
        return accepted

    def start_production(self, payload, firmware_spec, *, catalog_labels=None):
        payload = object_value(payload, '工单')
        rows = serial_rows(payload)
        mode = payload.get('mode', 'batch')
        if mode not in ('batch', 'single'):
            raise ValueError('请选择批量生产或烧录单台')
        port = '' if self.browser_usb else usb_port(payload.get('port', ''), optional=mode == 'batch')
        connection = self.browser_connection(payload) if self.browser_usb else {}
        if mode == 'single':
            if len(rows) != 1:
                raise ValueError('烧录单台只能选择一个 SN')
            if payload.get('expected_mac'):
                selected = backend.require_mac(payload['expected_mac'])
                if rows[0]['mac']:
                    backend.require_mac(rows[0]['mac'], selected)
                rows[0]['mac'] = selected
        boundary = payload.get('pause_boundary', 'after_flash')
        if boundary not in ('after_flash', 'after_board'):
            raise ValueError('请选择有效的暂停时机')
        settings = object_value(payload.get('settings', {}), '出厂设置')
        if settings.keys() - PRODUCTION_FIELDS:
            raise ValueError('有不受支持的出厂设置')
        settings = {**settings, **(catalog_labels or {})}
        first_install = flag(payload, 'first_install')
        baud = numeric_value(payload.get('flash_baud', production.flasher.DEFAULT_BAUD),
                             '烧录波特率', production.flasher.BAUD_RATES)
        with self._lock:
            self._require_idle()
            if self._diagnostic:
                raise RuntimeError('请先结束当前诊断，再开始生产')
            if self.station.pending_production_job():
                raise RuntimeError('有未完成的生产工单，请先继续或放弃续跑')
            firmware = dict(object_value(firmware_spec, '已上传固件'))
            image = production.prepare_firmware(firmware, first_install)
            production.require_display_timeout_image(image, settings)
            production.require_usb_image(image)
            production.prepare_rows(rows, settings, image.version, usb_no_password=True)
            job = {'operation': production.OPERATION, 'rows': rows, 'defaults': dict(settings),
                   'firmware': firmware, 'firmware_sha256': image.digest, 'first_install': first_install,
                   'flash_baud': baud, 'port': port, 'production_mode': mode, 'pause_boundary': boundary}
            self.station.save_job(job, resumable=True)
            return self._resume_pending_production(connection)

    def browser_connection(self, payload):
        return {'port':browser_port(payload.get('port')), 'browser_key':browser_key(payload.get('browser_key'))}

    def _resume_pending_production(self, connection=None):
        pending = self.station.pending_production_job()
        if not pending:
            raise ValueError('没有可继续的生产工单')
        self._pending_production = pending
        key, _, details = pending
        reports = self.root / 'reports'
        reports.mkdir(parents=True, exist_ok=True)
        stem = reports / f'web-production-{uuid4().hex}'
        return self._start({**details, **(connection or {}), 'job_id': key, 'usb_no_password': True, 'registry': str(self.station.path),
                            'backup_dir': str(self.root / 'backups'), 'progress': str(stem.with_suffix('.progress.json')),
                            'stop_file': str(stem.with_suffix('.stop'))})

    def resume_production(self, payload=None):
        with self._lock:
            self._require_idle()
            if self._diagnostic:
                raise RuntimeError('请先结束当前诊断，再继续生产')
            connection = self.browser_connection(payload or {}) if self.browser_usb else {}
            return self._resume_pending_production(connection)

    def abandon_production(self):
        with self._lock:
            self._require_idle()
            pending = self.station.pending_production_job()
            if not pending:
                raise ValueError('没有待放弃续跑的生产工单')
            with production.station_lock(self.station.path):
                self.station.close_production_job(pending[0], completed=False)
            self._pending_production = self.station.pending_production_job()
            self._progress = self._stop_file = None
            self._status = {'operation': production.OPERATION, 'running': False, 'stopping': False,
                            'started_at': pending[1], 'finished_at': now(), 'error': '',
                            'production_mode': pending[2]['production_mode'],
                            'result': {'result': 'OK', 'state': 'abandoned', 'message': '已放弃续跑，保留生产记录和设备绑定'}}
            return self.status()

    def start_operation(self, payload, firmware_spec=None):
        payload = object_value(payload, '设备操作')
        operation = payload.get('operation')
        if not isinstance(operation, str) or operation not in OPERATIONS:
            raise ValueError('不支持此设备操作')
        port = (browser_port if self.browser_usb else usb_port)(payload.get('port', ''))
        with self._lock:
            self._require_idle()
            job = {'operation': operation, 'port': port}
            if self.browser_usb:
                job['browser_key'] = browser_key(payload.get('browser_key'))
            if operation not in ('inspect', 'identify-rom'):
                job['expected_mac'] = backend.require_mac(payload.get('expected_mac'))
            if operation in ('live', 'diagnostic-start', 'diagnostic-stop', 'test', 'flash', panel_settings.OPERATION,
                             panel_settings.SN_CORRECTION_OPERATION):
                sn = payload.get('expected_sn')
                if sn:
                    job['expected_sn'] = panel_settings.require_sn(sn)

            if self._diagnostic:
                if operation in ('flash', 'identify-rom', panel_settings.OPERATION, 'diagnostic-start'):
                    raise RuntimeError('请先结束当前诊断')
                if operation != 'inspect' and (port, job.get('expected_mac')) != (
                        self._diagnostic['port'], self._diagnostic['mac']):
                    raise ValueError('请先切换回正在诊断的设备')
            elif operation == 'test':
                raise ValueError('请先对当前设备启动诊断')

            if operation == 'test':
                self._prepare_test(job, payload)
            elif operation == panel_settings.SN_CORRECTION_OPERATION:
                if not job.get('expected_sn'):
                    raise ValueError('请先读取当前 SN')
                job['target_sn'] = panel_settings.correction_sn(payload.get('target_sn'))
                self.station.preflight_identity_change(job['expected_sn'], job['expected_mac'],
                                                       job['target_sn'], job['expected_mac'])
            elif operation == panel_settings.OPERATION:
                if not job.get('expected_sn'):
                    raise ValueError('请先读取面板当前 SN')
                job['usb_no_password'] = True
                settings = object_value(payload.get('settings'), '运行参数')
                if settings.keys() - panel_settings.SETTING_VALUES.keys() - SERVER_FIELDS.keys():
                    raise ValueError('发现不支持的面板运行参数')
                job['settings'] = {key: numeric_value(value, key, panel_settings.SETTING_VALUES[key])
                                   for key, value in settings.items() if key in panel_settings.SETTING_VALUES}
                job['settings'].update(validate_servers({key: value for key, value in settings.items()
                                                         if key in SERVER_FIELDS}))
                job['model'] = write_text(payload.get('model', ''), '机型', 24).upper()
                if job['model'] and job['model'] not in PROFILES:
                    raise ValueError('请选择可用的逆变器机型')
                if not job['settings'] and not job['model']:
                    raise ValueError('请至少选择一项要修改的运行参数')
                job['operator'] = write_text(payload.get('operator', ''), '操作员', 80)
            elif operation == 'flash':
                self._prepare_flash(job, payload, firmware_spec)
            return self._start(job)

    def _prepare_test(self, job, payload):
        if self._diagnostic['sn']:
            job.setdefault('expected_sn', self._diagnostic['sn'])
        purpose = write_text(payload.get('test_purpose') or '单项诊断', '测试用途', 24)
        if purpose not in TEST_PURPOSES or (purpose != '单项诊断' and not self._diagnostic['sn']):
            raise ValueError('出厂测试或返修复测须先读取已出厂写入的 SN')
        if self._diagnostic.get('sn') and job.get('expected_sn') != self._diagnostic['sn']:
            raise ValueError('测试 SN 与启动诊断时不同，请重新启动诊断')
        fault = write_text(payload.get('test_fault') or '', '故障单', 80)
        if purpose == '返修复测' and not any(item['id'] == fault and item['status'] == 'RETEST'
                                             for item in self.station.faults(job['expected_sn'])):
            raise ValueError('请先选本设备已进入待复测的故障单')
        if purpose != '返修复测' and fault:
            raise ValueError('只有返修复测可关联故障单')
        evidence = object_value(payload.get('evidence', {}), '检测观察值')
        if evidence.keys() - TEST_FIELDS or any(value not in ('PASS', 'FAIL', 'PENDING') for value in evidence.values()):
            raise ValueError('检测观察值无效')
        job.update(test_purpose=purpose, test_fault=fault, evidence=dict(evidence),
                   archive_test=bool(self._diagnostic['sn']),
                   operator=write_text(payload.get('operator', ''), '操作员', 80),
                   test_baseline=self._diagnostic['baseline'].copy())
        inputs = {key: measurements(payload, key) for key in ('limits', 'references')}
        for key, value in inputs.items():
            if value:
                path = self.root / 'reports' / f'web-test-{uuid4().hex}.{key}.json'
                backend.factory.save(path, value)
                job[key] = str(path)

    def _prepare_flash(self, job, payload, firmware_spec):
        spec = object_value(firmware_spec, '已上传固件')
        first_install = flag(payload, 'first_install')
        baud = numeric_value(payload.get('flash_baud', production.flasher.DEFAULT_BAUD),
                             '烧录波特率', production.flasher.BAUD_RATES)
        if self.browser_usb:
            image = production.prepare_firmware(spec, first_install)
            job.update(first_install=first_install, baud=baud, firmware=spec, firmware_sha256=image.digest)
            return
        job.update(first_install=first_install, baud=baud, backup_dir=str(self.root/'backups'))
        if spec.get('release'):
            release = Path(spec['release'])
            manifest = backend.load_json(release/'flash_manifest.json')
            model = backend.validate_flash_model(None, manifest)
            production.flasher.load_release(release, model)
            job.update(release=str(release), expected_model=model)
        elif spec.get('bin_kind') == 'app' and spec.get('layout') and not first_install:
            info = flash_single_bin.describe(spec['bin_file'], 'app')
            job.update(operation='flash-bin', bin_file=str(spec['bin_file']), bin_kind='app', layout=str(spec['layout']),
                       bin_sha256=info['sha256'], expected_model=info['model'])
        else:
            raise ValueError('固件维护请选择分段固件目录或带分区模板的应用 BIN；合并 BIN 可用于逐台生产')

    def stop(self):
        with self._lock:
            if not self.busy or not self._stop_file:
                return self.status()
            self._stop_file.touch(exist_ok=True)
            self._status['stopping'] = True
            return self.status()

    def wait(self, timeout=None):
        with self._lock:
            thread = self._thread
        if thread and thread is not threading.current_thread():
            thread.join(timeout)
        return self.status()

    def _record(self, job, report):
        operation = job['operation']
        if operation == 'inspect':
            sn = active_serial(report)
            if sn:
                self.station.attach(sn, backend.require_mac(report.get('mac')), report.get('model', ''))
            report['archive_sn'] = sn
        elif operation == panel_settings.SN_CORRECTION_OPERATION:
            mac = backend.require_mac(job['expected_mac'], report.get('mac', ''))
            if report.get('verified_sn') != job['target_sn'] or report.get('verified_mac') != mac:
                raise ValueError('SN 更正后的读回身份与工单不一致')
            self.station.commit_identity_change(job['expected_sn'], mac, job['target_sn'], mac,
                                                verified_sn=report['verified_sn'], verified_mac=report['verified_mac'])
        elif operation in ('test', panel_settings.OPERATION):
            mac = backend.require_mac(job['expected_mac'], report.get('mac', ''))
            sn = job.get('expected_sn')
            if not sn:
                return
            if report.get('sn') != sn or report.get('runtime_sn') != sn:
                raise ValueError('设备结果 SN 与原工单不一致')
            if operation == 'test':
                if not job['archive_test']:
                    return
                self.station.attach(sn, mac)
                report['station_test_id'] = self.station.record_test(sn, mac, report, job['test_purpose'],
                                                                     job['operator'], job['test_fault'] or None)
            elif report.get('changed'):
                for label in ('before', 'after'):
                    readback = report[label]
                    backend.require_mac(mac, readback.get('mac', ''))
                    if readback.get('sn') != sn:
                        raise ValueError('修改前后板卡 SN 与工单不一致')
                self.station.attach(sn, mac, panel_settings.PANEL)
                self.station.record_runtime_change(sn, mac, report['before'], report['after'], job['operator'])

    def _run(self, job):
        report, error, diagnostic = None, '', None
        operation = job['operation']
        try:
            report = object_value(self.execute(job, b''), '设备报告')
            if report.get('result') != 'OK':
                raise RuntimeError(report.get('message') or '设备操作未通过校验')
            report.setdefault('port', job.get('port', ''))
            report.setdefault('operation', operation)
            report.setdefault('captured_at', now())
            if operation in ('diagnostic-start', 'diagnostic-stop', 'live'):
                mac = backend.require_mac(job['expected_mac'], report.get('mac', ''))
                sn = job.get('expected_sn')
                if sn and report.get('runtime_sn') != sn:
                    raise ValueError('设备当前 SN 与工单不一致，请重新识别')
                if operation == 'diagnostic-start':
                    baseline = {key: value for key, value in (report.get('inverter') or {}).items()
                                if key in DIAGNOSTIC_FIELDS and type(value) is int and value >= 0}
                    diagnostic = {'port': job['port'], 'mac': mac, 'sn': active_serial(report),
                                  'baseline': baseline}
            self._record(job, report)
        except (Exception, SystemExit) as failure:
            error = backend.friendly_error(failure, operation)
            if report and report.get('result') == 'OK':
                report['result'] = 'ERROR'
                report['message'] = error
        finally:
            with self._lock:
                if operation == production.OPERATION and not error and report and report.get('state') == 'complete':
                    try:
                        self.station.close_production_job(job['job_id'], completed=True)
                        self._pending_production = self.station.pending_production_job()
                    except Exception as failure:
                        error = backend.friendly_error(failure, operation)
                if operation in ('diagnostic-stop', 'test'):
                    self._diagnostic = None
                if diagnostic:
                    self._diagnostic = diagnostic
                    self._diagnostic_deadline = time.monotonic() + 30
                self._status.update(running=False, stopping=False, result=report, error=error, finished_at=now())
                self._browser_access = None
                if operation in ('flash', 'flash-bin') and not error:
                    self._status['progress'] = None
