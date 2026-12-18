"""Loopback browser UI for the CSERGY workstation."""

import argparse
import base64
import datetime
import errno
import hashlib
import io
import json
import mimetypes
import os
import re
import secrets
import sqlite3
import sys
import webbrowser
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path, PurePosixPath
from tempfile import TemporaryDirectory
from threading import Event, RLock, Thread, Timer
from urllib.parse import parse_qs, quote, urlsplit
from urllib.request import ProxyHandler, build_opener
from zipfile import BadZipFile, ZipFile

from factory_catalog import Catalog
from factory_production_sn import SN_COUNTRIES, SN_GRADES, SN_MANUFACTURERS, SN_YEARS
from factory_servers import SERVER_FIELDS, validate_servers
from factory_station import Station
from factory_tool import save
from factory_web_jobs import Jobs, serial_rows
from factory_web_serial import BrowserSerial, browser_key, browser_port
from panel_batch import DEVICE_MODELS, PROFILE_NAMES, archive_device_model
from panel_production import prepare_firmware, supports_display_timeout
from panel_settings import DISPLAY_TIMEOUTS


VERSION = '3.1.2'
HEALTH_RESPONSE = f'CSERGY Factory Web {VERSION}'.encode('ascii')
PREFS_NAME = 'browser-production-v1'
MEMORY_FIELDS = ('sn','settings','firmware','first_install','flash_baud')
SN_KEYS = {'source','fields','first_sn','count','model'}
SN_FIELD_KEYS = {'manufacturer_type','site','country','grade','year','month','customer_start','sequence_start'}
JSON_LIMIT = 2*1024*1024
FILE_LIMIT = 50*1024*1024
FIRMWARE_FILES = {'flash_manifest.json':32*1024,'bootloader.bin':0x8000,
                  'partition-table.bin':0x1000,'ota_data_initial.bin':0x2000,'app.bin':0x1a0000}
ASSET_FILES = {'/':'index.html','/app.css':'app.css','/app.js':'app.js','/serial.js':'serial.js',
               '/catalog.js':'catalog.js',
               '/browser-flash.mjs':'browser-flash.mjs','/esptool-0.7.1.mjs':'esptool-0.7.1.mjs',
               '/esptool-LICENSE.txt':'esptool-LICENSE.txt'}
ONLINE_URL = 'https://101.43.90.25/factory/'
BUNDLED_ENDPOINTS = {
    'mqtt_host':'mqtt.jiuxiaoyw.online', 'mqtt_port':8883,
    'weather_forecast_url':'https://api.open-meteo.com/v1/forecast',
    'weather_city_url':'https://geocoding-api.open-meteo.com/v1/search',
    'weather_location_url':'https://ipwho.is/?fields=success,city,latitude,longitude',
}
LEGACY_PRODUCTION_FIELDS = {'hardware_number_start','hw_bms'}


def service_trace(record):
    """Expose only service milestones, never raw settings, credentials or operator notes."""
    if record.get('trashed'):
        raise ValueError('archive unavailable')
    milestones = []
    details = record.get('details') or {}
    order = str(details.get('work_order') or details.get('batch') or '')[:64]
    for event in record.get('timeline', []):
        kind = event.get('kind')
        data = event.get('details') or {}
        if kind == 'test':
            outcome = (data.get('report') or {}).get('overall')
            if outcome not in ('PASS', 'FAIL', 'PENDING'):
                continue
            label = ('出厂测试' if data.get('purpose') == '出厂测试' else '工位测试') + ' ' + outcome
        elif kind == 'production':
            label = '生产烧录'
            number = order or str(data.get('work_order') or data.get('batch') or '')[:64]
            if number:
                label += ' · ' + number
        elif kind in ('fault', 'identity_change', 'runtime_change'):
            label = {'fault':'故障处理', 'identity_change':'身份变更', 'runtime_change':'运行配置变更'}[kind]
        else:
            continue
        milestones.append({'event_type':'factory_' + kind, 'created_at':event['time'], 'detail':label})
    return {'sn':record['sn'], 'mac':record['mac'], 'timeline':milestones[:50]}


def app_directory():
    return Path(sys.executable).parent if getattr(sys,'frozen',False) else Path(__file__).resolve().parent.parent/'release'


def static_directory():
    return Path(getattr(sys,'_MEIPASS', Path(__file__).parent))/'factory_web_ui'


