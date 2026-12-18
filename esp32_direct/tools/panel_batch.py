"""MAC-bound CSV provisioning for CS-MB-PANEL USB workstations."""
import contextlib
import csv
import datetime
import re
import sqlite3
from pathlib import Path
from uuid import uuid4

import factory_tool as factory


# These IDs are the persisted panel_profile_t values.
PROFILES = {'AUTO': 0, '6KU': 1, '6KU PARALLEL': 2, '12KU': 4, '2KU': 5, '3KU': 7}
LIVE_PROFILES = frozenset(PROFILES.values()) - {0}
PROFILE_NAMES = {profile: name.replace('PARALLEL', 'Parallel') for name, profile in PROFILES.items()}
# The device registry uses family codes from MQTT info, independent of the UART profile.
DEVICE_MODELS = {'PWR2KH12H1':'2KU · PWR2KH12H1', '3KU':'3KU', '6KU':'6KU', '12KU':'12KU'}
OPERATIONS = ('panel-batch-write', 'panel-batch-verify')
NO_WRITE_ERRORS = {'AUTH_FAILED', 'MAC_MISMATCH', 'INVALID_ARGUMENT', 'MODEL_LOCKED',
                   'MODEL_MISMATCH', 'LOCKED', 'UNPROVISIONED', 'BUSY', 'NOT_READY', 'UNSUPPORTED'}


def archive_device_model(value, *, registered=(), allow_custom=False):
    if value is None or value == '':
        return ''
    if not isinstance(value, str) or (value not in DEVICE_MODELS and value not in registered
            and not (allow_custom and re.fullmatch(r'[A-Z0-9][A-Z0-9._-]{0,49}', value))):
        raise ValueError('请选择受支持的设备型号')
    return value


def validate_rows(rows):
    result = []
    macs, serials = set(), set()
    for line, row in enumerate(rows, 2):
        try:
            if set(row) not in ({'sn', 'model'}, {'mac', 'sn', 'model'}) or any(value is None for value in row.values()):
                raise ValueError('每行须包含 SN 和机型，MAC 可留空')
            raw_mac = row.get('mac', '').strip()
            mac = factory.require_mac(raw_mac) if raw_mac else ''
            sn = row['sn'].strip()
            model = row['model'].strip().upper()
            if not re.fullmatch(r'[A-Z0-9]{16}', sn):
                raise ValueError('SN 须为 16 位大写字母或数字')
            if model not in PROFILES:
                raise ValueError('机型须为 ' + '、'.join(PROFILES))
            if mac in macs:
                raise ValueError(f'重复 MAC {mac}')
            if sn in serials:
                raise ValueError(f'重复 SN {sn}')
        except ValueError as error:
            raise ValueError(f'CSV 第 {line} 行：{error}') from error
        if mac:
            macs.add(mac)
        serials.add(sn)
        result.append({'mac': mac, 'sn': sn, 'model': model})
    if not result:
        raise ValueError('CSV 没有设备行')
    return result


def load_panel_batch(path):
    with Path(path).open(encoding='utf-8-sig', newline='') as stream:
        reader = csv.DictReader(stream, strict=True)
        fields = reader.fieldnames or []
        if len(fields) != len(set(fields)) or set(fields) not in ({'sn', 'model'}, {'mac', 'sn', 'model'}):
            raise ValueError('CSV 表头须为 sn,model 或 mac,sn,model')
        return validate_rows(reader)


def panel_result(row, port, status, **evidence):
    return {**row, 'port': port, 'status': status, **evidence}


def initialize_ledger(db):
    with db:
        db.execute('BEGIN IMMEDIATE')
        db.execute('CREATE TABLE IF NOT EXISTS devices(sn TEXT PRIMARY KEY,mac TEXT UNIQUE,status TEXT NOT NULL)')
        db.execute('CREATE TABLE IF NOT EXISTS panel_batch(mac TEXT PRIMARY KEY,sn TEXT NOT NULL,model TEXT NOT NULL,boot INTEGER NOT NULL)')
        columns = {column[1] for column in db.execute('PRAGMA table_info(panel_batch)')}
        for name, kind in (('written_at', 'TEXT'), ('checked_at', 'TEXT'),
                           ('live_profile', 'INTEGER'), ('check_status', 'TEXT')):
            if name not in columns:
                db.execute(f'ALTER TABLE panel_batch ADD COLUMN {name} {kind}')


