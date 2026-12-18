"""GUI operations reuse the physical protocol and guarded wired flasher."""
import contextlib, datetime, json, os, sqlite3, sys, traceback
from functools import partial
from pathlib import Path
import factory_tool as factory
import flash_production as flasher
import panel_settings
from factory_tool import require_mac
from panel_batch import OPERATIONS as BATCH_OPERATIONS, export_panel_ledger, load_panel_batch, run_batch
from panel_production import OPERATION as PRODUCTION_OPERATION, run_production
from panel_settings import (CAPABILITY as PANEL_SETTINGS_CAPABILITY, OPERATION as PANEL_SETTINGS_OPERATION,
                            SN_CORRECTION_OPERATION, run_settings, run_sn_correction)

VERSION='2.0.1'

MUTATIONS=('flash','flash-bin','provision','verify','lock','pairing','diagnostic-start','diagnostic-stop','test',
           SN_CORRECTION_OPERATION)

def provisioning_v2(snapshot):
 return snapshot.get('factory_api',0)>=3 and snapshot.get('identity_schema')==2 and snapshot.get('provisioning_identity_v2') is True

def require_runtime_identity(snapshot):
 identity=snapshot.get('identity') or {}
 if not provisioning_v2(snapshot) or type(snapshot.get('runtime_generation')) is not int or 'identity_pending_reboot' not in snapshot:
  raise ValueError('当前固件缺少重启复核证据，请先更新固件并重新识别')
 if (snapshot.get('identity_pending_reboot') is not False or snapshot.get('runtime_sn')!=identity.get('sn') or
     type(identity.get('generation')) is not int or identity['generation']<1 or snapshot['runtime_generation']!=identity['generation']):
  raise ValueError('身份尚未重启生效，请断电重启后重新识别并复核')

def capabilities(snapshot):
 identity=snapshot.get('identity') or {}
 return {'diagnostics':snapshot.get('model')=='CS-MB-PANEL' or bool(snapshot.get('diagnostics_enabled',snapshot.get('factory_write_enabled',False))),
         'identity_write':provisioning_v2(snapshot) and bool(snapshot.get('factory_write_enabled')) and not identity.get('locked',False),
         'pairing_write':bool(snapshot.get('pairing_identity_v1')) and bool(snapshot.get('factory_write_enabled')) and not identity.get('locked',False),
         'identity_verify':provisioning_v2(snapshot) and bool(identity),'identity_lock':bool(snapshot.get('factory_write_enabled')) and bool(identity) and not identity.get('locked',False),
         'runtime_change':snapshot.get('model')=='CS-MB-PANEL' and snapshot.get(PANEL_SETTINGS_CAPABILITY) is True}


def panel_test(report, baseline, evidence, limits, references):
 inverter=report.get('inverter') or {}; baseline=baseline or {}; evidence=evidence or {}
 values={**(report.get('measurements') or {})}
 for key in ('polls','read_errors','crc','nak','no_rx'):
  current, first=inverter.get(key),baseline.get(key)
  if type(current) is int and type(first) is int and current>=first:
   values[key]=current-first
 if values.get('polls',0)>0 and 'read_errors' in values:
  values['comm_success_percent']=100*max(0,values['polls']-values['read_errors'])/values['polls']
 checks={'flash':{'status':'PASS' if report.get('flash_bytes')==4194304 else 'FAIL'},
         'inverter_link':{'status':'PASS' if inverter.get('online') else 'FAIL'},
         'traffic':{'status':'PASS' if values.get('comm_success_percent',0)>0 else 'PENDING'}}
 for key in ('display','buzzer','led','keys'):
  status=evidence.get(key,'PENDING')
  if status not in ('PASS','FAIL','PENDING'):raise ValueError('检测观察值无效')
  checks[key]={'status':status}
 for key in set(limits)|set(references):
  if key not in checks:checks[key]=factory.evaluate(values.get(key),references.get(key),limits.get(key))
 states={check['status'] for check in checks.values()}
 return {**report,'measurements':values,'checks':checks,
         'overall':'FAIL' if 'FAIL' in states else 'PENDING' if 'PENDING' in states else 'PASS'}