def settings_location():
    return Path(os.environ.get('LOCALAPPDATA') or Path.home()/'AppData'/'Local')/'CSERGY'/'FactoryTool'/'workstation.json'


def default_directory():
    try:
        data = json.loads(settings_location().read_text(encoding='utf-8'))
        path = Path(data['data_dir'])
        if path.is_absolute() and path.is_dir():
            return path
    except (OSError,TypeError,KeyError,ValueError):
        pass
    return app_directory()/'工位数据'


def initial_settings():
    today = datetime.date.today()
    return {'model':'3KU','device_model':'','led_percent':50,'display_brightness':100,'display_timeout':'','uart_wiring':1,'address':1,'baud':9600,
            'parity':0,'hardware_code':'','hw_controller':'',
            'hw_system':'','hw_dsp':'','hw_comm':'','inverter_version':'','expected_firmware':'',
            'batch':today.strftime('%Y%m%d'),'work_order':'','station_id':'','operator':'','remarks':'',
            **BUNDLED_ENDPOINTS,'ota_origin':''}


def initial_sn():
    today = datetime.date.today()
    return {'manufacturer_type':SN_MANUFACTURERS[0],'site':'1','country':'DE - 德国','grade':SN_GRADES[0],
            'year':str(today.year),'month':str(today.month),'customer_start':'001','sequence_start':'00001'}


def plain_values(raw, allowed):
    if not isinstance(raw,dict) or raw.keys()-allowed:
        raise ValueError('配置里有未知字段')
    if any(type(value) not in (str,int) or len(str(value))>1000 for value in raw.values()):
        raise ValueError('配置值格式无效')
    return raw


def form_preferences(payload, registered=()):
    if payload.keys()-set(MEMORY_FIELDS):
        raise ValueError('只能保存生产表单参数')
    result = dict(payload)
    if 'settings' in result:
        settings = plain_values(result['settings'],initial_settings().keys()|LEGACY_PRODUCTION_FIELDS)
        archive_device_model(settings.get('device_model'), registered=registered)
        result['settings'] = normalize_desktop_settings(settings)
    if 'sn' in result:
        if not isinstance(result['sn'],dict) or result['sn'].keys()-SN_KEYS-{'text'}:
            raise ValueError('SN 表单格式无效')
        sn = {key:value for key,value in result['sn'].items() if key in SN_KEYS}
        plain_values({k:v for k,v in sn.items() if k!='fields'}, SN_KEYS)
        plain_values(sn.get('fields',{}),SN_FIELD_KEYS)
        result['sn'] = sn
    if 'first_install' in result and type(result['first_install']) is not bool:
        raise ValueError('首次装机选项无效')
    plain_values({k:v for k,v in result.items() if k in ('firmware','flash_baud')}, set(MEMORY_FIELDS))
    return result


def normalize_desktop_settings(values):
    fields = initial_settings()
    clean = {key:value for key,value in values.items() if key in fields and type(value) in (str,int)}
    wiring = {'固件默认':0,'直连（软件双反相）':1,'直连（软件反相）':1,'硬件反相':2}
    parity = {'无校验':0,'偶校验':1,'奇校验':2}
    for key,labels in (('uart_wiring',wiring),('parity',parity)):
        if key in clean:
            clean[key] = labels.get(clean[key],clean[key])
    for key,value in clean.items():
        if value in ('待填写','随所选固件读取','固件默认','跟随升级清单') or key=='remarks' and value=='无':
            clean[key] = ''
    if str(clean.get('uart_wiring'))=='0':
        clean['uart_wiring']=1
    for key in BUNDLED_ENDPOINTS:
        if key in clean and clean[key]=='':
            clean[key]=BUNDLED_ENDPOINTS[key]
    return clean


def desktop_preferences(station):
    desktop = station.production_preferences()
    if not desktop:
        return {}
    return {'settings':normalize_desktop_settings(desktop),
            'sn':{'fields':{key[3:]:value for key,value in desktop.items() if key.startswith('sn.')},
                  'source':{'导入 SN':'text','按起始 SN':'existing'}.get(desktop.get('source'),'fields'),
                  'count':desktop.get('count',1),'first_sn':desktop.get('first_sn','')},
            'first_install':desktop.get('first_install',False)}