def export_panel_ledger(registry, destination):
    if not Path(registry).is_file():
        raise ValueError('本工位暂无批量出厂台账')
    with contextlib.closing(sqlite3.connect(registry, timeout=15)) as db:
        initialize_ledger(db)
        entries = db.execute('''SELECT p.mac,p.sn,p.model,p.live_profile,
                                COALESCE(p.check_status, CASE WHEN d.status='readback_verified'
                                    THEN 'VERIFIED' ELSE 'REBOOT_REQUIRED' END),p.written_at,p.checked_at
                                FROM panel_batch AS p JOIN devices AS d ON d.sn=p.sn AND d.mac=p.mac
                                ORDER BY p.written_at,p.sn''').fetchall()
    if not entries:
        raise ValueError('本工位暂无成功写入的批量出厂记录')
    destination = Path(destination)
    # Write beside the destination and replace only after all rows are ready.
    temporary = destination.with_name(f'.{destination.name}.{uuid4().hex}.tmp')
    try:
        with temporary.open('w', encoding='utf-8-sig', newline='') as stream:
            writer = csv.writer(stream)
            writer.writerow(('mac', 'sn', 'model', 'detected_model', 'status', 'written_at', 'checked_at'))
            for mac, sn, model, live, status, written, checked in entries:
                writer.writerow((mac, sn, PROFILE_NAMES[PROFILES[model]], PROFILE_NAMES.get(live, ''), status, written, checked))
        temporary.replace(destination)
    finally:
        temporary.unlink(missing_ok=True)
    return len(entries)


def write_panel(db, row, port, client, snapshot, password):
    mac, sn, model = row['mac'], row['sn'], row['model']
    profile = PROFILES[model]
    inverter = snapshot.get('inverter') or {}
    if snapshot.get('saved_sn') == sn and inverter.get('configured_profile') == profile:
        current = verify_panel(db, row, port, snapshot)
        if current['status'] in {'REBOOT_REQUIRED', 'VERIFIED', 'MODEL_PENDING', 'MODEL_MISMATCH'}:
            return current
    payload = bytes.fromhex(mac.replace(':', '')) + bytes([profile]) + sn.encode('ascii') + password

    # Commit the binding before sending, so a worker crash cannot make a
    # possibly written SN available for a different MAC.
    ticket = 'panel-batch:' + uuid4().hex
    with db:
        db.execute('BEGIN IMMEDIATE')
        prior = db.execute('SELECT status FROM devices WHERE sn=? AND mac=?', (sn, mac)).fetchone()
        factory.reserve_identity(db, sn, mac, commit=False)
        if prior is None:
            db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=?', (ticket, sn, mac))
        elif prior[0].startswith('panel-batch:'):
            db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=?', ('reserved', sn, mac))

    try:
        reply = client.request(21, payload)
        factory.require_mac(mac, reply.get('mac', ''))
        if reply.get('saved_sn') != sn or reply.get('configured_profile') != profile:
            raise ValueError('写入应答的 SN 或机型与工单不一致')
        boot = reply.get('boot_session')
        if type(boot) is not int:
            raise ValueError('设备未返回写入时的启动标识')
        with db:
            db.execute('INSERT OR REPLACE INTO panel_batch(mac,sn,model,boot,written_at) VALUES(?,?,?,?,?)',
                       (mac, sn, model, boot, datetime.datetime.now(datetime.timezone.utc).isoformat()))
            db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=?', ('written_waiting_reboot', sn, mac))
    except factory.FirmwareError as error:
        if error.code in NO_WRITE_ERRORS:
            with db:
                db.execute('DELETE FROM devices WHERE sn=? AND mac=? AND status=?', (sn, mac, ticket))
            raise
        return panel_result(row, port, 'WRITE_UNCERTAIN', code=error.code,
                            saved_sn=error.reply.get('saved_sn'))
    except (OSError, ValueError) as error:
        return panel_result(row, port, 'WRITE_UNCERTAIN', detail=type(error).__name__)
    finally:
        with db:
            db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=? AND status=?', ('reserved', sn, mac, ticket))
    return panel_result(row, port, 'REBOOT_REQUIRED', saved_sn=sn, configured_profile=profile)