def friendly_error(error,operation):
 code=getattr(error,'code','')
 if code=='WRITE_DISABLED':
  return ('当前固件未开放诊断测试。请在“固件维护”页更新到同配置 v0.6.2，再重新识别设备。身份写入权限保持不变。'
          if operation.startswith('diagnostic') or operation=='test' else
          '当前固件只允许查询身份，不能写入或锁定 SN。量产写身份需 Factory 配置；Device 补写 PIN 使用已认证串口命令，不需要改成 Factory。')
 if code=='OTA_BUSY':return '面板正在升级或执行升级校验，请保持供电，完成后重新识别。'
 if code=='ADMIN_BUSY':return '面板启动或后台服务占用配置通道，请稍后重新识别并核对参数。'
 if code=='ADMIN_NOT_READY':return '面板配置通道未就绪，尚未写入。请检查面板是否已正常启动。'
 if code=='ADMIN_RETRY':return '配置通道暂时无法使用，尚未写入。请重新识别面板。'
 if code=='WEATHER_BUSY':return '面板正在处理天气查询或恢复网络，尚未写入。请等待查询结束，重新识别面板。'
 if code=='BUS_BUSY':return '逆变器正在扫描或执行指令，请等操作结束后再写入。'
 if code=='USB_NO_MEMORY':return '面板暂时没有足够的内存处理 USB 请求，请稍后重新识别。'
 if code=='USB_REPLY_FAILED':return '面板未能生成应答，参数可能已保存。请重新识别并核对，勿重复写入。'
 if code=='BUSY':return '设备返回 BUSY，未说明具体原因。请检查升级、逆变器扫描和后台网络任务，稍后重新识别并核对参数。'
 if isinstance(error,TimeoutError):
  if operation=='inspect':return '识别超时。统一版面板请在「辅助设置 → USB 接口模式」选择「USB 调试模式」，重启后重新选择串口并识别。如刚读取芯片 MAC，请先让面板退出下载模式。'
  return '设备未在规定时间内回复。请确认已上电、选择正确的 USB 串口，并关闭其他串口工具。'
 if code=='READBACK_MISMATCH':return '设备身份与工单不一致，请检查本台 SN 和字段。'
 return str(error)

def inverter_summary(snapshot):
 data=snapshot.get('inverter')
 if not isinstance(data,dict):return '固件未提供逆变器识别数据'
 state='在线' if data.get('online') else '离线'
 mode='自动' if data.get('automatic') else '固定'
 active=data.get('active_model') or '未知'
 candidate=data.get('candidate') or '未知'
 codes=' / '.join(f'0x{data[k]:04X}' if type(data.get(k)) is int and 0<=data[k]<=65535 else '—' for k in ('id38','id39'))
 parity={0:'N',1:'E',2:'O'}.get(data.get('parity'),'?')
 return (f"{state} · {mode} · {active}\n候选 {candidate} · 0038/0039 {codes}\n"
         f"站号 {data.get('address','—')} · {data.get('baud','—')} 8{parity}1 · 读失败 {data.get('read_errors','—')}")