class FirmwareLibrary:
    def __init__(self, root, bundled):
        self.root = root/'固件库'
        self.bundled = bundled
        self.packaged = {'bundled-current':bundled.with_name('modbus-panel-current'), 'bundled':bundled}

    def spec(self, key):
        candidate = self.packaged.get(key) if isinstance(key,str) else None
        if candidate and (candidate/'flash_manifest.json').is_file():
            return {'release':str(candidate)}
        if not isinstance(key,str) or not re.fullmatch(r'[a-f0-9]{40}',key):
            raise ValueError('请选择已导入或随包提供的面板固件')
        folder = self.root/key
        if (folder/'flash_manifest.json').is_file():
            return {'release':str(folder)}
        for kind in ('app','merged'):
            binary = folder/(kind+'.bin')
            if binary.is_file():
                return {'bin_file':str(binary),'bin_kind':kind,'layout':str(self.bundled)}
        raise ValueError('所选固件已移除，请重新导入')

    def describe(self, key, name=None):
        spec = self.spec(key)
        image = prepare_firmware(spec,False)
        if name is None and key not in self.packaged:
            name = (self.root/key/'name.txt').read_text(encoding='utf-8')
        return {'id':key,'name':name or '随包面板固件','version':image.version,'kind':image.kind,
                'display_timeout_supported':supports_display_timeout(image)}

    def list(self):
        keys = [key for key,folder in self.packaged.items() if (folder/'flash_manifest.json').is_file()]
        if self.root.is_dir():
            keys += sorted(path.name for path in self.root.iterdir() if path.is_dir() and (path/'name.txt').is_file())
        descriptors = []
        for key in keys:
            try:
                descriptors.append(self.describe(key))
            except (ValueError,RuntimeError,OSError):
                continue
        return descriptors

    def unpack(self, data, destination):
        with ZipFile(io.BytesIO(data)) as archive:
            entries = archive.infolist()
            if len(entries)>10000:
                raise ValueError('请选择只包含面板固件的 ZIP')
            names = {entry.filename:entry for entry in entries}
            manifests = [name for name in names if PurePosixPath(name).name=='flash_manifest.json']
            if len(entries)!=len(names) or len(manifests)!=1:
                raise ValueError('ZIP 里须有一套固件及其 flash_manifest.json')
            parent = PurePosixPath(manifests[0]).parent
            for name,limit in FIRMWARE_FILES.items():
                entry = names.get((parent/name).as_posix())
                if entry is None or entry.is_dir() or not 0<entry.file_size<=limit:
                    raise ValueError('固件 ZIP 缺少分区文件或大小无效')
                (destination/name).write_bytes(archive.read(entry))

    def upload(self, name, kind, data):
        name = Path(name.replace('\\','/')).name
        if kind not in ('app','merged','zip') or not data or not name or len(name)>150 or any(ord(c)<32 for c in name):
            raise ValueError('请选择应用 BIN、4 MB 合并 BIN 或固件 ZIP')
        if kind!='zip' and len(data)>0x400000:
            raise ValueError('面板 BIN 超过 4 MB')
        key = hashlib.sha256(kind.encode()+data).hexdigest()[:40]
        self.root.mkdir(exist_ok=True,parents=True)
        destination = self.root/key
        if not destination.exists():
            with TemporaryDirectory(dir=self.root,prefix='.checking-') as temp:
                staging = Path(temp)/'images'
                staging.mkdir()
                if kind=='zip':
                    self.unpack(data,staging)
                    prepare_firmware({'release':str(staging)},False)
                else:
                    binary = staging/(kind+'.bin')
                    binary.write_bytes(data)
                    prepare_firmware({'bin_file':str(binary),'bin_kind':kind,'layout':str(self.bundled)},False)
                (staging/'name.txt').write_text(name,encoding='utf-8')
                try:
                    staging.rename(destination)
                except FileExistsError:
                    pass
        return self.describe(key)


