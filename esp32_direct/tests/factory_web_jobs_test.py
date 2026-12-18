import json
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import factory_web_jobs as web
from factory_station import Station


SN = 'H1ZZX00139000000'
MAC = '02:03:04:05:06:07'
OTHER_MAC = '02:03:04:05:06:08'
USB_IMAGE = SimpleNamespace(version='0.6.2', digest='a'*64, runtime_v3=True,
                            app=b'panel_usb_config_v1\0')


class JobsTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.station = Station(self.root / 'factory_sn.sqlite3')
        self.executed = []

    def operator(self, operation, **fields):
        return {'operation': operation, 'port': 'COM8', 'expected_mac': MAC, 'expected_sn': SN, **fields}

    def use_worker(self, execute):
        jobs = web.Jobs(self.root, self.station, execute)
        self.addCleanup(jobs.wait, 1)
        self.addCleanup(jobs.stop)
        return jobs

    def test_serial_preview_same_parser_for_text_and_structured(self):
        text = f'\ufeff序列号,型号,MAC地址\n{SN.lower()},3KU,{MAC.lower()}\n'
        self.assertEqual(web.serial_rows({'source': 'text', 'text': text}),
                         [{'sn': SN, 'mac': MAC, 'model': '3KU'}])
        fields = {'manufacturer_type': 'H', 'site': 1, 'country': 'ZZ', 'grade': 'X', 'year': 2026,
                  'month': 9, 'customer_start': 1, 'sequence_start': 0}
        rows = web.serial_rows({'sn': {'source': 'fields', 'fields': fields, 'count': '2'}, 'settings': {'model': '3KU'}})
        self.assertEqual(len(rows), 2)
        self.assertTrue(all(row['model'] == '3KU' for row in rows))
        with self.assertRaisesRegex(ValueError, '超出范围'):
            web.serial_rows({'source': 'existing', 'first_sn': SN, 'count': True})

    def test_production_serializes_hardware_and_stops_without_password(self):
        triggered, released = threading.Event(), threading.Event()

        def execute(job, password):
            self.executed.append(job)
            self.assertEqual(password, b'')
            self.assertIs(job['usb_no_password'], True)
            web.backend.factory.save(job['progress'], {'state': 'flashing', 'mac': MAC})
            triggered.set()
            self.assertTrue(released.wait(2))
            self.assertTrue(Path(job['stop_file']).exists())
            return {'result': 'OK', 'state': 'stopped', 'rows': []}

        jobs = self.use_worker(execute)
        incoming = {'sn': {'source': 'text', 'text': SN},
                    'settings': {'model': '3KU', 'led_percent': '50', 'mqtt_host': 'mqtt.example.com', 'hw_comm':'V2.2'}}
        with patch.object(web.production, 'prepare_firmware', return_value=USB_IMAGE):
            self.assertEqual(jobs.start_production(incoming, {'release': 'uploaded'})['operation'], 'panel-production')
        try:
            self.assertTrue(triggered.wait(2))
            self.assertTrue(jobs.busy)
            self.assertEqual(jobs.status()['progress']['mac'], MAC)
            with self.assertRaisesRegex(RuntimeError, '正在进行'):
                jobs.start_operation(self.operator('inspect'))
            self.assertTrue(jobs.stop()['stopping'])
        finally:
            released.set()
        finish = jobs.wait(2)
        self.assertFalse(finish['running'])
        self.assertEqual(finish['result']['state'], 'stopped')
        self.assertEqual(len(self.executed), 1)
        self.assertNotIn('password', self.executed[0])
        self.assertEqual(self.executed[0]['defaults']['hw_comm'], 'V2.2')

    def test_new_production_rejects_legacy_firmware_before_starting_worker(self):
        jobs = self.use_worker(lambda job, password: self.fail('unexpected hardware access'))
        incoming = {'sn': {'source': 'text', 'text': SN}, 'settings': {'model': '3KU'}}
        image = SimpleNamespace(version='0.6.1', digest='a'*64, runtime_v3=True, app=b'')
        with patch.object(web.production, 'prepare_firmware', return_value=image):
            with self.assertRaisesRegex(ValueError, '免密码配置'):
                jobs.start_production(incoming, {'release': 'uploaded'})
        self.assertFalse(jobs.busy)

    def test_resume_after_restart_uses_original_order_and_new_stop_marker(self):
        incoming = {'sn': {'source': 'text', 'text': SN}, 'settings': {'model': '3KU'},
                    'flash_baud': 460800}

        def pause(job, password):
            self.executed.append(job)
            Path(job['stop_file']).touch()
            return {'result': 'OK', 'state': 'stopped', 'rows': []}

        original = self.use_worker(pause)
        with patch.object(web.production, 'prepare_firmware', return_value=USB_IMAGE):
            original.start_production(incoming, {'release': 'original'})
        self.assertTrue(original.wait(2)['can_resume'])

        def complete(job, password):
            self.executed.append(job)
            self.assertFalse(Path(job['stop_file']).exists())
            return {'result': 'OK', 'state': 'complete', 'rows': [{'sn': SN}]}

        restarted = self.use_worker(complete)
        initial = restarted.status()
        self.assertFalse(initial['running'])
        self.assertTrue(initial['can_resume'])
        self.assertEqual(initial['pending_production']['first'], SN)
        with patch.object(web.production, 'prepare_firmware', return_value=USB_IMAGE):
            with self.assertRaisesRegex(RuntimeError, '续跑'):
                restarted.start_production(incoming, {'release': 'different'})
        restarted.resume_production()
        self.assertFalse(restarted.wait(2)['can_resume'])
        self.assertIsNone(self.use_worker(complete).status())
        first, second = self.executed
        self.assertNotEqual(first['stop_file'], second['stop_file'])
        for key in ('rows', 'defaults', 'firmware', 'firmware_sha256', 'flash_baud'):
            self.assertEqual(first[key], second[key])

    def test_single_production_requires_one_serial_and_binds_selected_port_and_mac(self):
        def execute(job, password):
            self.executed.append(job)
            return {'result': 'OK', 'state': 'complete', 'rows': []}

        jobs = self.use_worker(execute)
        incoming = {'sn': {'source': 'text', 'text': SN}, 'mode': 'single',
                    'settings': {'model': '3KU'}, 'expected_mac': MAC}
        with patch.object(web.production, 'prepare_firmware', return_value=USB_IMAGE):
            with self.assertRaisesRegex(ValueError, '实际 USB 串口'):
                jobs.start_production(incoming, {'release': 'uploaded'})
            with self.assertRaisesRegex(ValueError, '一个 SN'):
                jobs.start_production({**incoming, 'port': 'COM8',
                                       'sn': {'source': 'text', 'text': f'{SN}\nH1ZZX00139000001'}},
                                      {'release': 'uploaded'})
            started = jobs.start_production({**incoming, 'port': 'COM8'}, {'release': 'uploaded'})
        self.assertEqual(started['production_mode'], 'single')
        self.assertFalse(jobs.wait(2)['can_resume'])
        self.assertEqual(self.executed[0]['port'], 'COM8')
        self.assertEqual(self.executed[0]['rows'][0]['mac'], MAC)

    def test_maintenance_writes_and_records_only_verified_matching_board(self):
        def execute(job, password):
            self.executed.append(job)
            self.assertEqual(job['expected_mac'], MAC)
            self.assertEqual(job['expected_sn'], SN)
            self.assertEqual(password, b'')
            self.assertIs(job['usb_no_password'], True)
            self.assertEqual(job['settings'], {'led_brightness': 0, 'mqtt_port': 8883,
                                               'ota_origin': 'https://ota.example.com'})
            selected = OTHER_MAC if len(self.executed) == 1 else MAC
            before = {'mac': MAC, 'sn': SN, 'led_brightness': 50}
            after = {'mac': selected, 'sn': SN, 'led_brightness': 0}
            return {'result': 'OK', 'mac': selected, 'sn': SN, 'runtime_sn': SN,
                    'before': before, 'after': after, 'changed': True}

        jobs = self.use_worker(execute)
        request = self.operator('panel-settings', settings={'led_brightness': '0', 'mqtt_port': '8883',
                                          'ota_origin': 'https://ota.example.com/'})
        jobs.start_operation(request)
        self.assertIn('MAC', jobs.wait(2)['error'])
        self.assertEqual(self.station.search(), [])
        jobs.start_operation(request)
        self.assertEqual(jobs.wait(2)['error'], '')
        timeline = self.station.device(SN)['timeline']
        self.assertEqual([(event['kind'], event['details']['after']['led_brightness']) for event in timeline],
                         [('runtime_change', 0)])

    def test_sn_correction_commits_only_after_new_identity_readback(self):
        new_sn = 'H1DEA0012A00089M'
        self.station.attach(SN, MAC, 'CS-MB-PANEL')
        job = self.operator('panel-sn-correction', target_sn=new_sn)

        def execute(received, password):
            self.assertEqual(received['expected_sn'], SN)
            self.assertEqual(received['target_sn'], new_sn)
            self.assertEqual(password, b'')
            return {'result':'OK','operation':'panel-sn-correction','mac':MAC,'previous_sn':SN,
                    'sn':new_sn,'runtime_sn':new_sn,'verified_sn':new_sn,'verified_mac':MAC}

        jobs = self.use_worker(execute)
        jobs.start_operation(job)
        self.assertEqual(jobs.wait(2)['error'], '')
        self.assertEqual(self.station.device(new_sn)['mac'], MAC)
        with self.assertRaisesRegex(ValueError, '停用'):
            self.station.attach(SN, '02:00:00:00:00:99')

    def test_test_binds_probe_mac_and_uses_server_baseline_and_limits(self):
        def execute(job, password):
            self.executed.append(job)
            common = {'result': 'OK', 'mac': MAC, 'sn': SN, 'runtime_sn': SN, 'saved_sn': SN,
                      'identity_pending_reboot': False, 'firmware': '0.6.2'}
            if job['operation'] == 'diagnostic-start':
                return {**common, 'inverter': {'polls': 9, 'read_errors': 2}}
            self.assertEqual(job['test_baseline'], {'polls': 9, 'read_errors': 2})
            self.assertEqual(json.loads(Path(job['limits']).read_text(encoding='utf-8')),
                             {'battery_v': {'absolute': 0.5}})
            self.assertEqual(json.loads(Path(job['references']).read_text(encoding='utf-8')),
                             {'battery_v': 48})
            return {**common, 'overall': 'FAIL', 'checks': {'display': {'status': 'FAIL'}}}

        jobs = self.use_worker(execute)
        with self.assertRaisesRegex(ValueError, '启动诊断'):
            jobs.start_operation(self.operator('test'))
        jobs.start_operation(self.operator('diagnostic-start'))
        self.assertEqual(jobs.wait(2)['diagnostic']['mac'], MAC)
        with self.assertRaisesRegex(ValueError, '切换回'):
            jobs.start_operation(self.operator('test', expected_mac=OTHER_MAC))
        jobs.start_operation(self.operator('test', test_purpose='出厂测试', evidence={'display': 'FAIL'},
                            test_baseline={'polls': 0}, limits={'battery_v': {'absolute': 0.5}},
                            references={'battery_v': 48}))
        result = jobs.wait(2)
        self.assertIsNone(result['diagnostic'])
        self.assertEqual(result['error'], '')
        self.assertIn('station_test_id', result['result'])
        self.assertEqual(self.station.device(SN)['timeline'][0]['details']['report']['overall'], 'FAIL')

    def test_rom_rejects_arbitrary_device_paths_before_worker(self):
        jobs = self.use_worker(lambda job, password: self.fail('unexpected hardware access'))
        with self.assertRaisesRegex(ValueError, '实际 USB 串口'):
            jobs.start_operation({'operation': 'identify-rom', 'port': self.root.as_posix()})
        self.assertFalse(jobs.busy)

    def test_unsaved_runtime_sn_can_run_single_diagnostics_without_creating_archive(self):
        def execute(job, password):
            return {'result': 'OK', 'mac': MAC, 'runtime_sn': SN, 'sn': SN, 'overall': 'PASS'}

        jobs = self.use_worker(execute)
        jobs.start_operation(self.operator('diagnostic-start'))
        self.assertEqual(jobs.wait(2)['diagnostic']['sn'], '')
        with self.assertRaisesRegex(ValueError, '出厂写入'):
            jobs.start_operation(self.operator('test', test_purpose='出厂测试'))
        jobs.start_operation(self.operator('test'))
        self.assertEqual(jobs.wait(2)['error'], '')
        self.assertEqual(self.station.search(), [])


if __name__ == '__main__':
    unittest.main()