def default_profile():
 return {**{name:'' for name,_ in factory.FIELDS},'sn':'','product':'CSERGY','model':'CS-L10-6K2','hw_system':'UNSET',
         'hw_controller':'UNSET','hw_dsp':'','hw_bms':'','batch':'',
         'production_time':datetime.datetime.now(datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ'),
         'calibration_version':'','calibration_summary':''}

def validate_flash_model(expected_model, manifest):
 model=manifest.get('model','CS-L10-6K2')
 if model not in ('CS-L10-6K2','CS-MB-PANEL'):
  raise ValueError('固件清单缺少支持的产品型号')
 if expected_model and model!=expected_model:
  raise ValueError('固件型号与当前 USB 设备不一致')
 return model

def worker_command(job):
 if getattr(sys,'frozen',False):return [sys.executable,'--worker',str(job)]
 return [sys.executable,str(Path(__file__).with_name('factory_gui.py')),'--worker',str(job)]

def load_json(path):
 return json.loads(Path(path).read_text(encoding='utf-8-sig')) if path else {}

def execute(job,password=b'',*,client_factory=None):
 if client_factory and job['operation'] in (PANEL_SETTINGS_OPERATION,SN_CORRECTION_OPERATION):
  inspect=partial(panel_settings.inspect_panel,client_factory=client_factory)
  if job['operation']==PANEL_SETTINGS_OPERATION:
   send=partial(panel_settings.send_configuration,client_factory=client_factory)
   return run_settings(job,password,inspect=inspect,send=send,ports=tuple)
  send=partial(panel_settings.send_sn_correction,client_factory=client_factory)
  return run_sn_correction(job,inspect=inspect,send=send,ports=tuple)
 if job['operation']==PRODUCTION_OPERATION:return run_production(job,password)
 if job['operation']==PANEL_SETTINGS_OPERATION:return run_settings(job,password)
 if job['operation']==SN_CORRECTION_OPERATION:return run_sn_correction(job)
 if job['operation'] in BATCH_OPERATIONS:return run_batch(job,password)
 port=job.get('port','').strip()
 if not port:raise ValueError('请选择实际串口')
 operation=job['operation']
 allowed=('flash','flash-bin','identify-rom','inspect','live','provision','verify','lock','pairing','bms-identity','diagnostic-start','diagnostic-stop','test')
 if operation not in allowed:raise ValueError('unknown operation')
 if operation in MUTATIONS:require_mac(job.get('expected_mac'))
 if operation=='identify-rom':
  import flash_identify
  return flash_identify.identify(port)
 if operation in ('flash','flash-bin'):
  # Frozen applications cannot run "python -m esptool". Use its packaged API
  # within this separate worker process; retain original hash/backup/readback flow.
  import esptool
  def command(p,*args,baud=flasher.DEFAULT_BAUD):
   esptool.main(flasher.esptool_arguments(p,*args,baud=baud))
  if operation=='flash-bin':
   import flash_single_bin
   def bin_command(p,*args,baud=flasher.DEFAULT_BAUD):
    # Keep the application stopped between backup and preservation readback;
    # normal app boot can legitimately update NVS while these checks run.
    esptool.main(flasher.esptool_arguments(p,'--after','no_reset',*args,baud=baud))
   return flash_single_bin.execute(job,bin_command)
  previous=flasher.command;argv=sys.argv
  try:
   flasher.command=command
   sys.argv=['flash_production','--port',port,'--release',job['release'],
             '--backup-dir',job['backup_dir'],'--baud',str(job.get('baud',flasher.DEFAULT_BAUD)),
             '--expected-mac',job['expected_mac']]
   manifest_path=Path(job['release'])/'flash_manifest.json'
   if manifest_path.is_file():
    sys.argv.extend(('--model',validate_flash_model(job.get('expected_model'),load_json(manifest_path))))
   if job.get('first_install'):sys.argv.append('--first-install')
   if job.get('flash_progress'):flasher.main(progress=job['flash_progress'])
   else:flasher.main()
  finally:flasher.command=previous;sys.argv=argv
  return {'result':'OK','operation':'flash','backup_dir':job['backup_dir'],'baud':job.get('baud',flasher.DEFAULT_BAUD),
          'next_step':'烧录分段已校验；请断电重启，再查询设备与复核身份。'}
 client=(client_factory or factory.Client)(port)
 try:
  snapshot=client.request(1);caps=capabilities(snapshot)
  if operation in MUTATIONS:snapshot['mac']=require_mac(job['expected_mac'],snapshot.get('mac',''))
  if operation in ('diagnostic-start','diagnostic-stop','test') and not caps['diagnostics']:
   raise factory.FirmwareError({'result':'WRITE_DISABLED'})
  if operation in ('provision','lock') and not snapshot.get('factory_write_enabled'):
   raise factory.FirmwareError({'result':'WRITE_DISABLED'})
  if operation=='provision' and not provisioning_v2(snapshot):raise ValueError('当前固件不支持扩展工单，请更新 Factory 固件后重新识别')
  if operation=='provision' and (snapshot.get('identity') or {}).get('locked'):raise factory.FirmwareError({'result':'LOCKED'})
  if operation in ('diagnostic-start','diagnostic-stop'):
   if snapshot.get('model')=='CS-MB-PANEL':return {**snapshot,'diagnostic_active':operation=='diagnostic-start'}
   response=client.request(6,b'\2' if operation=='diagnostic-start' else b'\0')
   return {**snapshot,**response,'diagnostic_active':operation=='diagnostic-start'}
  if operation=='live':return client.request(4)
  if operation=='test':
   expected_sn=job.get('expected_sn')
   if expected_sn is not None and (not expected_sn or snapshot.get('runtime_sn')!=expected_sn):
    raise ValueError('设备当前使用的 SN 与检测工单不一致，请重新识别')
   is_panel=snapshot.get('model')=='CS-MB-PANEL'
   try:report=client.request(4)
   finally:
    if not is_panel:client.request(6,b'\0')
   actual_mac=require_mac(job['expected_mac'],report.get('mac',''))
   selected_sn=report.get('runtime_sn','')
   if (expected_sn is not None and expected_sn!=selected_sn) or snapshot.get('runtime_sn','')!=selected_sn:
    raise ValueError('检测期间设备 SN 已改变，请重新识别')
   fields=('result','flash_bytes','dsp_online','bms_online','keys','measurements','bms','calibration_write')
   evidence={key:report[key] for key in fields if key in report}
   evidence.update(mac=actual_mac,sn=selected_sn,runtime_sn=selected_sn,firmware=report.get('firmware',''))
   if is_panel:
    evidence['inverter']=report.get('inverter',{})
    return panel_test(evidence,job.get('test_baseline'),job.get('evidence'),
                      load_json(job.get('limits')),load_json(job.get('references')))
   return factory.build_test_report(evidence,load_json(job.get('limits')),
          load_json(job.get('references')),job.get('evidence'))
  if operation=='bms-identity':return factory.query_bms_identity(client)
  if operation=='inspect':return snapshot
  if operation=='pairing':
   if not caps['pairing_write']:raise factory.FirmwareError({'result':'WRITE_DISABLED'})
   import factory_pairing
   sn=(snapshot.get('identity') or {}).get('sn','')
   if sn!=snapshot.get('runtime_sn'):raise ValueError('身份SN尚未重启生效，请先重启设备')
   pin=factory_pairing.compute_pin(sn)
   result=client.request(8,factory_pairing.payload(sn,pin))
   report=client.request(1)
   require_mac(job['expected_mac'],report.get('mac',''))
   if not report.get('pairing_ready') or (report.get('identity') or {}).get('sn')!=sn or report.get('runtime_sn')!=sn:raise factory.FirmwareError({'result':'READBACK_MISMATCH'})
   return {**report, 'next_step':'扫码身份写入并读回成功。请在设备的手机连接页面扫描二维码。'}
  if operation=='lock':
   if provisioning_v2(snapshot):require_runtime_identity(snapshot)
   if snapshot.get('pairing_identity_v1') and not snapshot.get('pairing_ready'):raise ValueError('扫码 PIN 未就绪，不能锁定身份；请先写入并复核 PIN')
   identity=snapshot.get('identity') or {}
   if any(identity.get(k,'UNSET') in ('','UNSET') for k in ('hw_system','hw_controller')):
    raise ValueError('硬件版本未确定，不能锁定身份')
   if not identity.get('calibration_summary'):raise ValueError('没有校准/测试报告引用，不能锁定身份')
   return client.request(3)
  profile=job['profile']
  with contextlib.closing(sqlite3.connect(job['registry'])) as db:
   if operation=='provision':
    attached=snapshot.get('model')
    if attached and profile.get('model')!=attached:raise ValueError('工单产品型号与当前 USB 设备不一致')
    payload=factory.record(profile,snapshot['mac'],schema=2)
    factory.reserve_identity(db,profile['sn'],snapshot['mac'])
    report=client.request(2,payload);require_mac(job['expected_mac'],report.get('mac',''));factory.verify(profile,report)
    db.execute('UPDATE devices SET status=? WHERE sn=?',('written_waiting_reboot',profile['sn']));db.commit()
    report['next_step']='身份写入并读回成功。请断电重启后执行复核；这不等于量产验收通过。'
    return report
   require_runtime_identity(snapshot);factory.verify(profile,snapshot)
   factory.reserve_identity(db,profile['sn'],snapshot['mac'])
   db.execute('UPDATE devices SET status=? WHERE sn=? AND mac=?',('readback_verified',profile['sn'],snapshot['mac']));db.commit()
   return snapshot
 finally:client.close()

def read_batch_password():
 if sys.stdin is not None:return sys.stdin.buffer.read(65)
 if os.name!='nt':return b''
 # A windowed PyInstaller process can have an inherited input pipe even
 # when Python omits sys.stdin because there is no console.
 import ctypes, msvcrt
 from ctypes import wintypes
 standard_handle=ctypes.windll.kernel32.GetStdHandle
 standard_handle.argtypes=[wintypes.DWORD];standard_handle.restype=wintypes.HANDLE
 handle=standard_handle(-10)
 if not handle or handle==ctypes.c_void_p(-1).value:return b''
 with os.fdopen(msvcrt.open_osfhandle(handle,os.O_RDONLY|os.O_BINARY),'rb') as pipe:
  return pipe.read(65)

def worker_main(path):
 job=load_json(path)
 with open(job['log'],'w',encoding='utf-8',buffering=1) as log, contextlib.redirect_stdout(log), contextlib.redirect_stderr(log):
  try:
   print('操作:',job['operation'],'串口:',job.get('port') or job.get('ports'),flush=True)
   password=read_batch_password() if job['operation'] in ('panel-batch-write',PRODUCTION_OPERATION,PANEL_SETTINGS_OPERATION) else b''
   report=execute(job,password)
   report['port']=job.get('port','');report['operation']=job['operation']
   report['captured_at']=datetime.datetime.now(datetime.timezone.utc).isoformat()
   if job['operation'] in ('test',PANEL_SETTINGS_OPERATION) and job.get('expected_sn'):
    try:
     from factory_station import Station
     station=Station(job['registry']);sn=job['expected_sn'];mac=job['expected_mac'];operator=job.get('operator','')
     if job['operation']=='test':
      report['station_test_id']=station.record_test(sn,mac,report,job['test_purpose'],operator,job.get('test_fault') or None)
     elif report.get('changed'):
      station.record_runtime_change(sn,mac,report['before'],report['after'],operator)
    except Exception as error:
     report.update(result='ERROR',message='设备操作结果已保留，工位入库失败：'+str(error))
   factory.save(job['output'],report)
   print(json.dumps(report,ensure_ascii=False,indent=2),flush=True)
   return int(report.get('result')=='ERROR')
  except BaseException as error:
   traceback.print_exc()
   factory.save(job['output'],{'result':'ERROR','message':friendly_error(error,job['operation']),
                             'code':getattr(error,'code','ERROR'),'operation':job['operation']})
   return 1
