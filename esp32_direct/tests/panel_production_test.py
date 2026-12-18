import contextlib
import csv
import json
import sqlite3
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import factory_gui_backend as backend
import panel_production as production


SN_A = 'H1ZZX00139000000'
SN_B = 'H1ZZX00139000001'
MAC_A = '02:03:04:05:06:07'
MAC_B = '02:03:04:05:06:08'
IMAGE = SimpleNamespace(version='0.6.2', digest='f' * 64, elf_hash='a' * 64, runtime_v3=True,
                        app=b'panel_server_config_v1\0panel_usb_config_v1\0display_timeout\0')
PASSWORD = b'test-only-password'


class FactoryStation:
    def __init__(self):
        self.mac = MAC_A
        self.boot = 1
        self.calls = []
        self.saved = {}
        self.lost_ack = False
        self.wrong_rom_mac = False
        self.corrupted_readbacks = 0

    def ports(self):
        return [('COM111', ('same connector',))] if self.mac else []

    def inspect(self, port):
        self.calls.append(('inspect', self.mac))
        snapshot = dict(mac=self.mac, model=production.PANEL, firmware=IMAGE.version,
                        elf_sha256=IMAGE.elf_hash, panel_batch_v2=True, boot_session=self.boot,
                        factory_api=3, identity_schema=2, provisioning_identity_v2=True,
                        identity_pending_reboot=False,panel_runtime_config_v3=True,
                        panel_server_config_v1=True, panel_usb_config_v1=True)
        saved = self.saved.get(self.mac)
        if saved:
            sn, profile, settings = saved
            identity = {key: settings[key] for key in production.FACTORY_TEXT if key in settings}
            identity.update(sn=sn,generation=1)
            brightness = settings['led_brightness']
            if self.corrupted_readbacks:
                self.corrupted_readbacks -= 1
                brightness += 1
            inverter = {field: settings[field] for field in ('address', 'baud', 'parity', 'wiring') if field in settings}
            inverter.update(configured_profile=profile, live_profile=0)
            snapshot.update(saved_sn=sn, runtime_sn=sn, runtime_generation=1, identity=identity, inverter=inverter,
                            led_brightness=brightness, display_brightness=settings.get('display_brightness', 70),
                            display_timeout=settings.get('display_timeout', 2),
                            hardware_code=settings.get('hw_controller'),
                            server_settings={k:settings[k] for k in production.SERVER_FIELDS if k in settings})
        return snapshot

    def rom_identity(self, port):
        self.calls.append(('rom', self.mac))
        return dict(mac=MAC_B if self.wrong_rom_mac else self.mac, flash_bytes=0x400000)

    def flash(self, port, mac, firmware, backup_dir, flash_baud, first_install, *, progress=None):
        assert mac == self.mac
        self.calls.append(('flash', mac))
        if progress:
            progress(production.flasher.flash_progress('backup',0x200000,0x400000))
        self.boot += 1
        return str(backup_dir / mac.replace(':', ''))

    def configure(self, port, mac, row, settings, password, *, legacy=False, usb_no_password=False):
        assert mac == self.mac and password == (b'' if usb_no_password else PASSWORD) and settings['restart'] is True
        assert not legacy and 'production_time' not in settings and 'work_order' not in settings
        assert 'hw_comm' not in settings and 'device_model' not in settings
        self.calls.append(('write', mac))
        profile = production.PROFILES[row['model']]
        self.saved[mac] = row['sn'], profile, settings.copy()
        previous_boot = self.boot
        self.boot += 1
        if self.lost_ack:
            raise TimeoutError('USB reset before receiving ACK')
        return dict(mac=mac, saved_sn=row['sn'], configured_profile=profile, boot_session=previous_boot)


class PanelProductionTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.station = FactoryStation()
        self.job = {
            'operation': production.OPERATION, 'firmware': {'release': 'test-fixture'},
            'firmware_sha256': IMAGE.digest, 'flash_baud': 921600,
            'rows': [{'sn': SN_A, 'model': '3KU'}],
            'defaults': {'hardware_number_start': 'MB-0042', 'hw_system': '1.1',
                         'display_brightness': 70, 'uart_wiring': 1, 'work_order': 'WO-1',
                         'remarks': '=unsafe spreadsheet formula', 'inverter_version': 'DSP-01',
                         'mqtt_host':'broker.example.com','mqtt_port':8883},
            **{key: str(self.root / name) for key, name in (('ledger', 'archive.csv'), ('registry', 'factory.db'),
               ('backup_dir', 'backups'), ('progress', 'progress.json'), ('stop_file', 'pause'))},
        }
        image = patch.object(production, 'prepare_firmware', return_value=IMAGE)
        image.start()
        self.addCleanup(image.stop)

    def run_job(self):
        return production.run_production(self.job, PASSWORD, self.station)

    def read_csv(self):
        with Path(self.job['ledger']).open(encoding='utf-8-sig', newline='') as stream:
            return list(csv.DictReader(stream))

    def test_dispatch_uses_production_without_explicit_port(self):
        with patch.object(backend, 'run_production', return_value={'result': 'OK'}) as worker:
            self.assertEqual(backend.execute(self.job, PASSWORD)['result'], 'OK')
            worker.assert_called_once_with(self.job, PASSWORD)

    def test_new_job_uses_sqlite_without_requiring_csv(self):
        from factory_station import Station
        archive = Path(self.job.pop('ledger'))
        self.assertEqual(self.run_job()['state'],'complete')
        self.assertFalse(archive.exists())
        details = Station(Path(self.job['registry'])).device(SN_A)['details']
        self.assertEqual((details['hardware_number'],details['work_order'],details['mqtt_port']),('MB-0042','WO-1',8883))

    def test_usb_job_archives_communication_board_without_number_or_bms(self):
        from factory_station import Station
        self.job.pop('ledger')
        self.job['usb_no_password'] = True
        self.job['defaults'].update(hw_comm='COM V2.2', hw_bms='ignore legacy field', device_model='PWR2KH12H1',
                                    display_timeout=0, board_model='控制板', board_version='V2.1')
        outcome = production.run_production(self.job, b'', self.station)
        self.assertEqual(outcome['state'], 'complete')
        archive = Station(Path(self.job['registry']))
        details = archive.device(SN_A)['details']
        self.assertNotIn('hardware_number', details)
        self.assertNotIn('hw_bms', details)
        self.assertEqual(details['hw_comm'], 'COM V2.2')
        self.assertEqual(details['device_model'], 'PWR2KH12H1')
        self.assertEqual(details['display_timeout'], 0)
        self.assertEqual((details['board_model'],details['board_version']), ('控制板','V2.1'))
        out = self.root / 'new-archive.csv'
        self.assertEqual(archive.export_csv(out), 1)
        with out.open(encoding='utf-8-sig', newline='') as stream:
            exported = next(csv.DictReader(stream))
        self.assertEqual((exported['hardware_number'], exported['hw_bms'], exported['hw_comm']), ('', '', 'COM V2.2'))
        restored = Station(self.root / 'other.sqlite3')
        self.assertFalse(restored.import_data(out)['conflicts'])
        self.assertEqual(restored.device(SN_A)['details']['hw_comm'], 'COM V2.2')
        self.assertEqual(restored.device(SN_A)['device_model'], 'PWR2KH12H1')
        self.assertEqual(restored.device(SN_A)['details']['board_version'], 'V2.1')
        self.assertEqual(production.run_production(self.job, b'', self.station)['state'], 'complete')
        self.assertEqual([call[0] for call in self.station.calls].count('flash'), 1)

    def test_swap_same_com_auto_increment_and_archive(self):
        self.job['rows'].append(dict(sn=SN_B, model='6KU'))
        self.station.lost_ack = True

        def exchange(_):
            self.assertEqual(self.station.mac, MAC_A)
            self.station.mac = MAC_B

        with patch.object(production.time, 'sleep', side_effect=exchange):
            result = self.run_job()
        self.assertEqual((result['state'], result['completed']), ('complete', 2), result)
        self.assertEqual([call for call in self.station.calls if call[0] in ('flash', 'write')],
                         [('flash', MAC_A), ('write', MAC_A), ('flash', MAC_B), ('write', MAC_B)])
        rows = self.read_csv()
        self.assertEqual([row['hardware_number'] for row in rows], ['MB-0042', 'MB-0043'])
        self.assertEqual([row['model'] for row in rows], ['3KU', '6KU'])
        for row in rows:
            self.assertEqual((row['status'], row['actual_firmware'], row['led_brightness'], row['display_brightness']),
                             ('VERIFIED', IMAGE.version, '50', '70'))
            self.assertEqual(row['remarks'], "'=unsafe spreadsheet formula")
            self.assertEqual(row['flash_baud'], '921600')
            self.assertEqual((row['mqtt_host'],row['mqtt_port']),('broker.example.com','8883'))
            self.assertTrue(row['verified_at'].endswith('Z'))
        self.assertNotIn(PASSWORD, Path(self.job['ledger']).read_bytes())
        self.assertNotIn(PASSWORD, Path(self.job['registry']).read_bytes())

    def test_mac_swap_between_app_and_rom_prevents_reservation_and_flash(self):
        self.station.wrong_rom_mac = True
        result = self.run_job()
        self.assertEqual(result['state'], 'failed')
        self.assertIn('MAC', result['message'])
        self.assertEqual(self.read_csv(), [])
        self.assertEqual(self.station.calls, [('inspect', MAC_A), ('rom', MAC_A)])

    def test_failed_readback_keeps_same_board_and_does_not_repeat_successful_write(self):
        self.station.corrupted_readbacks = 1
        result = self.run_job()
        self.assertEqual(result['state'], 'failed')
        first = self.read_csv()[0]
        self.assertEqual((first['mac'], first['status'], first['phase']), (MAC_A, 'FAILED', 'WRITE_PENDING'))
        self.station.mac = MAC_B

        def return_original(_):
            self.assertEqual(self.station.mac, MAC_B)
            self.station.mac = MAC_A

        with patch.object(production.time, 'sleep', side_effect=return_original):
            result = self.run_job()
        self.assertEqual(result['state'], 'complete', result)
        row = self.read_csv()[0]
        self.assertEqual((row['status'], row['attempts'], row['production_time']),
                         ('VERIFIED', '2', first['production_time']))
        calls = [call for call in self.station.calls if call[0] in ('flash', 'write')]
        self.assertEqual(calls, [('flash', MAC_A), ('write', MAC_A)])
        with contextlib.closing(sqlite3.connect(self.job['registry'])) as db:
            self.assertEqual(db.execute('SELECT sn,mac,status FROM devices').fetchall(), [(SN_A, MAC_A, 'readback_verified')])
        self.assertEqual(self.run_job()['state'], 'complete')
        self.assertEqual([call for call in self.station.calls if call[0] in ('flash', 'write')], calls)

    def test_wrong_firmware_digest_fails_before_accessing_ports(self):
        self.job['firmware_sha256'] = 'b' * 64
        with self.assertRaisesRegex(ValueError, '固件.*变化'):
            self.run_job()
        self.assertEqual(self.station.calls, [])

    def test_existing_archive_prevents_reusing_number_in_new_registry(self):
        self.assertEqual(self.run_job()['state'], 'complete')
        self.station.calls.clear()
        self.job['registry'] = str(self.root / 'another-station.db')
        self.job['rows'] = [dict(sn=SN_B, model='3KU')]
        with self.assertRaisesRegex(ValueError, '硬件编号'):
            self.run_job()
        self.assertEqual(self.station.calls, [])
        self.assertEqual(self.read_csv()[0]['sn'], SN_A)

    def test_already_provisioned_board_needs_its_original_ledger_even_with_same_sn(self):
        self.station.saved[MAC_A] = SN_A, 7, dict(hardware_number='MB-0042',
            production_time='2026-12-04T00:00:00Z', led_brightness=50)
        result = self.run_job()
        self.assertEqual(result['state'], 'failed')
        self.assertIn('已经写入 SN', result['message'])
        self.assertEqual(self.station.calls, [('inspect', MAC_A)])

    def test_native_usb_configure_packet_includes_mac_profile_sn_and_zero_led(self):
        row = {'sn': SN_A, 'model': '3KU'}
        settings = {'led_brightness': 0, 'display_brightness': 10, 'restart': True}
        with patch.object(production.factory, 'Client') as client_type:
            production.Hardware().configure('COM111', MAC_A, row, settings, PASSWORD)
        client = client_type.return_value
        command, payload = client.request.call_args.args
        self.assertEqual(command, 23)
        self.assertEqual(payload[:6], bytes.fromhex('020304050607'))
        self.assertEqual(payload[6:23], bytes([7]) + SN_A.encode('ascii'))
        self.assertEqual(payload[23], len(PASSWORD))
        self.assertEqual(payload[24:24 + len(PASSWORD)], PASSWORD)
        self.assertEqual(json.loads(payload[24 + len(PASSWORD):]), settings)
        client.close.assert_called_once()

    def test_passwordless_usb_has_json_directly_after_same_mac_profile_sn_header(self):
        row = {'sn': SN_A, 'model': '3KU'}
        settings = {'led_brightness': 0, 'restart': True}
        with patch.object(production.factory, 'Client') as client_type:
            production.Hardware().configure('COM111', MAC_A, row, settings, b'', usb_no_password=True)
        client = client_type.return_value
        command, payload = client.request.call_args.args
        self.assertEqual(command, 24)
        self.assertEqual(payload[:23], bytes.fromhex('020304050607') + bytes([7]) + SN_A.encode('ascii'))
        self.assertEqual(json.loads(payload[23:]), settings)
        client.close.assert_called_once()

    def test_stop_file_prevents_new_board_and_reports_resumable_state(self):
        Path(self.job['stop_file']).touch()
        result = self.run_job()
        self.assertEqual((result['result'], result['state'], result['completed']), ('OK', 'stopped', 0))
        self.assertEqual(self.station.calls, [])
        self.assertEqual(json.loads(Path(self.job['progress']).read_text(encoding='utf-8'))['state'], 'stopped')

    def test_check_firmware_identity_checks_version_and_elf_fingerprint(self):
        snapshot = self.station.inspect('COM111')
        production.snapshot_requirements(snapshot, MAC_A, IMAGE)
        with self.assertRaisesRegex(RuntimeError, 'ELF'):
            production.snapshot_requirements({**snapshot, 'elf_sha256': 'b' * 64}, MAC_A, IMAGE)
        with self.assertRaisesRegex(ValueError, 'MAC'):
            production.snapshot_requirements(snapshot, MAC_B, IMAGE)


if __name__ == '__main__':
    unittest.main()