class Workstation:
    def __init__(self, directory, bundled, *, remember=None, jobs_factory=Jobs, browser_usb=False):
        self.lock = RLock()
        self.bundled = bundled
        self.remember = remember
        self.jobs_factory = jobs_factory
        self.browser_serial = BrowserSerial() if browser_usb else None
        self.activate(directory)

    def activate(self, path):
        path = Path(path).resolve()
        station = Station(path/'factory_sn.sqlite3',functional_testing=False)
        options = {'execute':self.browser_serial.execute,'browser_usb':True} if self.browser_serial else {}
        jobs = self.jobs_factory(path,station,**options)
        self.directory,self.station,self.jobs = path,station,jobs
        self.firmware = FirmwareLibrary(path,self.bundled)
        self.catalog = Catalog(path/'factory_catalog.sqlite3')

    def registered_models(self):
        return {item['code']: item['name'] for item in self.catalog.summary()['products']}

    def bootstrap(self):
        options = {'manufacturer_type':SN_MANUFACTURERS,'site':tuple(map(str,range(10))),
                   'country':SN_COUNTRIES,'grade':SN_GRADES,'year':SN_YEARS,'month':tuple(map(str,range(1,13)))}
        choices = self.firmware.list()
        preferences = self.station.production_preferences(PREFS_NAME) or desktop_preferences(self.station)
        if preferences and isinstance(preferences.get('settings'),dict):
            preferences['settings'] = normalize_desktop_settings(preferences['settings'])
        return {'version':VERSION,'data_dir':str(self.directory),'defaults':initial_settings(),'sn_defaults':initial_sn(),
                'sn_options':options,'models':list(PROFILE_NAMES.values()),
                'device_models':{**DEVICE_MODELS, **self.registered_models()},
                'display_timeouts':DISPLAY_TIMEOUTS,'preferences':preferences,
                'firmware':next((item for item in choices if item['id'] in self.firmware.packaged),None),'firmwares':choices,
                'templates':{name:normalize_desktop_settings(values) for name,values in self.station.templates().items()},
                'runtime':{'usb_supported':bool(self.browser_serial) or os.name=='nt',
                           'mode':'browser' if self.browser_serial else 'station' if os.name=='nt' else 'server'}}

    def change_directory(self, path):
        if self.jobs.busy or (self.jobs.status() or {}).get('diagnostic'):
            raise RuntimeError('请先结束当前工位操作')
        if not isinstance(path,str) or not Path(path).is_absolute() or not Path(path).is_dir():
            raise ValueError('请输入本机已有工位数据目录的完整路径')
        self.activate(path)
        if self.remember:
            save(self.remember, {'data_dir':str(self.directory)})
        return self.bootstrap()

    def get(self, route, query):
        if route=='/api/bootstrap':
            return self.bootstrap()
        if route=='/api/status':
            if self.browser_serial:
                return {'job':self.jobs.status(query.get('port',''))}
            return {'job':self.jobs.status()}
        if route=='/api/ports':
            if self.browser_serial:
                return {'ports':[]}
            from serial.tools import list_ports
            return {'ports':[{'port':p.device,'label':p.description,'native':(p.vid,p.pid)==(0x303a,0x1001)}
                             for p in list_ports.comports()]}
        if route=='/api/archives':
            entries = self.station.search(query.get('q','')[:250],trashed=query.get('trash')=='1')
            return {'items':entries[:250],'total':len(entries)}
        if route=='/api/device':
            return self.station.device(query.get('sn',''))
        if route=='/api/faults':
            return {'items':self.station.faults(query.get('sn',''))}
        if route=='/api/catalog/choices':
            return self.catalog.summary()
        if route=='/api/catalog/private':
            return self.catalog.summary(private=True)
        if route=='/api/browser-serial' and self.browser_serial:
            port = browser_port(query.get('port'))
            key = browser_key(query.get('key'))
            return {'command':self.browser_serial.next_command(port,key),'running':self.jobs.browser_active(port,key)}
        raise FileNotFoundError(route)

    def download(self, kind):
        with TemporaryDirectory() as folder:
            if kind=='db':
                name, operation = '工位数据库.sqlite3',self.station.backup
            elif kind=='csv':
                name, operation = '硬件档案.csv',lambda dest:self.station.export_csv(dest,omit=('hardware_number','hw_bms'))
            else:
                raise ValueError('请选择 SQLite 或 CSV')
            path = Path(folder)/name
            operation(path)
            return name,path.read_bytes()

    def upload(self, route, query, raw):
        if route=='/api/catalog/file':
            return self.catalog.upload(query.get('scope'), int(query.get('owner','0')), query.get('kind'),
                                       query.get('name',''), raw)
        if route=='/api/firmware':
            return self.firmware.upload(query.get('name',''),query.get('kind',''),raw)
        if self.jobs.busy:
            raise RuntimeError('当前正在操作设备，请完成后再导入台账')
        suffix = Path(query.get('name','')).suffix.lower()
        if suffix not in ('.db','.sqlite','.sqlite3','.csv'):
            raise ValueError('请选择 SQLite 或 CSV 台账')
        with TemporaryDirectory() as folder:
            source = Path(folder)/('archive'+suffix)
            source.write_bytes(raw)
            return self.station.import_data(source,preview=query.get('preview','1')!='0')

    def post(self, route, data):
        if self.browser_serial:
            if route=='/api/browser-serial':
                port = browser_port(data.get('port'))
                return {'accepted':self.browser_serial.answer(port,browser_key(data.get('key')),data)}
            if route=='/api/directory':
                raise ValueError('在线工位统一使用服务器数据库')
        if route=='/api/sn':
            rows = serial_rows(data)
            return {'count':len(rows),'first':rows[0]['sn'],'last':rows[-1]['sn'],'rows':rows[:100]}
        if route=='/api/production/start':
            selected_model = (data.get('settings') or {}).get('device_model') if isinstance(data.get('settings'), dict) else None
            archive_device_model(selected_model, registered=self.registered_models())
            catalog_labels = self.catalog.production_labels(data.get('board_version_id'), selected_model)
            firmware = data.get('firmware','bundled')
            if isinstance(firmware,str) and firmware in self.firmware.packaged and isinstance(data.get('settings'),dict):
                settings = dict(data['settings'])
                mqtt = ('mqtt_host','mqtt_port')
                endpoints = set(BUNDLED_ENDPOINTS)-set(mqtt)
                if all(str(settings.get(key,BUNDLED_ENDPOINTS[key]))==str(BUNDLED_ENDPOINTS[key]) for key in mqtt):
                    endpoints.update(mqtt)
                for key in endpoints:
                    if str(settings.get(key))==str(BUNDLED_ENDPOINTS[key]):
                        settings.pop(key,None)
                # Display the effective compiled defaults, but leave the stored override unset.
                data = {**data,'settings':settings}
            spec = self.firmware.spec(firmware)
            if catalog_labels:
                return self.jobs.start_production(data,spec,catalog_labels=catalog_labels)
            return self.jobs.start_production(data,spec)
        if route=='/api/production/stop':
            return self.jobs.stop()
        if route=='/api/production/resume':
            return self.jobs.resume_production(data)
        if route=='/api/production/abandon':
            return self.jobs.abandon_production()
        if route=='/api/operation':
            operation = data.get('operation')
            if operation in ('diagnostic-start','diagnostic-stop','live','test'):
                raise FileNotFoundError(route)
            spec = self.firmware.spec(data.get('firmware','bundled')) if operation=='flash' else None
            return self.jobs.start_operation(data,firmware_spec=spec)
        if route=='/api/preferences':
            self.station.save_production_preferences(form_preferences(data,self.registered_models()),PREFS_NAME)
        elif route=='/api/templates':
            settings = plain_values(data.get('settings'), initial_settings().keys())
            archive_device_model(settings.get('device_model'), registered=self.registered_models())
            validate_servers({key:settings[key] for key in SERVER_FIELDS if settings.get(key) not in ('',None)})
            self.station.save_template(data['name'],settings)
        elif route=='/api/faults/create':
            return {'id':self.station.add_fault(data['sn'],data['symptom'],data.get('operator',''),data.get('test_id'))}
        elif route=='/api/faults/update':
            self.station.update_fault(data['id'],data['status'],data['note'],data.get('operator',''))
        elif route=='/api/device/archive':
            self.station.update_archive(data['sn'],data['changes'],data.get('operator',''),registered=self.registered_models())
        elif route=='/api/device/archive/visibility':
            if type(data.get('trashed')) is not bool:
                raise ValueError('请选择移入回收站或恢复档案')
            self.station.set_archive_visibility(data['sn'],data['mac'],trashed=data['trashed'])
        elif route=='/api/directory':
            return self.change_directory(data.get('path',''))
        elif route=='/api/catalog/boards':
            return self.catalog.save_board(data)
        elif route=='/api/catalog/versions':
            return self.catalog.save_version(data)
        elif route=='/api/catalog/products':
            return self.catalog.save_product(data)
        elif route=='/api/catalog/orders':
            return self.catalog.save_component_order(data)
        else:
            raise FileNotFoundError(route)
        return {'ok':True}


class LocalServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self, workstation, port=0, assets=None, host='127.0.0.1', public_url='',
                 auth_user='', auth_password='', base_path='', catalog_password='',
                 catalog_token='', catalog_sync_url=''):
        self.workstation = workstation
        self.token = secrets.token_urlsafe(32)
        self.assets = assets or static_directory()
        public_url = public_url.strip().rstrip('/')
        if public_url:
            parsed = urlsplit(public_url)
            if parsed.scheme not in ('http','https') or not parsed.netloc or parsed.path not in ('','/'):
                raise ValueError('公开地址须为只包含协议和主机的 URL')
            self.url = f'{parsed.scheme}://{parsed.netloc}'
            self.authority = parsed.netloc
        else:
            advertised_host = '127.0.0.1' if host in ('127.0.0.1','localhost') else host
            self.authority = f'{advertised_host}:{port}'
            self.url = f'http://{self.authority}'
        self.auth_header = ''
        if auth_password:
            credentials = f'{auth_user or "admin"}:{auth_password}'.encode('utf-8')
            self.auth_header = 'Basic ' + base64.b64encode(credentials).decode('ascii')
        self.base_path = ('/' + base_path.strip('/')) if base_path.strip('/') else ''
        self.local_catalog = not public_url and host in ('127.0.0.1','localhost')
        self.catalog_password = catalog_password.encode('utf-8')
        self.catalog_token = catalog_token.encode('utf-8')
        self.catalog_sync_url = catalog_sync_url
        self.catalog_stop = Event()
        super().__init__((host,port),Handler)
        self.url = self.url.replace(':0',f':{self.server_port}')
        self.authority = self.authority.replace(':0',f':{self.server_port}')
        self.catalog_worker = None
        if catalog_sync_url and catalog_token:
            self.catalog_worker = Thread(target=self.sync_catalog, args=(catalog_token,), daemon=True)
            self.catalog_worker.start()

    def sync_catalog(self, token):
        while not self.catalog_stop.is_set():
            try:
                self.workstation.catalog.sync_once(self.catalog_sync_url, token)
            except (OSError, sqlite3.Error) as error:
                print(f'产品目录同步暂不可用：{error}', file=sys.stderr, flush=True)
            self.catalog_stop.wait(15)

    def server_close(self):
        self.catalog_stop.set()
        super().server_close()


