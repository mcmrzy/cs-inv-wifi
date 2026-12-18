import sys, unittest, tempfile, json, hashlib
from pathlib import Path
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
import factory_gui_backend as b
from factory_servers import validate_servers
from panel_settings import run_settings, run_sn_correction

class FakeClient:
 calls=[]
 fail=False
 closed=False
 def __init__(self,port):assert port=='SIMULATED'
 def request(self,command,payload=b'',timeout=8):
  self.calls.append((command,payload))
  if command==4:
   if self.fail:raise TimeoutError('lost reply')
   return {'result':'OK','mac':'02:03:04:05:06:07','flash_bytes':4194304,'dsp_online':True,'bms_online':True,'keys':63,'measurements':{'battery_v':48},'calibration_write':'unsupported'}
  return {'result':'OK','mac':'02:03:04:05:06:07','factory_write_enabled':True,'factory_api':3,'identity_schema':2,'provisioning_identity_v2':True}
 def close(self):type(self).closed=True

class Test(unittest.TestCase):
 def setUp(self):FakeClient.calls=[];FakeClient.fail=FakeClient.closed=False
 def test_busy_message_does_not_infer_ota(self):
  for code,detail in [('BUSY','未说明'),('ADMIN_BUSY','配置通道'),('BUS_BUSY','扫描'),
                      ('USB_NO_MEMORY','内存'),('USB_REPLY_FAILED','可能已保存'),('OTA_BUSY','正在升级')]:
   message=b.friendly_error(b.factory.FirmwareError({'result':code}),'panel-settings')
   self.assertIn(detail,message)
   if code!='OTA_BUSY':self.assertNotIn('正在升级',message)
  self.assertIn('USB 调试模式',b.friendly_error(TimeoutError(),'inspect'))
 def test_usb_network_busy_requires_unchanged_readback_before_retry(self):
  sn='H1ZZX00139000000';mac='02:03:04:05:06:07'
  before={'panel_runtime_config_v3':True,'panel_server_config_v1':True,'panel_usb_config_v1':True,
          'firmware':'0.6.38-modbus-unified','elf_sha256':'a'*64,'boot_session':1,
          'mac':mac,'saved_sn':sn,'runtime_sn':sn,'model':'CS-MB-PANEL','identity_pending_reboot':False,
          'inverter':{'configured_profile':7,'baud':9600},'led_brightness':20,
          'server_settings':{'mqtt_host':'old.example.com','mqtt_port':8883}}
  requested={'mqtt_host':'new.example.com','mqtt_port':8883,'led_brightness':20,'baud':9600}
  job={'expected_mac':mac,'expected_sn':sn,'port':'COM1','settings':requested,'usb_no_password':True}
  after={**before,'boot_session':2,'server_settings':{'mqtt_host':requested['mqtt_host'],'mqtt_port':8883}}
  def run(code,readbacks):
   calls.clear()
   replies=iter(readbacks)
   def inspect(port):
    result=next(replies)
    if isinstance(result,Exception):raise result
    return result
   def send(port,address,serial,profile,values,password,command):
    calls.append(values)
    if len(calls)==1:
     if isinstance(code,Exception):raise code
     raise b.factory.FirmwareError({'result':code})
    return dict(mac=address,saved_sn=serial,configured_profile=profile,boot_session=1)
   with patch('panel_settings.time.sleep'):
    return run_settings(job,b'',inspect=inspect,send=send,ports=lambda:[])
  calls=[]
  for code in ('BUSY','ADMIN_BUSY','ADMIN_RETRY','ADMIN_NOT_READY','WEATHER_BUSY','BUS_BUSY','USB_NO_MEMORY'):
   result=run(code,[b.factory.FirmwareError({'result':'BUSY'}),before,before,after])
   self.assertTrue(result['changed'])
   self.assertEqual(calls,[{'mqtt_host':requested['mqtt_host'],'firmware':before['firmware'],'restart':True}]*2)
  for code in ('OTA_BUSY','USB_REPLY_FAILED','LOCKED'):
   with self.assertRaises(b.factory.FirmwareError):run(code,[before])
   self.assertEqual(len(calls),1)
  for changed in (after,{**before,'boot_session':7},{**before,'mac':'02:03:04:05:06:09'},
                  {**before,'server_settings':after['server_settings']},{**before,'elf_sha256':'b'*64}):
   with self.assertRaises((ValueError,RuntimeError)):run('BUSY',[before,changed])
   self.assertEqual(len(calls),1)
  self.assertTrue(run(TimeoutError(),[before,after])['changed'])
  self.assertEqual(len(calls),1)
  self.assertFalse(run('BUSY',[after])['changed'])
  self.assertFalse(calls)
  requested['led_brightness']=33
  with self.assertRaises(b.factory.FirmwareError):run('BUSY',[before])
  self.assertEqual(len(calls),1)
 def test_missing_port_never_opens_device(self):
  with patch.object(b.factory,'Client') as c:
   with self.assertRaises(ValueError):b.execute({'operation':'inspect','port':''})
   c.assert_not_called()
 def test_server_form_and_verified_runtime_write(self):
  for invalid in ({'mqtt_host':'mqtts://broker.example.com'}, {'mqtt_port':65536},
                  {'ota_origin':'https://ota.example.com/path'}, {'weather_city_url':'http://weather.example.com'}):
   with self.assertRaises(ValueError):validate_servers(invalid)
  sn='H1ZZX00139000000';mac='02:03:04:05:06:07'
  settings={'mqtt_host':'broker.example.com','weather_city_url':'https://weather.example.com/city',
            'ota_origin':'https://ota.example.com'}
  before={'panel_runtime_config_v3':True,'panel_server_config_v1':True,'firmware':'v1','elf_sha256':'a'*64,
          'boot_session':1,'mac':mac,'saved_sn':sn,'runtime_sn':sn,'model':'CS-MB-PANEL',
          'identity_pending_reboot':False,'inverter':{'configured_profile':7},'server_settings':{k:'' for k in settings}}
  after={**before,'boot_session':2,'server_settings':settings}
  responses=iter((before,after));sent=[]
  def send(port,address,serial,profile,values,password):
   sent.append(values)
   return dict(mac=address,saved_sn=serial,configured_profile=profile,boot_session=1)
  report=run_settings({'expected_mac':mac,'expected_sn':sn,'port':'COM1','settings':settings},b'secret',
                      inspect=lambda _:next(responses),send=send,ports=lambda:[])
  self.assertEqual(sent[0],{**settings,'firmware':'v1','restart':True})
  self.assertEqual({k:report['after'][k] for k in settings},settings)
 def test_web_runtime_requires_passwordless_capability_before_writing(self):
  sn='H1ZZX00139000000';mac='02:03:04:05:06:07'
  job={'expected_mac':mac,'expected_sn':sn,'port':'COM1','settings':{'led_brightness':50},'usb_no_password':True}
  before={'panel_runtime_config_v3':True,'firmware':'v1','elf_sha256':'a'*64,'boot_session':1,
          'mac':mac,'saved_sn':sn,'runtime_sn':sn,'model':'CS-MB-PANEL','identity_pending_reboot':False,
          'inverter':{'configured_profile':7},'led_brightness':20}
  with patch('panel_settings.send_configuration') as no_write:
   with self.assertRaisesRegex(ValueError,'免密码配置'):
    run_settings(job,b'',inspect=lambda _:before,send=no_write)
   no_write.assert_not_called()
  before['panel_usb_config_v1']=True
  after={**before,'boot_session':2,'led_brightness':50}
  responses=iter((before,after));sent=[]
  def send(port,address,serial,profile,values,password,command):
   sent.append((command,password,values))
   return dict(mac=address,saved_sn=serial,configured_profile=profile,boot_session=1)
  report=run_settings(job,b'',inspect=lambda _:next(responses),send=send,ports=lambda:[])
  self.assertEqual(report['after']['led_brightness'],50)
  self.assertEqual(sent,[(24,b'',{'led_brightness':50,'firmware':'v1','restart':True})])
 def test_sn_correction_requires_capability_ack_and_new_identity_readback(self):
  old='H1ZZP0013C00001K';new='H1DEA0012A00089M';mac='02:03:04:05:06:07'
  before={'panel_runtime_config_v3':True,'panel_usb_config_v1':True,
          'panel_usb_sn_correction_v1':True,'firmware':'v1','elf_sha256':'a'*64,
          'boot_session':1,'mac':mac,'saved_sn':old,'runtime_sn':old,'model':'CS-MB-PANEL',
          'identity_pending_reboot':False,'inverter':{'configured_profile':7}}
  after={**before,'boot_session':2,'saved_sn':new,'runtime_sn':new}
  responses=iter((before,after));sent=[]
  def send(port,address,previous,target):
   sent.append((port,address,previous,target))
   return {'mac':address,'previous_sn':previous,'saved_sn':target,'boot_session':1}
  report=run_sn_correction({'expected_mac':mac,'expected_sn':old,'target_sn':new,'port':'COM1'},
                           inspect=lambda _:next(responses),send=send,ports=lambda:[])
  self.assertEqual(sent,[('COM1',mac,old,new)])
  self.assertEqual((report['verified_sn'],report['verified_mac']),(new,mac))
  with self.assertRaisesRegex(ValueError,'不支持 USB 更正 SN'):
   run_sn_correction({'expected_mac':mac,'expected_sn':old,'target_sn':new,'port':'COM1'},
                     inspect=lambda _:{**before,'panel_usb_sn_correction_v1':False},
                     send=lambda *_:self.fail('must not write'))
 def test_panel_test_preserves_manual_pending_and_uses_poll_delta(self):
  manual={name:'PASS' for name in ('display','buzzer','led','keys')}
  baseline={'polls':100,'read_errors':2}
  reply={'flash_bytes':4194304,'inverter':{'online':True,'polls':110,'read_errors':3}}
  self.assertEqual(b.panel_test(reply,baseline,manual,{}, {})['measurements']['comm_success_percent'],90)
  self.assertEqual(b.panel_test(reply,baseline,manual,{}, {})['overall'],'PASS')
  self.assertEqual(b.panel_test(reply,baseline,{**manual,'led':'PENDING'},{},{})['overall'],'PENDING')
 def test_test_report_never_fabricates_acceptance(self):
  with patch.object(b.factory,'Client',FakeClient):
   r=b.execute({'operation':'test','port':'SIMULATED','expected_mac':'02:03:04:05:06:07','evidence':{'display':'PASS','buzzer':'FAIL'}})
  self.assertEqual(r['overall'],'FAIL');self.assertEqual(r['checks']['calibration_write']['status'],'PENDING')
  self.assertEqual(FakeClient.calls[-1],(6,b'\0'));self.assertTrue(FakeClient.closed)
 def test_test_failure_stops_diagnostics_and_closes(self):
  FakeClient.fail=True
  with patch.object(b.factory,'Client',FakeClient):
   with self.assertRaises(TimeoutError):b.execute({'operation':'test','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
  self.assertEqual(FakeClient.calls[-1],(6,b'\0'));self.assertTrue(FakeClient.closed)
 def test_profile_requires_real_sn(self):
  p=b.default_profile();self.assertEqual(p['sn'],'');self.assertEqual(p['model'],'CS-L10-6K2')
  with self.assertRaises(ValueError):b.factory.record(p,'02:03:04:05:06:07')
 def test_worker_command_handles_frozen_executable(self):
  with patch.object(sys,'frozen',True,create=True),patch.object(sys,'executable','C:/工位/工具.exe'):
   self.assertEqual(b.worker_command(Path('C:/工位/job.json')),['C:/工位/工具.exe','--worker',str(Path('C:/工位/job.json'))])
 def test_panel_summary_keeps_usb_identity_separate(self):
  report={'model':'CS-MB-PANEL','inverter':{'online':True,'automatic':True,'active_model':'3KU',
   'candidate':'3KU','id38':0,'id39':0x50,'address':1,'baud':9600,'parity':0,'read_errors':4}}
  self.assertIn('自动 · 3KU',b.inverter_summary(report))
  self.assertIn('0x0000 / 0x0050',b.inverter_summary(report))
  self.assertIn('9600 8N1',b.inverter_summary(report))
  self.assertIn('固件未提供',b.inverter_summary({'model':'CS-MB-PANEL'}))
 def test_manifest_must_match_usb_product(self):
  self.assertEqual(b.validate_flash_model('CS-MB-PANEL',{'model':'CS-MB-PANEL'}),'CS-MB-PANEL')
  with self.assertRaisesRegex(ValueError,'固件型号与当前 USB 设备不一致'):
   b.validate_flash_model('CS-MB-PANEL',{'model':'CS-L10-6K2'})
 def test_flash_hash_failure_before_packaged_esptool_access(self):
  with tempfile.TemporaryDirectory() as folder:
   root=Path(folder);hashes={}
   for name in ('app.bin','bootloader.bin','partition-table.bin','ota_data_initial.bin'):
    (root/name).write_bytes(b'test');hashes[name]=hashlib.sha256(b'test').hexdigest()
   hashes['app.bin']='0'*64
   (root/'flash_manifest.json').write_text(json.dumps({'sha256':hashes}),encoding='utf-8')
   with patch('esptool.main') as main:
    with self.assertRaisesRegex(RuntimeError,'hash mismatch'):
     b.execute({'operation':'flash','port':'SIMULATED','expected_mac':'02:03:04:05:06:07','release':str(root),'backup_dir':str(root/'backups')})
    main.assert_not_called()
 def test_provision_uses_device_mac_and_saves_readback_state(self):
  profile={**b.default_profile(),'sn':'H1ZZX00139000000','batch':'BATCH1'}
  class Writer(FakeClient):
   def request(self,command,payload=b'',timeout=8):
    self.calls.append((command,payload))
    if command==2:
     self.assert_wire=payload
     return {'result':'OK','mac':'02:03:04:05:06:07','identity':profile.copy()}
    return {'result':'OK','mac':'02:03:04:05:06:07','factory_write_enabled':True,'factory_api':3,'identity_schema':2,'provisioning_identity_v2':True}
  with tempfile.TemporaryDirectory() as folder,patch.object(b.factory,'Client',Writer):
   registry=str(Path(folder)/'registry.db')
   r=b.execute({'operation':'provision','port':'SIMULATED','expected_mac':'02:03:04:05:06:07','profile':profile,'registry':registry})
   self.assertIn('断电重启',r['next_step'])
   with b.contextlib.closing(b.sqlite3.connect(registry)) as db:
    self.assertEqual(db.execute('SELECT sn,mac,status FROM devices').fetchone(),('H1ZZX00139000000','02:03:04:05:06:07','written_waiting_reboot'))
 def test_old_device_diagnostic_preflight_never_sends_command6(self):
  class OldDevice(FakeClient):
   def request(self,command,payload=b'',timeout=8):
    self.calls.append((command,payload));return {'result':'OK','mac':'02:03:04:05:06:07','factory_write_enabled':False,'firmware_profile':'device'}
  with patch.object(b.factory,'Client',OldDevice):
   with self.assertRaises(b.factory.FirmwareError) as error:b.execute({'operation':'diagnostic-start','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
  self.assertEqual(FakeClient.calls,[(1,b'')]);self.assertIn('v0.6.2',b.friendly_error(error.exception,'diagnostic-start'))
  self.assertTrue(OldDevice.closed)
 def test_new_device_diagnostics_do_not_unlock_identity(self):
  caps=b.capabilities({'factory_write_enabled':False,'diagnostics_enabled':True,'firmware_profile':'device'})
  self.assertTrue(caps['diagnostics']);self.assertFalse(caps['identity_write'])
 def test_packaged_esptool_uses_selected_baud_and_default_two_megabaud(self):
  for selected in (None,921600):
   job={'operation':'flash','port':'SIMULATED','expected_mac':'02:03:04:05:06:07','release':'unused','backup_dir':'unused'}
   if selected:job['baud']=selected
   def simulated_flash():
    baud=int(sys.argv[sys.argv.index('--baud')+1])
    b.flasher.command('SIMULATED','read_flash','0','32','unused.bin',baud=baud)
   with patch.object(b.flasher,'main',simulated_flash),patch('esptool.main') as main:
    report=b.execute(job)
   args=main.call_args.args[0]
   self.assertEqual(args[args.index('--baud')+1],str(selected or 2000000))
   self.assertEqual(report['baud'],selected or 2000000)
 def test_bin_flash_keeps_application_stopped_during_preservation_checks(self):
  import flash_single_bin
  def simulated(job,command):
   command('SIMULATED','read_flash','0','32','unused.bin',baud=2000000)
   return {'result':'OK'}
  with patch.object(flash_single_bin,'execute',simulated),patch('esptool.main') as main:
   b.execute({'operation':'flash-bin','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
  args=main.call_args.args[0]
  self.assertEqual(args[args.index('--after')+1],'no_reset')
  self.assertEqual(args[args.index('--baud')+1],'2000000')
class PairingBackendTests(unittest.TestCase):
 def setUp(self):FakeClient.calls=[];FakeClient.fail=False;FakeClient.closed=False
 def snapshot(self,**extra):return {'result':'OK','mac':'02:03:04:05:06:07','pairing_identity_v1':True,'factory_write_enabled':True,'runtime_sn':'H1ZZX00139000000','pairing_ready':True,'identity':{'sn':'H1ZZX00139000000','hw_system':'1.0','hw_controller':'1.0','calibration_summary':'report'},**extra}
 def test_pairing_sequence_and_readback(self):
  initial=self.snapshot(pairing_ready=False);readback=self.snapshot();owner=self
  class PairClient(FakeClient):
   def request(self,command,payload=b'',timeout=8):
    self.calls.append((command,payload))
    if command==8:return {'result':'OK'}
    return initial if len(self.calls)==1 else readback
  with patch.object(b.factory,'Client',PairClient),patch.dict('os.environ',{'PRODUCT_SECRET':'unit-test-only'}):
   report=b.execute({'operation':'pairing','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
  self.assertTrue(report['pairing_ready']);self.assertEqual([c for c,p in FakeClient.calls],[1,8,1]);self.assertEqual(len(FakeClient.calls[1][1]),23)
 def test_old_capability_no_write(self):
  class OldClient(FakeClient):
   def request(self,command,payload=b'',timeout=8):self.calls.append((command,payload));return {'result':'OK','mac':'02:03:04:05:06:07','factory_write_enabled':True}
  with patch.object(b.factory,'Client',OldClient):
   with self.assertRaises(b.factory.FirmwareError):b.execute({'operation':'pairing','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
  self.assertEqual(FakeClient.calls,[(1,b'')])
 def test_missing_secret_and_reboot_guard(self):
  for snap in (self.snapshot(),self.snapshot(runtime_sn='H1ZZX0013900001P')):
   class Client(FakeClient):
    def request(self,command,payload=b'',timeout=8):self.calls.append((command,payload));return snap
   FakeClient.calls=[]
   with patch.object(b.factory,'Client',Client),patch.dict('os.environ',{},clear=True):
    with self.assertRaises(ValueError):b.execute({'operation':'pairing','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
   self.assertEqual(FakeClient.calls,[(1,b'')])
 def test_partial_pairing_readback_rejected(self):
  for final in (self.snapshot(pairing_ready=False),self.snapshot(runtime_sn='H1ZZX0013900001P')):
   initial=self.snapshot(pairing_ready=False)
   class Client(FakeClient):
    def request(self,command,payload=b'',timeout=8):
     self.calls.append((command,payload));return {'result':'OK'} if command==8 else initial if len(self.calls)==1 else final
   FakeClient.calls=[]
   with patch.object(b.factory,'Client',Client),patch.dict('os.environ',{'PRODUCT_SECRET':'unit-test-only'}):
    with self.assertRaises(b.factory.FirmwareError):b.execute({'operation':'pairing','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
 def test_new_lock_requires_pairing_ready_old_compatible(self):
  for supports,writes in ((True,False),(False,True)):
   snap=self.snapshot(pairing_ready=False,pairing_identity_v1=supports)
   class Client(FakeClient):
    def request(self,command,payload=b'',timeout=8):self.calls.append((command,payload));return snap
   FakeClient.calls=[]
   with patch.object(b.factory,'Client',Client):
    if supports:
     with self.assertRaises(ValueError):b.execute({'operation':'lock','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
    else:b.execute({'operation':'lock','port':'SIMULATED','expected_mac':'02:03:04:05:06:07'})
   self.assertEqual(any(c==3 for c,p in FakeClient.calls),writes)
if __name__=='__main__':unittest.main()