def verify_panel(db, row, port, snapshot):
    mac, sn, model = row['mac'], row['sn'], row['model']
    write = db.execute('SELECT boot FROM panel_batch WHERE mac=? AND sn=? AND model=?', (mac, sn, model)).fetchone()
    if write is None:
        return panel_result(row, port, 'NO_WRITE_RECORD')
    if write[0] == snapshot['boot_session'] or snapshot.get('identity_pending_reboot') is True:
        return panel_result(row, port, 'REBOOT_REQUIRED')
    inverter = snapshot.get('inverter') or {}
    configured = inverter.get('configured_profile')
    live = inverter.get('live_profile')
    detected = live if type(live) is int and live in LIVE_PROFILES else None
    evidence = dict(saved_sn=snapshot.get('saved_sn'), runtime_sn=snapshot.get('runtime_sn'),
                    configured_profile=configured, live_profile=live)
    if (evidence['saved_sn'] != sn or evidence['runtime_sn'] != sn or
            snapshot.get('identity_pending_reboot') is not False or configured != PROFILES[model]):
        status = 'READBACK_MISMATCH'
    elif detected is None:
        status = 'MODEL_PENDING'
    elif configured and configured != live:
        status = 'MODEL_MISMATCH'
    else:
        status = 'VERIFIED'
    with db:
        db.execute('UPDATE panel_batch SET checked_at=?,live_profile=?,check_status=? WHERE mac=? AND sn=? AND model=? AND boot=?',
                   (datetime.datetime.now(datetime.timezone.utc).isoformat(), detected, status, mac, sn, model, write[0]))
        if status == 'VERIFIED':
            db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=?', ('readback_verified', sn, mac))
    return panel_result(row, port, status, **evidence)


def supports_batch(snapshot):
    return (snapshot.get('model') == 'CS-MB-PANEL' and snapshot.get('panel_batch_v1') is True and
            type(snapshot.get('boot_session')) is int)


def run_batch(job, password):
    rows = validate_rows(job['rows'])
    writing = job['operation'] == 'panel-batch-write'
    if writing and not (1 <= len(password) <= 64 and all(33 <= byte <= 126 for byte in password)):
        raise ValueError('请输入有效的设备管理员密码')

    connected = {}
    port_errors = []
    results = []
    with contextlib.ExitStack() as stack:
        db = stack.enter_context(contextlib.closing(sqlite3.connect(job['registry'], timeout=15)))
        initialize_ledger(db)
        bindings = dict(db.execute('SELECT sn,mac FROM devices'))
        rows = validate_rows([{**row, 'mac': row['mac'] or bindings.get(row['sn'], '')} for row in rows])
        targets = {row['mac'] for row in rows if row['mac']}
        next_row = next((row for row in rows if not row['mac']), None) if writing else None
        excluded = targets | set(bindings.values())
        for port in dict.fromkeys(job['ports']):
            try:
                with contextlib.ExitStack() as probe:
                    client = factory.Client(port)
                    probe.callback(client.close)
                    snapshot = client.request(1, timeout=2)
                    mac = factory.require_mac(snapshot.get('mac'))
                    if mac in targets or (next_row is not None and mac not in excluded and supports_batch(snapshot)):
                        connected.setdefault(mac, []).append((port, client, snapshot))
                        stack.callback(probe.pop_all().close)
            except (OSError, ValueError, factory.FirmwareError) as error:
                port_errors.append({'port': port, 'code': getattr(error, 'code', type(error).__name__)})

        next_status = 'CONNECT_NEXT_PANEL'
        if next_row is not None:
            unassigned = [(mac, matches) for mac, matches in connected.items() if mac not in excluded]
            if len(unassigned) > 1 or any(len(matches) > 1 for _, matches in unassigned):
                next_status = 'AUTO_MULTIPLE_PANELS'
            elif unassigned:
                mac, (match,) = unassigned[0]
                if port_errors:
                    next_status = 'AUTO_DISCOVERY_INCOMPLETE'
                elif match[2].get('saved_sn') not in (None, '', next_row['sn']):
                    next_status = 'AUTO_EXISTING_SN'
                else:
                    next_row['mac'] = mac

        for row in rows:
            if not row['mac']:
                status = next_status if row is next_row else ('WAITING_IN_QUEUE' if writing else 'NO_WRITE_RECORD')
                results.append(panel_result(row, '', status))
                continue
            matches = connected.get(row['mac'], [])
            if len(matches) != 1:
                status = 'DUPLICATE_MAC' if matches else 'NOT_CONNECTED'
                results.append(panel_result(row, ', '.join(match[0] for match in matches), status))
                continue
            port, client, snapshot = matches[0]
            if not supports_batch(snapshot):
                results.append(panel_result(row, port, 'UNSUPPORTED_FIRMWARE'))
                continue
            try:
                result = (write_panel(db, row, port, client, snapshot, password) if writing else
                          verify_panel(db, row, port, snapshot))
            except factory.FirmwareError as error:
                result = panel_result(row, port, error.code, live_profile=error.reply.get('live_profile'))
            except (RuntimeError, sqlite3.Error) as error:
                result = panel_result(row, port, 'STATION_ERROR', detail=str(error))
            results.append(result)
    return {'result': 'OK', 'rows': results, 'port_errors': port_errors}