class Handler(BaseHTTPRequestHandler):
    def log_message(self,*_):
        pass

    def setup(self):
        super().setup()
        self.connection.settimeout(30)

    def send_bytes(self, status, data, content_type, **headers):
        self.send_response(status)
        self.send_header('Content-Type',content_type)
        self.send_header('Content-Length',str(len(data)))
        self.send_header('Cache-Control','no-store')
        self.send_header('X-Content-Type-Options','nosniff')
        self.send_header('Referrer-Policy','no-referrer')
        self.send_header('Content-Security-Policy',"default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'")
        for name,value in headers.items():
            self.send_header(name,value)
        self.end_headers()
        self.wfile.write(data)

    def send_json(self, status, payload):
        self.send_bytes(status,json.dumps(payload,ensure_ascii=False).encode('utf-8'),'application/json; charset=utf-8')

    def dispatch(self, write):
        route = urlsplit(self.path)
        route_path = route.path
        if self.server.base_path:
            prefix = self.server.base_path + '/'
            if route_path == self.server.base_path:
                return self.send_bytes(HTTPStatus.PERMANENT_REDIRECT,b'',
                                       'text/plain; charset=utf-8',**{'Location':prefix})
            if not route_path.startswith(prefix):
                return self.send_json(HTTPStatus.NOT_FOUND,{'error':'工作台不在当前路径'})
            route_path = '/' + route_path[len(prefix):]
        if not write and route_path=='/healthz':
            return self.send_bytes(HTTPStatus.OK,HEALTH_RESPONSE,'text/plain; charset=utf-8')
        if not write and route_path in ('/api/catalog/bridge', '/api/catalog/bridge-file', '/api/catalog/bridge-device'):
            provided = self.headers.get('X-Factory-Catalog-Token','').encode('utf-8')
            if not self.server.catalog_token or not secrets.compare_digest(provided, self.server.catalog_token):
                return self.send_json(HTTPStatus.FORBIDDEN,{'error':'资料接口未授权'})
            catalog = self.server.workstation.catalog
            if route_path.endswith('/bridge-device'):
                try:
                    record = self.server.workstation.station.device(parse_qs(route.query).get('sn',[''])[-1])
                    trace = service_trace(record)
                except ValueError:
                    return self.send_json(HTTPStatus.NOT_FOUND, {'error':'archive unavailable'})
                return self.send_json(HTTPStatus.OK, trace)
            if route_path.endswith('/bridge-file'):
                key = parse_qs(route.query).get('id',[''])[-1]
                return self.send_catalog_file(catalog,key)
            return self.send_json(HTTPStatus.OK,catalog.summary(private=True))
        if self.server.auth_header and not secrets.compare_digest(self.headers.get('Authorization',''),self.server.auth_header):
            return self.send_bytes(HTTPStatus.UNAUTHORIZED,b'Authentication required','text/plain; charset=utf-8',
                                   **{'WWW-Authenticate':'Basic realm="CSERGY Factory Web", charset="UTF-8"'})
        origin = self.headers.get('Origin')
        if self.headers.get('Host')!=self.server.authority or (origin and origin!=self.server.url):
            return self.send_json(HTTPStatus.FORBIDDEN,{'error':'只接受本机工位页面的操作'})
        if not write and route_path in ASSET_FILES:
            name = ASSET_FILES[route_path]
            source = (self.server.assets/name).read_bytes()
            if name=='index.html':
                token = self.server.token.encode('ascii')
                if b'__STATION_TOKEN__' in source:
                    source = source.replace(b'__STATION_TOKEN__',token)
                else:
                    source = source.replace(b'</head>',b'<meta name="station-token" content="'+token+b'">\n</head>',1)
                api_base = self.server.base_path.encode('ascii')
                source = source.replace(b'</head>',b'<meta name="api-base" content="'+api_base+b'">\n</head>',1)
            content_type = 'text/javascript' if name.endswith(('.js','.mjs')) else (
                mimetypes.guess_type(name)[0] or 'text/plain')
            return self.send_bytes(HTTPStatus.OK,source,content_type+'; charset=utf-8')
        if not secrets.compare_digest(self.headers.get('X-Station-Token',''),self.server.token):
            return self.send_json(HTTPStatus.FORBIDDEN,{'error':'会话已变化，请刷新工位页面'})
        if route_path.startswith('/api/catalog/') and (write or route_path!='/api/catalog/choices'):
            provided = self.headers.get('X-Catalog-Password','').encode('utf-8')
            authorized = self.server.auth_header or self.server.local_catalog or (
                self.server.catalog_password and secrets.compare_digest(provided,self.server.catalog_password))
            if not authorized:
                return self.send_json(HTTPStatus.FORBIDDEN,{'error':'请输入资料管理口令'})
        query = {key:values[-1] for key,values in parse_qs(route.query).items()}
        workstation = self.server.workstation
        if write:
            upload = route_path in ('/api/import','/api/firmware','/api/catalog/file')
            limit = FILE_LIMIT if upload else JSON_LIMIT
            size = int(self.headers.get('Content-Length','0'))
            if not 0<=size<=limit:
                return self.send_json(HTTPStatus.REQUEST_ENTITY_TOO_LARGE,{'error':'文件或工单超出大小限制'})
            raw = self.rfile.read(size)
            if len(raw)!=size:
                raise ValueError('传输意外中断')
            if not upload:
                data = json.loads(raw) if raw else {}
                if not isinstance(data,dict):
                    raise ValueError('工单须为 JSON 对象')
            with workstation.lock:
                result = workstation.upload(route_path,query,raw) if upload else workstation.post(route_path,data)
        elif route_path=='/api/catalog/file':
            return self.send_catalog_file(workstation.catalog,query.get('id'))
        elif route_path=='/api/browser-flash-image' and workstation.browser_serial:
            data = workstation.browser_serial.segment(browser_port(query.get('port')),browser_key(query.get('key')),
                                                      query.get('id'),int(query.get('index','-1')))
            return self.send_bytes(HTTPStatus.OK,data,'application/octet-stream')
        elif route_path=='/api/download':
            with workstation.lock:
                name,data = workstation.download(query.get('kind'))
            return self.send_bytes(HTTPStatus.OK,data,'application/octet-stream',
                                   **{'Content-Disposition':"attachment; filename*=UTF-8''"+quote(name)})
        else:
            with workstation.lock:
                result = workstation.get(route_path,query)
            if route_path=='/api/catalog/private':
                result['sync_enabled'] = bool(self.server.catalog_worker)
        self.send_json(HTTPStatus.OK,result)

    def send_catalog_file(self, catalog, key):
        name, content_type, data = catalog.file(key)
        return self.send_bytes(HTTPStatus.OK,data,content_type,
                               **{'Content-Disposition':"attachment; filename*=UTF-8''"+quote(name)})

    def handle_request(self, write):
        try:
            self.dispatch(write)
        except (BrokenPipeError,ConnectionResetError):
            pass
        except FileNotFoundError:
            self.send_json(HTTPStatus.NOT_FOUND,{'error':'未找到所选功能或文件'})
        except (ValueError,TypeError,KeyError,BadZipFile) as error:
            self.send_json(HTTPStatus.BAD_REQUEST,{'error':str(error)})
        except (RuntimeError,OSError,sqlite3.Error) as error:
            self.send_json(HTTPStatus.CONFLICT,{'error':str(error)})

    def do_GET(self):
        self.handle_request(False)

    def do_POST(self):
        self.handle_request(True)


