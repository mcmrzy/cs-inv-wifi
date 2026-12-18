import contextlib
import sqlite3
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import factory_gui_backend as backend


class PanelBatchTests(unittest.TestCase):
    mac = '02:03:04:05:06:07'
    sn = 'H1ZZX00139000000'

    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.csv = self.root / 'panels.csv'
        self.csv.write_text(f'mac,sn,model\n{self.mac},{self.sn},3KU\n', encoding='utf-8-sig')
        self.calls = []
        self.boot = 10
        self.saved = False
        self.active = False
        self.detected = 0
        self.rejection = None
        self.inspected_mac = self.mac
        self.port_macs = {}

    def client(self, port):
        owner = self

        class Client:
            def request(self, command, payload=b'', timeout=8):
                owner.calls.append((port, command, payload))
                if command == 21:
                    if owner.rejection:
                        raise backend.factory.FirmwareError({'result': owner.rejection})
                    owner.saved = True
                    return {'result': 'OK', 'mac': owner.mac, 'saved_sn': owner.sn,
                            'configured_profile': 7, 'boot_session': owner.boot}
                assert command == 1
                return {'model': 'CS-MB-PANEL', 'mac': owner.port_macs.get(port, owner.inspected_mac), 'panel_batch_v1': True,
                        'boot_session': owner.boot, 'saved_sn': owner.sn if owner.saved else '',
                        'runtime_sn': owner.sn if owner.active else 'DEVELOPMENT',
                        'identity_pending_reboot': owner.saved and not owner.active,
                        'inverter': {'configured_profile': 7 if owner.saved else 0,
                                     'live_profile': owner.detected}}

            def close(self):
                pass

        return Client()

    def run_batch(self, operation, password=b'', ports=('COM9',)):
        with patch.object(backend.factory, 'Client', self.client):
            report = backend.execute({'operation': operation, 'ports': ports,
                                      'rows': backend.load_panel_batch(self.csv),
                                      'registry': str(self.root / 'station.db')}, password)
        return report['rows'][0]

    def test_write_binds_mac_and_verify_requires_new_boot(self):
        self.assertEqual(self.run_batch('panel-batch-write', b'test-password')['status'], 'REBOOT_REQUIRED')
        self.assertIn(('COM9', 21, bytes.fromhex('020304050607') + b'\x07' +
                       self.sn.encode() + b'test-password'), self.calls)
        self.active = True
        self.assertEqual(self.run_batch('panel-batch-verify')['status'], 'REBOOT_REQUIRED')
        self.boot += 1
        self.assertEqual(self.run_batch('panel-batch-verify')['status'], 'MODEL_PENDING')
        self.detected = 5
        self.assertEqual(self.run_batch('panel-batch-verify')['status'], 'MODEL_MISMATCH')
        self.detected = 7
        self.assertEqual(self.run_batch('panel-batch-verify')['status'], 'VERIFIED')
        self.assertEqual(self.run_batch('panel-batch-write', b'test-password')['status'], 'VERIFIED')
        self.assertEqual(sum(call[1] == 21 for call in self.calls), 1)

    def test_unmatched_mac_is_never_written(self):
        self.inspected_mac = '02:03:04:05:06:08'
        self.assertEqual(self.run_batch('panel-batch-write', b'test-password')['status'], 'NOT_CONNECTED')
        self.assertEqual([call[1] for call in self.calls], [1])

    def test_auth_rejection_does_not_reserve_sn(self):
        self.rejection = 'AUTH_FAILED'
        self.assertEqual(self.run_batch('panel-batch-write', b'test-password')['status'], 'AUTH_FAILED')
        with contextlib.closing(sqlite3.connect(self.root / 'station.db')) as db:
            self.assertEqual(db.execute('SELECT COUNT(*) FROM devices').fetchone(), (0,))

    def test_profile_failure_after_sn_preserves_reservation_and_allows_retry(self):
        self.rejection = 'PROFILE_BUSY_AFTER_SN'
        self.assertEqual(self.run_batch('panel-batch-write', b'test-password')['status'], 'WRITE_UNCERTAIN')
        with contextlib.closing(sqlite3.connect(self.root / 'station.db')) as db:
            self.assertEqual(db.execute('SELECT sn,mac,status FROM devices').fetchone(),
                             (self.sn, self.mac, 'reserved'))
            self.assertEqual(db.execute('SELECT COUNT(*) FROM panel_batch').fetchone(), (0,))
        self.rejection = None
        self.assertEqual(self.run_batch('panel-batch-write', b'test-password')['status'], 'REBOOT_REQUIRED')

    def test_csv_rejects_duplicate_serial_numbers_before_connection(self):
        with self.csv.open('a', encoding='utf-8') as csv_file:
            csv_file.write(f'02:03:04:05:06:08,{self.sn},6KU\n')
        with self.assertRaisesRegex(ValueError, '重复 SN'):
            backend.load_panel_batch(self.csv)

    def test_mac_is_read_from_panel_and_ledger_supports_reboot_verification(self):
        self.csv.write_text(f'sn,model\n{self.sn},3KU\n', encoding='utf-8-sig')
        result = self.run_batch('panel-batch-write', b'test-password')
        self.assertEqual((result['mac'], result['status']), (self.mac, 'REBOOT_REQUIRED'))
        self.active = True
        self.boot += 1
        self.detected = 7
        self.assertEqual(self.run_batch('panel-batch-verify')['status'], 'VERIFIED')

        import csv
        ledger = self.root / 'ledger.csv'
        self.assertEqual(backend.export_panel_ledger(self.root / 'station.db', ledger), 1)
        with ledger.open(encoding='utf-8-sig', newline='') as stream:
            row = next(csv.DictReader(stream))
        self.assertEqual((row['mac'], row['sn'], row['model'], row['detected_model'], row['status']),
                         (self.mac, self.sn, '3KU', '3KU', 'VERIFIED'))

    def test_multiple_unregistered_panels_are_never_assigned_by_port_order(self):
        self.csv.write_text(f'sn,model\n{self.sn},3KU\n', encoding='utf-8-sig')
        self.port_macs = {'COM9': self.mac, 'COM10': '02:03:04:05:06:08'}
        result = self.run_batch('panel-batch-write', b'test-password', ('COM9', 'COM10'))
        self.assertEqual(result['status'], 'AUTO_MULTIPLE_PANELS')
        self.assertEqual([call[1] for call in self.calls], [1, 1])

    def test_auto_match_stops_if_panel_already_has_a_different_sn(self):
        self.csv.write_text('mac,sn,model\n,H1ZZX00139000001,3KU\n', encoding='utf-8')
        self.saved = True
        result = self.run_batch('panel-batch-write', b'test-password')
        self.assertEqual(result['status'], 'AUTO_EXISTING_SN')
        self.assertEqual([call[1] for call in self.calls], [1])

    def test_export_migrates_older_ledger_without_losing_bindings(self):
        registry = self.root / 'station.db'
        with contextlib.closing(sqlite3.connect(registry)) as db, db:
            db.execute('CREATE TABLE devices(sn TEXT PRIMARY KEY,mac TEXT UNIQUE,status TEXT NOT NULL)')
            db.execute('CREATE TABLE panel_batch(mac TEXT PRIMARY KEY,sn TEXT NOT NULL,model TEXT NOT NULL,boot INTEGER NOT NULL)')
            db.execute('INSERT INTO devices VALUES(?,?,?)', (self.sn, self.mac, 'readback_verified'))
            db.execute('INSERT INTO panel_batch VALUES(?,?,?,?)', (self.mac, self.sn, '3KU', 10))
        ledger = self.root / 'legacy-export.csv'
        self.assertEqual(backend.export_panel_ledger(registry, ledger), 1)
        self.assertIn(f'{self.mac},{self.sn},3KU,,VERIFIED,,', ledger.read_text(encoding='utf-8-sig'))


if __name__ == '__main__':
    unittest.main()
