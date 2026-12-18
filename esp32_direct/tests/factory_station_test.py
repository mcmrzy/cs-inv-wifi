import csv
import contextlib
import json
import sqlite3
import tempfile
import unittest
from pathlib import Path

from factory_station import Station


SN = 'H1DEA0012A00088A'
MAC = '02:00:00:00:00:01'


class FactoryStationTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.station = Station(self.root / 'station.sqlite3')
        self.station.attach(SN, MAC, 'CS-MB-PANEL')

    def test_production_form_preferences_survive_reopen_and_backup(self):
        self.assertEqual(self.station.production_preferences(),{})
        values={'model':'3KU','led_percent':'42','sn.country':'DE - 德国'}
        self.station.save_production_preferences(values)
        self.assertEqual(Station(self.station.path).production_preferences(),values)
        backup=self.root/'saved.sqlite3'
        self.station.backup(backup)
        second=Station(self.root/'second.sqlite3')
        self.assertFalse(second.import_data(backup)['conflicts'])
        self.assertEqual(second.production_preferences(),values)
        second.save_production_preferences({'led_percent':'60'})
        self.assertFalse(second.import_data(backup)['conflicts'])
        self.assertEqual(second.production_preferences(),{'led_percent':'60'})

    def test_failed_test_repair_and_retest_are_separate(self):
        failure = self.station.record_test(SN, MAC, {'overall':'FAIL'}, '出厂测试')
        fault = self.station.add_fault(SN, '串口超时', test_id=failure)
        self.station.update_fault(fault, 'IN_REPAIR', '换线')
        self.station.update_fault(fault, 'RETEST', '待复测')
        with self.assertRaises(ValueError):
            self.station.update_fault(fault, 'CLOSED', '缺少测量')
        self.station.record_test(SN, MAC, {'overall':'PENDING'}, '返修复测', fault_id=fault)
        self.assertEqual('RETEST', self.station.faults(SN)[0]['status'])
        self.station.record_test(SN, MAC, {'overall':'PASS'}, '返修复测', fault_id=fault)
        self.assertEqual('CLOSED', self.station.faults(SN)[0]['status'])
        self.assertEqual(3, sum(event['kind']=='test' for event in self.station.device(SN)['timeline']))

    def test_backup_round_trip_and_conflict_do_not_overwrite(self):
        self.station.update_archive(SN, {'remarks':'首件合格'})
        self.station.save_template('3KU',{'model':'3KU','address':'1'})
        backup = self.root / 'copy.sqlite3'
        self.station.backup(backup)
        other = Station(self.root / 'other.sqlite3')
        self.assertEqual(1, other.import_data(backup, preview=True)['added'])
        self.assertFalse(other.search())
        self.assertFalse(other.import_data(backup)['conflicts'])
        self.assertEqual('首件合格', other.device(SN)['details']['remarks'])
        self.assertEqual('3KU', other.templates()['3KU']['model'])
        other.update_archive(SN, {'remarks':'返厂检测'})
        self.assertTrue(other.import_data(backup)['conflicts'])
        self.assertEqual('返厂检测', other.device(SN)['details']['remarks'])
        with self.assertRaises(ValueError):
            self.station.export_csv(self.station.path)

    def test_legacy_csv_preview_checks_duplicate_bindings(self):
        file = self.root / 'legacy.csv'
        with file.open('w', encoding='utf-8-sig', newline='') as stream:
            writer = csv.writer(stream)
            writer.writerow(['sn','mac','hardware_number','model','remarks'])
            writer.writerow(['H1DEA0012A00089A',MAC,'MB-0002','3KU','既有'])
        self.assertTrue(self.station.import_data(file, preview=True)['conflicts'])
        self.assertEqual(1, len(self.station.search()))
        with contextlib.closing(sqlite3.connect(self.station.path)) as db:
            self.assertEqual(1,db.execute('SELECT count(*) FROM devices').fetchone()[0])

    def test_application_model_and_remarks_are_searchable_and_portable(self):
        self.assertEqual('', self.station.device(SN).get('device_model', ''))
        changes = {'device_model': 'PWR2KH12H1', 'inverter_model': '辰烁 3KU', 'remarks': '用于室外试点'}
        self.station.update_archive(SN, changes)
        for value in changes.values():
            self.assertEqual(SN, self.station.search(value)[0]['sn'])
        archive = self.root / 'station.csv'
        self.assertEqual(1, self.station.export_csv(archive))
        other = Station(self.root / 'imported.sqlite3')
        self.assertFalse(other.import_data(archive)['conflicts'])
        detail = other.device(SN)['details']
        self.assertEqual(changes, {key: detail[key] for key in changes})
        self.assertEqual('PWR2KH12H1', other.search('PWR2KH12H1')[0]['device_model'])
        with self.assertRaisesRegex(ValueError, '设备型号'):
            other.update_archive(SN, {'device_model': 'AUTO'})

    def test_trash_filters_list_and_csv_but_preserves_binding_and_history(self):
        self.station.record_test(SN, MAC, {'overall':'PASS'}, '出厂测试')
        wrong_mac = '02:00:00:00:00:09'
        with self.assertRaises(ValueError):
            self.station.set_archive_visibility(SN, wrong_mac, trashed=True)
        self.station.set_archive_visibility(SN, MAC, trashed=True, operator='测试员')
        self.station.attach(SN, MAC)
        self.assertFalse(self.station.search())
        self.assertTrue(self.station.device(SN)['trashed'])
        self.assertEqual(SN, self.station.search(trashed=True)[0]['sn'])
        self.assertEqual(0, self.station.export_csv(self.root/'station.csv'))
        with self.assertRaisesRegex(ValueError, '已绑定'):
            self.station.attach(SN, wrong_mac)
        self.assertIsNone(self.station.set_archive_visibility(SN, MAC, trashed=True))
        backup = self.root / 'trash.sqlite3'
        self.station.backup(backup)
        other = Station(self.root / 'imported.sqlite3')
        self.assertFalse(other.import_data(backup)['conflicts'])
        other.set_archive_visibility(SN, MAC, trashed=False)
        self.assertFalse(other.search(trashed=True))
        self.assertEqual(SN, other.search()[0]['sn'])
        self.assertEqual(['archive_visibility','archive_visibility','test'],
                         [entry['kind'] for entry in other.device(SN)['timeline']])

    def test_verified_rename_relocates_records_and_retires_previous_sn(self):
        new_sn = 'H1DEA0012A00089M'
        self.station.update_archive(SN, {'inverter_model':'3KU', 'remarks':'交付样机'})
        with self.station.connection() as db:
            db.execute("UPDATE devices SET status='readback_verified' WHERE sn=?", (SN,))
            db.execute('INSERT INTO panel_production VALUES(?,?,?,?,?,?)',
                       (SN, MAC, 'MB-0001', 'original plan', 'VERIFIED', json.dumps({'sn':SN,'mac':MAC})))
            db.execute('INSERT INTO panel_batch(mac,sn,model,boot) VALUES(?,?,?,?)', (MAC,SN,'3KU',1))
        self.station.record_test(SN, MAC, {'overall':'PASS'}, '出厂测试')
        fault = self.station.add_fault(SN, '观察电流')
        self.station.preflight_identity_change(SN, MAC, new_sn, MAC)
        self.station.commit_identity_change(SN, MAC, new_sn, MAC, verified_sn=new_sn, verified_mac=MAC)
        self.assertEqual(fault, self.station.faults(new_sn)[0]['id'])
        detail = self.station.device(new_sn)
        self.assertEqual('交付样机', detail['remarks'])
        self.assertEqual('3KU', detail['details']['model'])
        events = {e['kind']: e for e in detail['timeline']}
        self.assertEqual(SN, events['identity_change']['details']['before']['sn'])
        self.assertEqual(new_sn, events['production']['details']['sn'])
        backup = self.root / 'corrected.sqlite3'
        self.station.backup(backup)
        other = Station(self.root/'other.sqlite3')
        self.assertFalse(other.import_data(backup)['conflicts'])
        with self.assertRaisesRegex(ValueError, '停用'):
            other.attach(SN, '02:00:00:00:00:99')

    def test_mac_rebind_requires_actual_readback_and_conflict_free_target(self):
        replacement = '02:00:00:00:00:02'
        occupied = '02:00:00:00:00:03'
        self.station.attach('H1DEA0012A00089M', occupied)
        with self.assertRaisesRegex(ValueError, '已绑定'):
            self.station.preflight_identity_change(SN, MAC, SN, occupied)
        with self.assertRaisesRegex(ValueError, '实际读回'):
            self.station.commit_identity_change(SN, MAC, SN, replacement, verified_sn=SN, verified_mac=MAC)
        self.assertEqual(MAC, self.station.device(SN)['mac'])
        with self.station.connection() as db:
            db.execute("UPDATE devices SET status='readback_verified' WHERE sn=?", (SN,))
        self.station.record_test(SN, MAC, {'overall':'PASS'}, '出厂测试')
        self.station.commit_identity_change(SN, MAC, SN, replacement, verified_sn=SN, verified_mac=replacement)
        self.assertEqual(replacement, self.station.device(SN)['mac'])
        self.assertEqual('待出厂测试', self.station.device(SN)['status'])
        with self.assertRaisesRegex(ValueError, '停用'):
            self.station.attach('H1DEA0012A00090R', MAC)

    def test_identity_change_refuses_to_rewrite_an_unfinished_checkpoint(self):
        new_sn = 'H1DEA0012A00089M'
        with self.station.connection() as db:
            db.execute('INSERT INTO panel_production VALUES(?,?,?,?,?,?)',
                       (SN, MAC, 'MB-0001', 'pending plan', 'WRITE_PENDING', '{}'))
        with self.assertRaisesRegex(ValueError, '未完成'):
            self.station.preflight_identity_change(SN, MAC, new_sn, MAC)
        self.assertEqual(MAC, self.station.device(SN)['mac'])

    def test_production_and_functional_acceptance_are_independent(self):
        self.station.record_test(SN, MAC, {'overall':'PASS'}, '单项诊断')
        self.assertNotEqual('可出厂', self.station.device(SN)['status'])
        with self.station.connection() as db:
            db.execute("UPDATE devices SET status='readback_verified' WHERE sn=?", (SN,))
        self.assertEqual('待出厂测试', self.station.device(SN)['status'])
        self.station.record_test(SN, MAC, {'overall':'PASS'}, '出厂测试')
        self.assertEqual('可出厂', self.station.device(SN)['status'])
        self.station.add_fault(SN,'偶发黑屏')
        self.assertNotEqual('可出厂', self.station.device(SN)['status'])


if __name__ == '__main__':
    unittest.main()
