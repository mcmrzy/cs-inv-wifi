"""Local station database and portable archives. Device access lives in workers."""

import contextlib
import csv
import datetime
import json
import os
import re
import sqlite3
from pathlib import Path
from uuid import uuid4

from factory_tool import require_mac
from panel_batch import archive_device_model, initialize_ledger


SCHEMA = {
    'station_meta': ('sn', 'details'),
    'station_events': ('id', 'sn', 'time', 'kind', 'title', 'details'),
    'station_faults': ('id', 'sn', 'status', 'symptom', 'test_id', 'created'),
    'station_templates': ('name', 'options'),
    'station_jobs': ('id', 'time', 'details'),
    'station_preferences': ('name', 'options'),
}
TABLE_SQL = (
    'CREATE TABLE IF NOT EXISTS station_meta(sn TEXT PRIMARY KEY, details TEXT NOT NULL)',
    '''CREATE TABLE IF NOT EXISTS station_events(id TEXT PRIMARY KEY, sn TEXT NOT NULL,
        time TEXT NOT NULL, kind TEXT NOT NULL, title TEXT NOT NULL, details TEXT NOT NULL)''',
    'CREATE INDEX IF NOT EXISTS station_events_device ON station_events(sn, time)',
    '''CREATE TABLE IF NOT EXISTS station_faults(id TEXT PRIMARY KEY, sn TEXT NOT NULL,
        status TEXT NOT NULL, symptom TEXT NOT NULL, test_id TEXT, created TEXT NOT NULL)''',
    'CREATE INDEX IF NOT EXISTS station_faults_device ON station_faults(sn, status)',
    'CREATE TABLE IF NOT EXISTS station_templates(name TEXT PRIMARY KEY, options TEXT NOT NULL)',
    'CREATE TABLE IF NOT EXISTS station_jobs(id TEXT PRIMARY KEY, time TEXT NOT NULL, details TEXT NOT NULL)',
    'CREATE TABLE IF NOT EXISTS station_preferences(name TEXT PRIMARY KEY, options TEXT NOT NULL)',
    '''CREATE TABLE IF NOT EXISTS panel_production(sn TEXT PRIMARY KEY, mac TEXT NOT NULL UNIQUE,
        hardware_number TEXT NOT NULL UNIQUE, plan_hash TEXT NOT NULL, phase TEXT NOT NULL, details TEXT NOT NULL)''',
)
LEGACY = {
    'devices': ('sn', 'mac', 'status'),
    'panel_batch': ('mac', 'sn', 'model', 'boot', 'written_at', 'checked_at', 'live_profile', 'check_status'),
    'panel_production': ('sn', 'mac', 'hardware_number', 'plan_hash', 'phase', 'details'),
}
METADATA = frozenset(('remarks', 'device_model', 'inverter_model', 'inverter_version', 'hw_system', 'hw_controller', 'hw_dsp',
                      'hw_bms', 'hw_comm', 'batch', 'work_order', 'station_id'))
TEST_PURPOSES = frozenset(('出厂测试', '单项诊断', '返修复测'))
FAULT_TRANSITIONS = {'OPEN': {'OPEN', 'IN_REPAIR', 'RETEST'},
                     'IN_REPAIR': {'IN_REPAIR', 'RETEST'}, 'RETEST': {'IN_REPAIR', 'RETEST'}}
MANUAL_FAULT_TRANSITIONS = {'OPEN': {'OPEN', 'IN_REPAIR', 'CLOSED'},
                            'IN_REPAIR': {'IN_REPAIR', 'CLOSED'}, 'RETEST': {'IN_REPAIR', 'CLOSED'}}


def now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat(timespec='microseconds')


def encode(data):
    return json.dumps(data, ensure_ascii=False, sort_keys=True, allow_nan=False)


def serial_number(value):
    sn = str(value or '').strip().upper()
    if not re.fullmatch(r'[A-Z0-9]{16}', sn):
        raise ValueError('SN 须为 16 位大写字母或数字')
    return sn


def write_text(value, label, maximum=1000, required=False):
    if not isinstance(value, str):
        raise ValueError(f'{label}须为文本')
    value = value.strip()
    if len(value) > maximum or '\0' in value or required and not value:
        raise ValueError(f'{label}内容为空或超出 {maximum} 字')
    return value