def existing_workstation(port):
    if not port:
        return None
    address = f'http://127.0.0.1:{port}'
    try:
        with build_opener(ProxyHandler({})).open(address+'/healthz',timeout=1) as response:
            if response.read(100)==HEALTH_RESPONSE:
                return address
    except OSError:
        pass
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--data-dir',type=Path)
    parser.add_argument('--firmware-dir',type=Path)
    parser.add_argument('--port',type=int,default=8765)
    parser.add_argument('--host',default='127.0.0.1')
    parser.add_argument('--public-url',default=os.environ.get('CSERGY_PUBLIC_URL',''))
    parser.add_argument('--auth-user',default=os.environ.get('CSERGY_AUTH_USER','admin'))
    parser.add_argument('--auth-password',default=os.environ.get('CSERGY_AUTH_PASSWORD',''))
    parser.add_argument('--allow-anonymous',action='store_true',
                        default=os.environ.get('CSERGY_ALLOW_ANONYMOUS')=='1')
    parser.add_argument('--base-path',default=os.environ.get('CSERGY_BASE_PATH',''))
    parser.add_argument('--no-browser',action='store_true')
    parser.add_argument('--local',action='store_true',help='显式启动旧版本地工位，用于离线烧录')
    parser.add_argument('--serve',action='store_true',help='运行工位服务器')
    args = parser.parse_args()
    if os.name=='nt' and not (args.local or args.serve):
        return 0 if webbrowser.open(ONLINE_URL) else 1
    if args.host not in ('127.0.0.1','localhost') and not (args.auth_password or args.allow_anonymous):
        parser.error('非本机监听须设置 CSERGY_AUTH_PASSWORD 或明确启用 CSERGY_ALLOW_ANONYMOUS=1')
    auth_password = '' if args.allow_anonymous else args.auth_password
    if hasattr(sys.stdout,'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8')
        sys.stderr.reconfigure(encoding='utf-8')
    bundled = args.firmware_dir or app_directory()/'firmware'/'modbus-panel'
    try:
        workstation = Workstation(args.data_dir or default_directory(),bundled,
                                  remember=None if args.data_dir else settings_location(),
                                  browser_usb=args.host not in ('127.0.0.1','localhost'))
        with LocalServer(workstation,args.port,host=args.host,public_url=args.public_url,
                         auth_user=args.auth_user,auth_password=auth_password,base_path=args.base_path,
                         catalog_password=os.environ.get('CSERGY_CATALOG_PASSWORD',''),
                         catalog_token=os.environ.get('FACTORY_CATALOG_TOKEN',''),
                         catalog_sync_url=os.environ.get('CSERGY_CATALOG_SYNC_URL','')) as server:
            print(f'CSERGY 工位 {VERSION} · {server.url}',flush=True)
            print('工位数据库：'+str(workstation.station.path),flush=True)
            if not args.no_browser:
                Timer(0.2,webbrowser.open,args=(server.url,)).start()
            try:
                server.serve_forever()
            except KeyboardInterrupt:
                if workstation.jobs.busy:
                    try:
                        workstation.jobs.stop()
                    except (RuntimeError,ValueError):
                        pass
                    print('等待当前串口操作完成。',flush=True)
                    workstation.jobs.wait()
    except (OSError,ValueError,sqlite3.Error) as error:
        if getattr(error,'errno',None) in (errno.EADDRINUSE,10048):
            address=existing_workstation(args.port)
            if address:
                print(f'工位已在运行 · {address}',flush=True)
                if not args.no_browser:
                    webbrowser.open(address)
                return 0
        print('工位服务启动失败：'+str(error),file=sys.stderr,flush=True)
        return 1
    return 0


if __name__=='__main__':
    raise SystemExit(main())
