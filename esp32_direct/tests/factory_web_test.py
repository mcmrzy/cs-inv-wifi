import csv
import base64
import io
import json
import re
import sqlite3
import tempfile
import threading
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
from urllib.error import HTTPError
from urllib.request import Request, urlopen

from factory_web import LocalServer, PREFS_NAME, Workstation
from factory_station import Station
from factory_tool import Parser, frame


class WebStationTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        root = Path(self.temp.name)
        self.station = Workstation(root/'active',root/'no-bundled')
        self.server = LocalServer(self.station)
        thread = threading.Thread(target=self.server.serve_forever,kwargs={'poll_interval':0.05})
        thread.start()
        self.addCleanup(self.close,thread)

    def close(self, thread):
        self.server.shutdown()
        self.server.server_close()
        thread.join()

    def try_request(self, path, data=None, *, token=True, headers=None):
        merged = {'X-Station-Token':self.server.token} if token else {}
        if headers:
            merged.update(headers)
        if isinstance(data,dict):
            data = json.dumps(data).encode('utf-8')
            merged['Content-Type'] = 'application/json'
        return urlopen(Request(self.server.url+path,data=data,headers=merged),timeout=8)

    def request_json(self, *args, **kwargs):
        with self.try_request(*args, **kwargs) as response:
            return json.loads(response.read())

    def test_new_packaged_firmware_preserves_the_original_work_order_path(self):
        legacy = Path(self.temp.name)/'modbus-panel'
        update = legacy.with_name('modbus-panel-current')
        for folder in (legacy,update):
            folder.mkdir()
            (folder/'flash_manifest.json').touch()
        self.station.firmware.packaged = {'bundled-current':update,'bundled':legacy}
        def image(spec, first_install):
            current = Path(spec['release'])==update
            return SimpleNamespace(version='new' if current else 'old', kind='release',
                                   app=b'display_timeout\0' if current else b'old')
        with patch('factory_web.prepare_firmware',side_effect=image):
            result = self.request_json('/api/bootstrap')
        self.assertEqual(result['firmware']['version'],'new')
        self.assertTrue(result['firmware']['display_timeout_supported'])
        self.assertEqual(self.station.firmware.spec('bundled')['release'],str(legacy))
        self.assertEqual(result['firmwares'][1]['version'],'old')

    def test_web_station_completes_production_and_repairs_without_functional_test(self):
        sn, mac = 'H1ZZX00139000000', '02:00:00:00:00:01'
        legacy = Station(self.station.station.path)
        legacy.attach(sn, mac)
        with legacy.connection() as db:
            db.execute("UPDATE devices SET status='readback_verified' WHERE sn=?", (sn,))
        failure = legacy.record_test(sn, mac, {'overall':'FAIL'}, '出厂测试')
        fault = legacy.add_fault(sn, '串口超时', test_id=failure)
        legacy.update_fault(fault, 'RETEST', '待复测')
        detail = self.request_json('/api/device?sn='+sn)
        self.assertEqual(detail['status'], '返修中')
        self.assertTrue(any(event['id']==failure for event in detail['timeline']))
        for operation in ('diagnostic-start','diagnostic-stop','live','test'):
            with self.assertRaises(HTTPError) as failure_response:
                self.request_json('/api/operation',{'operation':operation,'port':'COM30'})
            self.assertEqual(failure_response.exception.code,404)
        self.request_json('/api/faults/update',{'id':fault,'status':'CLOSED','note':'检查线路并确认恢复'})
        self.assertEqual(self.request_json('/api/faults?sn='+sn)['items'][0]['status'],'CLOSED')
        self.assertEqual(self.request_json('/api/archives')['items'][0]['status'],'已烧录复核')
        with self.try_request('/',token=False) as response:
            self.assertNotIn('data-view="test"',response.read().decode())

    def test_page_and_endpoint_require_local_origin_and_session(self):
        with self.try_request('/',token=False) as response:
            html = response.read().decode()
            self.assertEqual(re.search(r'name="station-token" content="([^"]+)"',html)[1],self.server.token)
        for args in ({'token':False},{'headers':{'Origin':'https://foreign.example'}},{'headers':{'Host':'foreign.example'}}):
            with self.assertRaises(HTTPError) as failure:
                self.request_json('/api/bootstrap',**args)
            self.assertEqual(failure.exception.code,403)
        self.assertEqual(self.request_json('/api/status'),{'job':None})

    def test_container_mode_supports_public_host_and_basic_auth(self):
        other = LocalServer(self.station,port=0,public_url='https://factory.example.test',
                            auth_user='operator',auth_password='test-only')
        thread = threading.Thread(target=other.serve_forever,kwargs={'poll_interval':0.05})
        thread.start()
        try:
            self.assertEqual(other.authority,'factory.example.test')
            self.assertEqual(other.url,'https://factory.example.test')
        finally:
            other.shutdown()
            other.server_close()
            thread.join()

    def test_basic_auth_rejects_missing_credentials_and_accepts_valid_pair(self):
        user,password = 'operator','test-only'
        self.server.auth_header = 'Basic '+base64.b64encode(f'{user}:{password}'.encode()).decode()
        with self.assertRaises(HTTPError) as failure:
            self.request_json('/api/status')
        self.assertEqual(failure.exception.code,401)
        self.assertEqual(self.request_json('/api/status',headers={'Authorization':self.server.auth_header}),
                         {'job':None})

    def test_engineering_catalog_keeps_private_data_and_files_out_of_production(self):
        self.server.local_catalog = False
        self.server.catalog_password = b'engineering-password'
        self.server.catalog_token = b'integration-token'
        password = {'X-Catalog-Password':'engineering-password'}
        bridge = {'X-Factory-Catalog-Token':'integration-token'}
        with self.assertRaises(HTTPError) as rejected:
            self.request_json('/api/catalog/private')
        self.assertEqual(rejected.exception.code,403)
        board = self.request_json('/api/catalog/boards',{'model':'CS-MB','notes':'internal notes'},headers=password)['id']
        version = self.request_json('/api/catalog/versions',{'board_id':board,'version':'V2.1'},headers=password)['id']
        previous = self.request_json('/api/catalog/versions',{'board_id':board,'version':'V2.0'},headers=password)['id']
        product = self.request_json('/api/catalog/products',{'code':'INV-CATALOG','kind':'inverter','name':'样机',
                                    'boards':[{'version_id':version,'quantity':2}]},headers=password)['id']
        self.request_json('/api/catalog/orders',{'version_id':version,'part':'C0603','supplier':'供应方',
                          'reference':'PO-001','quantity':100},headers=password)
        route = f'/api/catalog/file?scope=board&owner={version}&kind=bom&name=bom.csv'
        key = self.request_json(route,b'part,quantity\nC0603,20',headers=password)['id']
        self.assertEqual(self.request_json(route,b'part,quantity\nC0603,20',headers=password)['id'],key)
        with self.assertRaises(HTTPError) as rejected:
            self.try_request('/api/catalog/file?id='+key)
        self.assertEqual(rejected.exception.code,403)
        with self.try_request('/api/catalog/bridge-file?id='+key,token=False,headers=bridge) as response:
            self.assertEqual(response.read(),b'part,quantity\nC0603,20')
        private = self.request_json('/api/catalog/bridge',token=False,headers=bridge)
        self.assertEqual(private['orders'][0]['reference'],'PO-001')
        self.assertEqual(private['files'][0]['id'],key)
        public = self.request_json('/api/catalog/choices')
        self.assertNotIn('files',public)
        self.assertNotIn('orders',public)
        self.assertNotIn('notes',public['boards'][0])
        self.assertEqual(public['parts'],[{'product_id':product,'version_id':version}])
        self.assertEqual(private['parts'][0]['quantity'],2)
        self.assertEqual(self.station.catalog.production_labels(version,'INV-CATALOG'),
                         {'board_model':'CS-MB','board_version':'V2.1'})
        with self.assertRaisesRegex(ValueError,'板卡组合'):
            self.station.catalog.production_labels(previous,'INV-CATALOG')

    def test_engineering_sync_retries_and_does_not_acknowledge_unsent_edits(self):
        catalog = self.station.catalog
        board = catalog.save_board({'model':'CS-MB'})['id']
        version = catalog.save_version({'board_id':board,'version':'V1'})['id']
        product = {'code':'BAT-SAMPLE','kind':'battery','name':'Battery','notes':'private',
                   'boards':[{'version_id':version,'quantity':1}]}
        product['id'] = catalog.save_product(product)['id']
        url = 'http://cloud/api/v1/internal/factory-catalog/model'
        with patch('factory_catalog.build_opener') as opener:
            opener.return_value.open.side_effect = HTTPError(url,503,'offline',{},None)
            catalog.sync_once(url,'service-token')
            self.assertEqual(catalog.summary(private=True)['products'][0]['synced_revision'],0)
            self.assertIn('503',catalog.summary(private=True)['products'][0]['sync_error'])

            def accept(request, timeout):
                self.assertEqual(request.get_header('X-factory-catalog-token'),'service-token')
                self.assertEqual(json.loads(request.data)['revision'],1)
                self.assertNotIn('notes',json.loads(request.data))
                catalog.save_product({**product,'name':'Battery v2'})
                return io.BytesIO(b'{"code":"BAT-SAMPLE","accepted":true}')

            opener.return_value.open.side_effect = accept
            catalog.sync_once(url,'service-token')
            pending = catalog.summary(private=True)['products'][0]
            self.assertEqual((pending['revision'],pending['synced_revision']),(2,1))

    def test_browser_usb_identification_and_verified_write_share_the_archive(self):
        root = Path(self.temp.name)
        web = Workstation(root/'online',root/'no-bundled',browser_usb=True)
        self.server.workstation = web
        self.assertEqual(self.request_json('/api/bootstrap')['runtime']['mode'],'browser')
        self.assertEqual(self.request_json('/api/ports'),{'ports':[]})
        for route, data in (('/api/directory',{'path':str(root)}),
                            ('/api/operation',{'operation':'flash'}),
                            ('/api/operation',{'operation':'inspect','port':'COM1'})):
            with self.assertRaises(HTTPError) as rejected:
                self.request_json(route,data)
            self.assertEqual(rejected.exception.code,400)

        port = 'WEB-'+'a'*32
        foreign = 'WEB-'+'b'*32
        key = '1'*32
        sn, mac = 'H1ZZP0013C00001K', 'C8:DA:29:F9:3D:00'
        snapshot = {'result':'OK','mac':mac,'model':'CS-MB-PANEL','firmware':'0.6.3',
                    'runtime_sn':sn,'saved_sn':sn,'identity_pending_reboot':False,
                    'boot_session':1,'elf_sha256':'1'*64,'panel_runtime_config_v3':True,
                    'panel_usb_config_v1':True,'led_brightness':50,
                    'inverter':{'configured_profile':7}}

        def respond(expected, reply):
            for _ in range(250):
                item = self.request_json('/api/browser-serial?port='+port+'&key='+key)['command']
                if item:
                    break
                time.sleep(.01)
            else:
                self.fail('server did not issue a serial command')
            self.assertIsNone(self.request_json('/api/browser-serial?port='+foreign+'&key='+key)['command'])
            self.assertIsNone(self.request_json('/api/browser-serial?port='+port+'&key='+'2'*32)['command'])
            [(command, rid, payload)] = Parser().feed(base64.b64decode(item['packet']))
            self.assertEqual(command,expected)
            data = base64.b64encode(frame(command|128,rid,json.dumps(reply).encode())).decode()
            response = {'port':port,'key':key,'id':item['id'],'packet':data}
            self.assertFalse(self.request_json('/api/browser-serial',{**response,'port':foreign})['accepted'])
            self.assertTrue(self.request_json('/api/browser-serial',response)['accepted'])
            return payload

        self.request_json('/api/operation',{'operation':'inspect','port':port,'browser_key':key})
        respond(1,snapshot)
        inspection = web.jobs.wait(2)['result']
        self.assertEqual(inspection['mac'],mac)
        self.assertEqual(inspection['archive_sn'],sn)
        self.assertEqual(self.request_json('/api/archives')['items'][0]['sn'],sn)

        self.request_json('/api/operation',{'operation':'inspect','port':port,'browser_key':key})
        respond(1,{**snapshot,'identity_pending_reboot':True})
        self.assertEqual(web.jobs.wait(2)['result']['archive_sn'],'')

        self.request_json('/api/operation',{'operation':'panel-settings','port':port,'browser_key':key,
                          'expected_mac':mac,'expected_sn':sn,'settings':{'display_timeout':0}})
        respond(1,snapshot)
        self.assertIn('不支持 USB 设置息屏时间',web.jobs.wait(2)['error'])
        self.assertIsNone(self.request_json('/api/browser-serial?port='+port+'&key='+key)['command'])

        snapshot['display_timeout'] = 2
        self.request_json('/api/operation',{'operation':'panel-settings','port':port,'browser_key':key,
                          'expected_mac':mac,'expected_sn':sn,'settings':{'led_brightness':35,'display_timeout':0}})
        respond(1,snapshot)
        written = respond(24,{'result':'OK','mac':mac,'saved_sn':sn,'configured_profile':7,'boot_session':1})
        self.assertEqual(json.loads(written[23:])['led_brightness'],35)
        self.assertEqual(json.loads(written[23:])['display_timeout'],0)
        respond(1,{**snapshot,'boot_session':2,'led_brightness':35,'display_timeout':0})
        finished = web.jobs.wait(2)
        self.assertFalse(finished['error'])
        self.assertEqual(finished['result']['after']['led_brightness'],35)
        self.assertEqual(finished['result']['after']['display_timeout'],0)

        snapshot.update(boot_session=2, firmware='0.6.39-modbus-unified',
                        panel_server_config_v1=True, server_settings={'mqtt_host':'old.example.com','mqtt_port':8883})
        settings={'mqtt_host':'new.example.com','mqtt_port':8883,'display_timeout':2}
        payload={'operation':'panel-settings','port':port,'browser_key':key,
                 'expected_mac':mac,'expected_sn':sn,'settings':settings}
        self.request_json('/api/operation',payload)
        respond(1,snapshot)
        first=respond(24,{'result':'ADMIN_BUSY'})
        respond(1,snapshot)
        retry=respond(24,{'result':'OK','mac':mac,'saved_sn':sn,'configured_profile':7,'boot_session':2})
        self.assertEqual(first,retry)
        self.assertEqual(json.loads(retry[23:]),{'mqtt_host':'new.example.com','firmware':snapshot['firmware'],'restart':True})
        respond(1,{**snapshot,'boot_session':3,'server_settings':{'mqtt_host':'new.example.com','mqtt_port':8883}})
        verified=web.jobs.wait(2)
        self.assertFalse(verified['error'])
        self.assertEqual(verified['result']['after']['mqtt_host'],'new.example.com')
        self.request_json('/api/operation',payload)
        respond(1,snapshot)
        respond(24,{'result':'OTA_BUSY'})
        self.assertIn('正在升级',web.jobs.wait(2)['error'])
        self.assertIsNone(self.request_json('/api/browser-serial?port='+port+'&key='+key)['command'])

    def test_reverse_proxy_prefix_serves_relative_assets_and_keeps_api_scoped(self):
        other = LocalServer(self.station,base_path='/factory/')
        thread = threading.Thread(target=other.serve_forever,kwargs={'poll_interval':0.05})
        thread.start()
        try:
            request = Request(other.url+'/factory/',headers={'X-Station-Token':other.token})
            with urlopen(request,timeout=8) as response:
                html = response.read().decode()
            self.assertIn('href="app.css"',html)
            self.assertIn('name="api-base" content="/factory"',html)
            with urlopen(other.url+'/factory/browser-flash.mjs',timeout=8) as response:
                self.assertEqual(response.headers.get_content_type(),'text/javascript')
            request = Request(other.url+'/factory/api/status',headers={'X-Station-Token':other.token})
            with urlopen(request,timeout=8) as response:
                self.assertEqual(json.loads(response.read()),{'job':None})
        finally:
            other.shutdown()
            other.server_close()
            thread.join()

    def test_reuses_desktop_station_and_remembers_form_without_secrets(self):
        self.station.station.save_production_preferences({'model':'3KU','led_percent':'42','uart_wiring':'硬件反相',
            'source':'生成 SN','sn.month':'10','sn.country':'DE - 德国'})
        initial = self.request_json('/api/bootstrap')
        self.assertEqual(initial['defaults']['uart_wiring'],1)
        self.assertEqual(initial['defaults']['mqtt_port'],8883)
        self.assertIn('PWR2KH12H1',initial['device_models'])
        self.assertTrue(initial['defaults']['weather_forecast_url'].startswith('https://'))
        self.assertNotIn('hardware_number_start',initial['defaults'])
        self.assertNotIn('hw_bms',initial['defaults'])
        self.assertEqual(initial['preferences']['settings']['uart_wiring'],2)
        self.assertEqual(initial['preferences']['sn']['fields']['month'],'10')
        fields = {**initial['sn_defaults'],'year':'2025','month':'10'}
        source = {'source':'fields','fields':fields,'count':2,'model':'3KU'}
        serials = self.request_json('/api/sn',source)
        self.assertEqual(serials['first'], 'H1DEA0012A00001O')
        self.assertEqual(serials['last'], 'H1DEA0012A00002G')
        self.request_json('/api/preferences',{'sn':{**source,'text':'SERIAL-LIST'},
                                              'settings':{'led_percent':55,'device_model':'6KU'}})
        current = self.station.station.production_preferences(PREFS_NAME)
        self.assertNotIn('text',current['sn'])
        self.assertEqual(current['settings']['led_percent'],55)
        self.assertEqual(current['settings']['device_model'],'6KU')
        with self.assertRaises(HTTPError) as failure:
            self.request_json('/api/preferences',{'password':'should never persist'})
        self.assertEqual(failure.exception.code,400)

    def test_data_round_trip_preview_and_archive_search(self):
        sn,mac = 'H1ZZX00139000000','02:00:00:00:00:01'
        self.station.station.attach(sn,mac,'3KU')
        self.request_json('/api/device/archive',{'sn':sn,'changes':{'remarks':'试产','hw_comm':'R2.1'}})
        with self.try_request('/api/download?kind=csv') as response:
            record = list(csv.DictReader(io.StringIO(response.read().decode('utf-8-sig'))))[0]
        self.assertEqual(record['hw_comm'],'R2.1')
        self.assertNotIn('hardware_number',record)
        self.assertNotIn('hw_bms',record)
        with self.try_request('/api/download?kind=db') as response:
            blob = response.read()
        self.assertTrue(blob.startswith(b'SQLite format 3'))
        self.assertEqual(self.request_json('/api/device?sn='+sn)['details']['remarks'],'试产')
        second = Path(self.temp.name)/'second'
        second.mkdir()
        self.request_json('/api/directory',{'path':str(second)})
        preflight = self.request_json('/api/import?name=old.sqlite3&preview=1',blob)
        self.assertEqual(preflight['added'],1)
        self.assertEqual(self.request_json('/api/archives')['total'],0)
        self.request_json('/api/import?name=old.sqlite3&preview=0',blob)
        self.assertEqual(self.request_json('/api/archives?q=3KU')['items'][0]['mac'],mac)
        station = sqlite3.connect(second/'factory_sn.sqlite3')
        try:
            self.assertEqual(station.execute('PRAGMA quick_check').fetchone()[0],'ok')
        finally:
            station.close()