def archive_trashed(events):
    visibility = next((item['details'] for item in events if item['kind']=='archive_visibility'), {})
    return visibility.get('trashed') is True


class Station:
    def __init__(self, path, *, functional_testing=True):
        self.path = Path(path).resolve()
        self.functional_testing = functional_testing
        self.path.parent.mkdir(parents=True, exist_ok=True)
        with self.connection() as db:
            initialize_ledger(db)
            with db:
                for stmt in TABLE_SQL:
                    db.execute(stmt)

    @contextlib.contextmanager
    def connection(self):
        with contextlib.closing(sqlite3.connect(self.path, timeout=10)) as db:
            db.row_factory = sqlite3.Row
            with db:
                yield db

    def _binding(self, db, sn, mac=None):
        row = db.execute('SELECT * FROM devices WHERE sn=?', (serial_number(sn),)).fetchone()
        if not row:
            raise ValueError('工位没有这台设备的档案')
        if mac is not None:
            require_mac(row['mac'], mac)
        return row

    def attach(self, sn, mac, model=''):
        sn, mac = serial_number(sn), require_mac(mac)
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            self._require_identity_available(db, sn, mac)
            existing = db.execute('SELECT sn,mac FROM devices WHERE sn=? OR mac=?', (sn, mac)).fetchall()
            if any((row['sn'], row['mac']) != (sn, mac) for row in existing):
                raise ValueError('SN 或 MAC 已绑定其他设备')
            if not existing:
                db.execute('INSERT INTO devices VALUES(?,?,?)', (sn, mac, 'observed'))
                db.execute('INSERT INTO station_meta VALUES(?,?)', (sn, encode({'model': model})))

    def _details(self, row):
        original = json.loads(row['production'] or '{}')
        metadata = json.loads(row['metadata'] or '{}')
        return {**original, **metadata,
                'model': row['legacy_model'] or metadata.get('model') or original.get('model',''),
                'sn': row['sn'], 'mac': row['mac']}

    def _state(self, row, events, active_fault):
        if active_fault:
            return '返修中'
        if row['status'] != 'readback_verified':
            return '已登记' if row['status']=='observed' else '待烧录复核'
        if not self.functional_testing:
            return '已烧录复核'
        for event in events:
            detail = event['details']
            if event['kind']=='identity_change':
                break
            if event['kind']=='runtime_change':
                return '待出厂测试'
            if event['kind']=='test' and detail.get('purpose') in ('出厂测试','返修复测'):
                return {'PASS':'可出厂', 'FAIL':'测试失败', 'PENDING':'待出厂测试'}[detail['report']['overall']]
        return '待出厂测试'

    def _rows(self, db, sn=None):
        sql = '''SELECT d.*, p.details AS production, m.details AS metadata, b.model AS legacy_model
                 FROM devices d LEFT JOIN panel_production p ON p.sn=d.sn AND p.mac=d.mac
                 LEFT JOIN panel_batch b ON b.sn=d.sn AND b.mac=d.mac
                 LEFT JOIN station_meta m ON m.sn=d.sn'''
        return db.execute(sql + (' WHERE d.sn=?' if sn else ' ORDER BY d.sn'), (sn,) if sn else ())

    def _timeline(self, db, sn):
        return [{**dict(row), 'details':json.loads(row['details'])} for row in db.execute(
            'SELECT * FROM station_events WHERE sn=? ORDER BY time DESC,rowid DESC', (sn,))]

    def _summary(self, row, details, events, active_fault):
        return {'sn':row['sn'], 'mac':row['mac'], 'hardware_number':details.get('hardware_number',''),
                'model':details.get('model',''), 'device_model':details.get('device_model',''),
                'inverter_model':details.get('inverter_model',''),
                'remarks':details.get('remarks',''), 'trashed':archive_trashed(events),
                'status':self._state(row, events, active_fault)}

    def search(self, query='', *, trashed=False):
        keyword = query.strip().casefold()
        with self.connection() as db:
            active = {row[0] for row in db.execute("SELECT DISTINCT sn FROM station_faults WHERE status<>'CLOSED'")}
            summaries = []
            for row in self._rows(db):
                details = self._details(row)
                keys = (row['sn'], row['mac'], details.get('hardware_number'), details.get('batch'),
                        details.get('model'), details.get('device_model'), details.get('inverter_model'),
                        details.get('board_model'), details.get('board_version'), details.get('remarks'))
                if not keyword or any(keyword in str(value or '').casefold() for value in keys):
                    summary = self._summary(row, details, self._timeline(db, row['sn']), row['sn'] in active)
                    if summary['trashed']==trashed:
                        summaries.append(summary)
            return summaries

    def device(self, sn):
        with self.connection() as db:
            sn = self._binding(db,sn)['sn']
            row = self._rows(db, sn).fetchone()
            details = self._details(row)
            events = self._timeline(db, sn)
            active_fault = db.execute("SELECT 1 FROM station_faults WHERE sn=? AND status<>'CLOSED'",(sn,)).fetchone()
            summary = self._summary(row, details, events, active_fault)
            if row['production']:
                production = json.loads(row['production'])
                events.append({'kind':'production', 'time':production.get('verified_at') or production.get('production_time',''),
                               'title':'生产烧录 · '+production.get('phase', ''), 'details':production})
                events.sort(key=lambda event:event['time'], reverse=True)
            return {**summary, 'details':details, 'timeline':events}

    def _event(self, db, sn, kind, title, details):
        key = uuid4().hex
        db.execute('INSERT INTO station_events VALUES(?,?,?,?,?,?)', (key, sn, now(), kind, title, encode(details)))
        return key

    def _identity_bindings(self, db):
        bindings = []
        for row in db.execute("SELECT details FROM station_events WHERE kind='identity_change'"):
            details = json.loads(row['details'])
            if isinstance(details.get('before'), dict):
                bindings.append((serial_number(details['before'].get('sn')),
                                 require_mac(details['before'].get('mac'))))
        return bindings

    def _require_identity_available(self, db, sn, mac):
        retired = self._identity_bindings(db)
        if any(sn==old_sn or mac==old_mac for old_sn,old_mac in retired):
            raise ValueError('该 SN 或 MAC 已停用，请核对设备档案')

    def preflight_identity_change(self, sn, mac, new_sn, new_mac):
        sn, mac = serial_number(sn), require_mac(mac)
        new_sn, new_mac = serial_number(new_sn), require_mac(new_mac)
        with self.connection() as db:
            binding = self._binding(db, sn, mac)
            production = db.execute('SELECT phase FROM panel_production WHERE sn=? AND mac=?', (sn,binding['mac'])).fetchone()
            if production and production['phase'] not in ('VERIFIED','FLASHED'):
                raise ValueError('该设备仍有未完成的生产工单，不能修改身份')
            if (new_sn,new_mac)!=(sn,binding['mac']):
                if new_sn!=sn or new_mac!=binding['mac']:
                    self._require_identity_available(db, new_sn, new_mac)
                occupied = db.execute('SELECT sn,mac FROM devices WHERE (sn=? OR mac=?) AND (sn<>? OR mac<>?)',
                                      (new_sn,new_mac,sn,binding['mac'])).fetchall()
                if occupied:
                    raise ValueError('目标 SN 或 MAC 已绑定其他设备')
        return {'sn':sn,'mac':binding['mac'],'new_sn':new_sn,'new_mac':new_mac}

    def commit_identity_change(self, sn, mac, new_sn, new_mac, *, verified_sn, verified_mac):
        target = self.preflight_identity_change(sn, mac, new_sn, new_mac)
        sn, mac, new_sn, new_mac = target['sn'], target['mac'], target['new_sn'], target['new_mac']
        if serial_number(verified_sn)!=new_sn or require_mac(verified_mac)!=new_mac:
            raise ValueError('档案修改必须与设备重启后的实际读回 SN 和 MAC 一致')
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            self._binding(db, sn, mac)
            if (new_sn,new_mac)==(sn,mac):
                return None
            self._require_identity_available(db, new_sn, new_mac)
            occupied = db.execute('SELECT sn,mac FROM devices WHERE (sn=? OR mac=?) AND (sn<>? OR mac<>?)',
                                  (new_sn,new_mac,sn,mac)).fetchall()
            if occupied:
                raise ValueError('目标 SN 或 MAC 已绑定其他设备')
            if new_sn!=sn:
                db.execute('UPDATE station_meta SET sn=? WHERE sn=?',(new_sn,sn))
                db.execute('UPDATE station_events SET sn=? WHERE sn=?',(new_sn,sn))
                db.execute('UPDATE station_faults SET sn=? WHERE sn=?',(new_sn,sn))
            if new_mac!=mac:
                db.execute('UPDATE panel_batch SET mac=? WHERE sn=? AND mac=?',(new_mac,sn,mac))
                db.execute('UPDATE panel_production SET mac=? WHERE sn=? AND mac=?',(new_mac,sn,mac))
            if new_sn!=sn:
                db.execute('UPDATE panel_batch SET sn=? WHERE sn=?',(new_sn,sn))
                db.execute('UPDATE panel_production SET sn=? WHERE sn=?',(new_sn,sn))
            db.execute('DELETE FROM devices WHERE sn=? AND mac=?',(sn,mac))
            db.execute('INSERT INTO devices VALUES(?,?,?)',(new_sn,new_mac,'readback_verified'))
            if new_sn!=sn:
                row = db.execute('SELECT details FROM panel_production WHERE sn=? AND mac=?',(new_sn,new_mac)).fetchone()
                if row:
                    details=json.loads(row['details'])
                    details.update(sn=new_sn,mac=new_mac)
                    db.execute('UPDATE panel_production SET details=? WHERE sn=? AND mac=?',
                               (encode(details),new_sn,new_mac))
            return self._event(db,new_sn,'identity_change','设备身份已更正',
                               {'before':{'sn':sn,'mac':mac},'after':{'sn':new_sn,'mac':new_mac},
                                'verified_readback':{'sn':new_sn,'mac':new_mac}})

    def set_archive_visibility(self, sn, mac, *, trashed, operator=''):
        if type(trashed) is not bool:
            raise ValueError('请选择移入回收站或恢复')
        operator = write_text(operator, '操作员', 80)
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            binding = self._binding(db, sn, require_mac(mac))
            if archive_trashed(self._timeline(db, binding['sn'])) == trashed:
                return None
            title = '档案移入回收站' if trashed else '从回收站恢复档案'
            return self._event(db, binding['sn'], 'archive_visibility', title,
                               {'mac':binding['mac'],'trashed':trashed,'operator':operator})

    def save_job(self, job, *, resumable=False):
        key = uuid4().hex
        details = {k:job[k] for k in ('operation','rows','defaults','firmware','firmware_sha256','first_install') if k in job}
        with self.connection() as db:
            if resumable:
                db.execute('BEGIN IMMEDIATE')
                if self._pending_production_job(db):
                    raise RuntimeError('有未完成的生产工单，请先继续或放弃续跑')
                details.update({k:job[k] for k in ('port','flash_baud','production_mode','pause_boundary')})
                details['continuation'] = 'pending'
            db.execute('INSERT INTO station_jobs VALUES(?,?,?)', (key, now(), encode(details)))
        return key

    def _pending_production_job(self, db):
        return db.execute("""SELECT id,time,details FROM station_jobs
            WHERE json_extract(details,'$.operation')='panel-production'
            AND json_extract(details,'$.continuation')='pending' ORDER BY time DESC LIMIT 1""").fetchone()

    def pending_production_job(self):
        with self.connection() as db:
            row = self._pending_production_job(db)
            return (row['id'], row['time'], json.loads(row['details'])) if row else None

    def close_production_job(self, key, *, completed):
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            db.execute("""UPDATE station_jobs SET details=json_set(details,'$.continuation',?)
                WHERE id=? AND json_extract(details,'$.continuation')='pending'""",
                ('completed' if completed else 'abandoned', key))

    def record_test(self, sn, mac, report, purpose, operator='', fault_id=None):
        if purpose not in TEST_PURPOSES or report.get('overall') not in ('PASS','FAIL','PENDING'):
            raise ValueError('测试用途或结论无效')
        if purpose=='返修复测' and not fault_id:
            raise ValueError('返修复测须关联故障单')
        sn = serial_number(sn)
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            self._binding(db, sn, require_mac(mac))
            if fault_id:
                fault = self._fault(db, fault_id)
                if purpose!='返修复测' or (fault['sn'], fault['status']) != (sn,'RETEST'):
                    raise ValueError('所选故障单未进入本设备的待复测状态')
            key = self._event(db, sn, 'test', purpose+' · '+report['overall'],
                              {'purpose':purpose, 'operator':operator, 'fault_id':fault_id, 'report':report})
            if fault_id and report['overall']=='PASS':
                db.execute("UPDATE station_faults SET status='CLOSED' WHERE id=?", (fault_id,))
                self._event(db, sn, 'fault', '复测通过 · 故障关闭', {'fault_id':fault_id,'test_id':key})
            return key

    def record_runtime_change(self, sn, mac, before, after, operator=''):
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            sn = self._binding(db, sn, require_mac(mac))['sn']
            return self._event(db, sn, 'runtime_change', '运行配置变更 · 已读回',
                               {'before':before,'after':after,'operator':operator})

    def update_archive(self, sn, changes, operator='', *, registered=()):
        if not changes or changes.keys()-METADATA:
            raise ValueError('请选择可编辑的档案字段')
        changes = {key:write_text(value,'适用逆变器型号',120) if key=='inverter_model' else write_text(value,key)
                   for key,value in changes.items()}
        if 'device_model' in changes:
            changes['device_model'] = archive_device_model(changes['device_model'], registered=registered)
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            row = self._rows(db, serial_number(sn)).fetchone()
            if not row:
                raise ValueError('工位没有这台设备的档案')
            current = self._details(row)
            changed = {k:v for k,v in changes.items() if current.get(k,'')!=v}
            if changed:
                fields = json.loads(row['metadata'] or '{}')
                db.execute('INSERT OR REPLACE INTO station_meta VALUES(?,?)',(row['sn'],encode({**fields,**changed})))
                return self._event(db, row['sn'], 'metadata_change', '档案资料变更',
                    {'before':{key:current.get(key,'') for key in changed},'after':changed,'operator':operator})

    def faults(self, sn=''):
        with self.connection() as db:
            sql = 'SELECT * FROM station_faults'
            return [dict(row) for row in db.execute(sql+(' WHERE sn=?' if sn else '')+' ORDER BY created DESC',
                                                   (serial_number(sn),) if sn else ())]

    def _fault(self, db, key):
        row = db.execute('SELECT * FROM station_faults WHERE id=?', (str(key),)).fetchone()
        if not row:
            raise ValueError('故障单不存在')
        return row

    def add_fault(self, sn, symptom, operator='', test_id=None):
        symptom = write_text(symptom,'故障现象',required=True)
        key = uuid4().hex
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            sn = self._binding(db,sn)['sn']
            if test_id:
                test = next((item for item in self._timeline(db,sn) if item['id']==test_id and item['kind']=='test'),None)
                if not test or test['details']['report']['overall']!='FAIL':
                    raise ValueError('请选本设备已失败的测试记录')
            db.execute('INSERT INTO station_faults VALUES(?,?,?,?,?,?)',(key,sn,'OPEN',symptom,test_id,now()))
            self._event(db,sn,'fault','登记故障',{'fault_id':key,'symptom':symptom,'test_id':test_id,'operator':operator})
        return key

    def update_fault(self, key, status, note, operator=''):
        note = write_text(note,'处理记录',required=True)
        with self.connection() as db:
            db.execute('BEGIN IMMEDIATE')
            fault = self._fault(db,key)
            transitions = FAULT_TRANSITIONS if self.functional_testing else MANUAL_FAULT_TRANSITIONS
            if status not in transitions.get(fault['status'],set()):
                raise ValueError('当前状态无法执行此操作，关闭故障单须通过关联复测' if self.functional_testing
                                 else '当前状态无法执行此操作')
            db.execute('UPDATE station_faults SET status=? WHERE id=?',(status,key))
            self._event(db,fault['sn'],'fault','故障处理',
                        {'fault_id':key,'before':fault['status'],'after':status,'note':note,'operator':operator})

    def save_template(self, name, options):
        name = write_text(name,'模板名',80,required=True)
        with self.connection() as db:
            db.execute('INSERT OR REPLACE INTO station_templates VALUES(?,?)',(name,encode(options)))

    def templates(self):
        with self.connection() as db:
            return {row[0]:json.loads(row[1]) for row in db.execute('SELECT * FROM station_templates ORDER BY name')}

    def production_preferences(self, name='production'):
        with self.connection() as db:
            row = db.execute('SELECT options FROM station_preferences WHERE name=?', (name,)).fetchone()
            values = json.loads(row[0]) if row else {}
            return values if isinstance(values,dict) else {}

    def save_production_preferences(self, values, name='production'):
        with self.connection() as db:
            db.execute('INSERT INTO station_preferences VALUES(?,?) '
                       'ON CONFLICT(name) DO UPDATE SET options=excluded.options', (name, encode(values)))

    def _export_target(self, destination, suffixes):
        out = Path(destination).resolve()
        if out==self.path or out.suffix.lower() not in suffixes:
            raise ValueError('请选择不同于工位主库的有效导出文件')
        return out, out.with_name('.'+out.name+'.'+uuid4().hex+'.tmp')

    def backup(self, destination):
        out, temporary = self._export_target(destination, {'.db','.sqlite','.sqlite3'})
        try:
            with self.connection() as current, contextlib.closing(sqlite3.connect(temporary)) as copy:
                current.backup(copy)
                if copy.execute('PRAGMA quick_check').fetchone()[0]!='ok':
                    raise ValueError('数据库副本完整性校验失败')
            temporary.replace(out)
        finally:
            temporary.unlink(missing_ok=True)

    def export_csv(self, destination, *, omit=()):
        from panel_production import ARCHIVE_COLUMNS, csv_cell
        out, temporary = self._export_target(destination, {'.csv'})
        fields = tuple(key for key in (*ARCHIVE_COLUMNS,'inverter_model','station_status') if key not in omit)
        with self.connection() as db:
            entries = []
            active = {row[0] for row in db.execute("SELECT DISTINCT sn FROM station_faults WHERE status<>'CLOSED'")}
            for row in self._rows(db):
                events = self._timeline(db,row['sn'])
                if archive_trashed(events):
                    continue
                details = self._details(row)
                details.setdefault('status',row['status'])
                details['station_status'] = self._state(row, events, row['sn'] in active)
                entries.append({key:csv_cell(details.get(key,'')) for key in fields})
        try:
            with temporary.open('w',encoding='utf-8-sig',newline='') as stream:
                writer = csv.DictWriter(stream,fieldnames=fields)
                writer.writeheader()
                writer.writerows(entries)
                stream.flush()
                os.fsync(stream.fileno())
            temporary.replace(out)
        finally:
            temporary.unlink(missing_ok=True)
        return len(entries)

    def _read_import(self, source):
        if source.suffix.lower()=='.csv':
            from panel_production import ARCHIVE_COLUMNS
            data = {'devices':[], 'station_meta':[]}
            with source.open(encoding='utf-8-sig',newline='') as stream:
                reader = csv.DictReader(stream,strict=True)
                fields = reader.fieldnames or []
                if not {'sn','mac'}<=set(fields) or len(fields)!=len(set(fields)):
                    raise ValueError('旧档案 CSV 至少须有 sn 与 mac 列')
                if set(fields)-set(ARCHIVE_COLUMNS)-{'written_at','checked_at','inverter_model','station_status'}:
                    raise ValueError('CSV 包含无法识别的档案字段')
                for row in reader:
                    if None in row or None in row.values():
                        raise ValueError(f'CSV 第 {reader.line_num} 行列数不正确')
                    sn, mac = serial_number(row['sn']), require_mac(row['mac'])
                    status = ('readback_verified' if row.get('status') in ('VERIFIED','readback_verified')
                              else 'observed')
                    details = {k:v for k,v in row.items() if v and k not in ('sn','mac','station_status')}
                    if 'device_model' in details:
                        details['device_model'] = archive_device_model(details['device_model'], allow_custom=True)
                    data['devices'].append((sn,mac,status))
                    data['station_meta'].append((sn,encode(details)))
            return data
        if source.suffix.lower() not in ('.db','.sqlite','.sqlite3'):
            raise ValueError('请选择 SQLite 数据库或 CSV 档案')
        with contextlib.closing(sqlite3.connect(source.as_uri()+'?mode=ro',uri=True)) as archive:
            archive.execute('PRAGMA trusted_schema=OFF')
            if archive.execute('PRAGMA quick_check').fetchone()[0]!='ok':
                raise ValueError('源数据库完整性校验失败')
            names = {row[0] for row in archive.execute("SELECT name FROM sqlite_master WHERE type='table'")}
            if 'devices' not in names:
                raise ValueError('数据库缺少已支持的设备台账表')
            data = {}
            for table, columns in {**LEGACY, **SCHEMA}.items():
                if table not in names:
                    continue
                present = {row[1] for row in archive.execute(f'PRAGMA table_info({table})')}
                required = columns[:4] if table=='panel_batch' else columns
                if not set(required)<=present:
                    raise ValueError(f'不支持的数据库表结构 {table}')
                projection = ','.join(column if column in present else 'NULL' for column in columns)
                data[table] = archive.execute(f'SELECT {projection} FROM {table}').fetchall()
        return data

    def _merge(self, db, data):
        report = {'added':0,'existing':0,'conflicts':[]}
        bound = {row['sn']:row['mac'] for row in db.execute('SELECT sn,mac FROM devices')}
        addresses = {mac:sn for sn,mac in bound.items()}
        numbers = {self._details(row).get('hardware_number'):row['sn'] for row in self._rows(db)
                   if self._details(row).get('hardware_number')}
        for sn,mac,status in data['devices']:
            sn, mac = serial_number(sn), require_mac(mac)
            if bound.get(sn,mac)!=mac or addresses.get(mac,sn)!=sn:
                report['conflicts'].append(f'{sn} / {mac} 的设备绑定冲突')
                continue
            if sn in bound:
                report['existing'] += 1
                continue
            db.execute('INSERT INTO devices VALUES(?,?,?)',(sn,mac,status))
            bound[sn], addresses[mac] = mac, sn
            report['added'] += 1
        for table, rows in data.items():
            if table=='devices':
                continue
            columns = {**LEGACY, **SCHEMA}[table]
            for values in rows:
                values = list(values)
                fields = dict(zip(columns,values))
                key = values[0]
                allowed_sn = fields.get('sn')
                if allowed_sn and (allowed_sn not in bound or fields.get('mac',bound[allowed_sn])!=bound[allowed_sn]):
                    report['conflicts'].append(f'{table} / {key} 的设备绑定无法核对')
                    continue
                for name in ('options','details'):
                    if name in fields:
                        payload = json.loads(fields[name])
                        if not isinstance(payload,dict):
                            raise ValueError(f'{table} / {key} 数据格式不正确')
                number = fields.get('hardware_number') if table=='panel_production' else (
                    json.loads(fields['details']).get('hardware_number') if table=='station_meta' else None)
                if number and numbers.get(number,allowed_sn)!=allowed_sn:
                    report['conflicts'].append(f'硬件编号 {number} 已关联到其他 SN')
                    continue
                current = db.execute(f"SELECT {','.join(columns)} FROM {table} WHERE {columns[0]}=?",(key,)).fetchone()
                if current and table=='station_preferences':
                    continue
                if current and tuple(current)!=tuple(values):
                    if table=='station_meta':
                        before, incoming = json.loads(current[1]), json.loads(values[1])
                        if any(k in before and before[k]!=v for k,v in incoming.items()):
                            report['conflicts'].append(f'{key} 的档案字段冲突')
                        else:
                            db.execute('UPDATE station_meta SET details=? WHERE sn=?',(encode({**before,**incoming}),key))
                    else:
                        report['conflicts'].append(f'{table} / {key} 有不同历史记录')
                    continue
                if not current:
                    db.execute(f"INSERT INTO {table}({','.join(columns)}) VALUES({','.join('?' for _ in columns)})",values)
                if number:
                    numbers[number] = allowed_sn
        return report

    def import_data(self, source, preview=False):
        source = Path(source).resolve()
        if source==self.path or not source.is_file():
            raise ValueError('请选择另一份有效数据库或档案')
        try:
            data = self._read_import(source)
            with self.connection() as db:
                db.execute('BEGIN IMMEDIATE')
                report = self._merge(db,data)
                if preview or report['conflicts']:
                    db.rollback()
                return report
        except (csv.Error,sqlite3.Error) as error:
            raise ValueError(f'导入失败，现有工位数据库未改变：{error}') from error
