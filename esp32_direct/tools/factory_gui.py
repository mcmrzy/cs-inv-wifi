"""CSERGY Windows workstation GUI. Serial actions run in isolated workers."""
import argparse, codecs, datetime, json, os, sqlite3, subprocess, sys
from pathlib import Path
import factory_gui_backend as backend
import factory_discovery
from factory_production_sn import generate_production_rows, generate_structured_rows, load_production_rows
from factory_servers import SERVER_FIELDS
from factory_station import Station

def application_dir():
 return Path(sys.executable).parent if getattr(sys,'frozen',False) else Path(__file__).resolve().parents[1]/'release'

def station_location_file():
 return Path(os.environ.get('LOCALAPPDATA') or Path.home()/'AppData'/'Local')/'CSERGY'/'FactoryTool'/'workstation.json'

def remembered_station_directory(path):
 try:
  remembered=backend.load_json(path).get('data_dir')
  if isinstance(remembered,str) and Path(remembered).is_absolute() and Path(remembered).is_dir():return Path(remembered)
 except (OSError,ValueError,AttributeError):pass
 return application_dir()/'工位数据'

FIELD_LABELS={'sn':'设备 SN','product':'品牌','model':'产品型号','hw_system':'整机硬件版本',
 'hw_controller':'控制板硬件版本','hw_dsp':'DSP 硬件版本','hw_bms':'BMS 硬件版本',
 'batch':'生产批次','production_time':'生产时间（UTC）','calibration_version':'校准版本',
 'calibration_summary':'校准 / 测试报告引用'}
for role,label in [('controller','主控板'),('dsp','DSP 板'),('bms','BMS 板'),('power','功率板')]:
 FIELD_LABELS.update({role+'_type':label+'类型',role+'_code':label+'型号 / 编号',role+'_sn':label+' SN'})
FIELD_LABELS.update(hw_power='功率板硬件版本',work_order='生产工单号',station_id='生产工位编号')
STATUS={'PASS':'通过','FAIL':'失败','PENDING':'待验证'}
PRODUCTION_INHERITED = {
 **dict.fromkeys(('hardware_code','hw_controller','hw_system','hw_dsp','hw_bms','inverter_version',
                  'work_order','station_id','operator'),'待填写'),
 'expected_firmware':'随所选固件读取', 'remarks':'无',
 **dict.fromkeys(SERVER_FIELDS,'固件默认'), 'ota_origin':'跟随升级清单',
}

class App:
 production_inherited=PRODUCTION_INHERITED
 def init_production_memory(self):
  self.production_memory_vars={**self.production_fields,
      **{f'sn.{key}':var for key,var in self.production_sn_fields.items()},
      'source':self.production_source,'serial_file':self.production_serial_file,
      'first_sn':self.production_first_sn,'count':self.production_count,'firmware':self.production_firmware,
      'firmware_kind':self.production_firmware_kind,'layout':self.production_layout,
      'first_install':self.production_first_install}
  self.production_initial_values={key:var.get() for key,var in self.production_memory_vars.items()}
  self.production_memory_timer=None;self.production_memory_dirty=False
  self.production_memory_loading=False
  self.load_production_memory()
  for var in self.production_memory_vars.values():var.trace_add('write',self.schedule_production_memory)

 def load_production_memory(self):
  self.production_memory_path=Path(self.data.get()).resolve()/'factory_sn.sqlite3'
  self.production_memory_dirty=False
  try:values=Station(self.production_memory_path).production_preferences()
  except (OSError,ValueError,RuntimeError,sqlite3.Error) as error:
   self.production_status.set(f'读取工位上次设置失败：{error}');values={}
  self.production_memory_loading=True
  try:
   for key,var in self.production_memory_vars.items():
    default=self.production_initial_values[key];saved=values.get(key,default)
    var.set(saved if type(saved) is type(default) else default)
  finally:self.production_memory_loading=False

 def schedule_production_memory(self,*_):
  if self.production_memory_loading:return
  self.production_sn_preview.set('')
  self.production_memory_dirty=True
  if self.production_memory_timer is not None:self.root.after_cancel(self.production_memory_timer)
  self.production_memory_timer=self.root.after(300,self.flush_production_memory)

 def flush_production_memory(self):
  if self.production_memory_timer is not None:
   self.root.after_cancel(self.production_memory_timer);self.production_memory_timer=None
  if not self.production_memory_dirty:return
  try:
   Station(self.production_memory_path).save_production_preferences({key:var.get() for key,var in self.production_memory_vars.items()})
   self.production_memory_dirty=False
  except (OSError,ValueError,RuntimeError,sqlite3.Error) as error:
   self.production_status.set(f'保存工位上次设置失败：{error}')

 def reset_production_memory(self):
  for key,var in self.production_memory_vars.items():var.set(self.production_initial_values[key])
  self.flush_production_memory();self.production_status.set('已恢复生产表单默认值')

 def job_station(self,job):return Station(job['registry'])

 def station_updated(self):
  if hasattr(self,'refresh_station_view'):self.refresh_station_view()

 def start_runtime_change(self,changes,password,operator=''):
  if self.process or self.diag_active:raise ValueError('请先结束当前设备操作')
  from panel_batch import PROFILE_NAMES
  from panel_settings import require_password, require_runtime_snapshot, require_sn
  if not self.snapshot or self.peer_port!=self.port.get():raise ValueError('请先识别要修改的设备')
  snapshot=self.snapshot;mac=backend.require_mac(snapshot.get('mac'))
  require_runtime_snapshot(snapshot,mac)
  sn=require_sn(snapshot.get('runtime_sn'))
  if snapshot.get('saved_sn')!=sn or snapshot.get('identity_pending_reboot') is not False:
   raise ValueError('请确认设备 SN 已保存并生效')
  try:password=password.encode('ascii')
  except UnicodeError as error:raise ValueError('请输入有效的设备管理员密码') from error
  require_password(password)
  changes=dict(changes);profile=changes.pop('profile',None)
  data=Path(self.data.get()).resolve();folder=data/'reports';folder.mkdir(parents=True,exist_ok=True)
  stem=folder/f'{datetime.datetime.now():%Y%m%d_%H%M%S_%f}_panel-settings'
  job={'operation':'panel-settings','port':self.port.get(),'expected_mac':mac,'expected_sn':sn,
       'registry':str(data/'factory_sn.sqlite3'),'settings':changes,'model':PROFILE_NAMES.get(profile,''),
       'operator':operator,'log':str(stem.with_suffix('.log')),'output':str(stem.with_suffix('.json'))}
  self.job_station(job).attach(sn,mac,snapshot.get('model',''))
  path=stem.with_suffix('.job.json');backend.factory.save(path,job)
  self.launch_password_job(job,path,password)
  self.status.set('正在写入设备运行参数，完成后自动重启复核')
  self.progress.start();self.update_gates()

 def launch_password_job(self,job,path,password):
  kwargs={'creationflags':subprocess.CREATE_NO_WINDOW} if os.name=='nt' else {}
  self.process=subprocess.Popen(backend.worker_command(path),stdin=subprocess.PIPE,**kwargs)
  self.job=job
  try:
   with self.process.stdin as pipe:pipe.write(password)
  except BrokenPipeError:pass
  self.log_offset=0;self.decoder=codecs.getincrementaldecoder('utf-8')(errors='replace')

 def invalidate_snapshot(self,reason='设备已更换，请重新识别',clear_profile=True):
  self.snapshot=None;self.peer_port='';self.last_report=None
  for var in self.stats.values():var.set('等待识别')
  self.measure.set('尚未读取测量数据');self.cap_hint.set(reason)
  for var in self.evidence.values():var.set('待验证')
  for i,label in enumerate(self.key_labels):label.configure(text=KEY_NAMES[i]+'  待按',text_color='#1267b9')
  self.device_text.configure(state='normal');self.device_text.delete('1.0','end');self.device_text.configure(state='disabled')
  self.test_tree.delete(*self.test_tree.get_children());self.update_gates()
  if clear_profile:
   defaults=backend.default_profile()
   for name,var in self.fields.items():var.set(defaults[name])

 def selected_port_changed(self,*_):
  if self.diag_active and self.port.get()!=self.diag_port and self.diag_port in self.inventory.devices:
   self.port.set(self.diag_port);self.status.set('请先结束本台设备诊断，再选择其他串口');return
  if self.peer_port and self.peer_port!=self.port.get():self.invalidate_snapshot()
  self.update_gates()

 def refresh_ports(self):
  from serial.tools import list_ports
  try:change=self.inventory.update(list_ports.comports(),self.port.get(),busy=bool(self.process or self.diag_active))
  except Exception as error:
   self.port_hint.set('USB 枚举失败：'+str(error));return
  ports=change['ports'];values=[p.device for p in ports];self.ports.configure(values=values)
  if self.diag_port in change['invalidated']:self.diag_active=False;self.diag_port=''
  if self.peer_port in change['invalidated'] or (self.process and self.job and self.job.get('port') in change['invalidated']):
   self.invalidate_snapshot('设备已移除或 USB 标识发生变化，请重新识别')
  if self.port.get() not in values:self.port.set('')
  hint='发现多台 ESP32，请选择串口并点击识别。' if change['multiple'] else ''
  self.port_hint.set(hint+'；'.join(f'{p.device} · {p.description}' for p in ports) if ports else '未发现串口，连接 USB 后将自动识别')
  self.update_gates()
  if change['inspect']:
   self.port.set(change['inspect']);self.run('inspect',automatic=True)

 def choose_directory(self,var):
  path=self.dialog.askdirectory();
  if path:var.set(path)

 def choose_station_directory(self):
  path=self.dialog.askdirectory(initialdir=self.data.get())
  if not path:return
  self.data.set(path)
  location=getattr(self,'location_file',None)
  if location:
   try:backend.factory.save(location,{'data_dir':str(Path(path).resolve())})
   except OSError as error:self.message.showerror('无法记住工位目录',str(error))
 def choose_json(self,var):
  path=self.dialog.askopenfilename(filetypes=[('JSON 文件','*.json')]);
  if path:var.set(path)
 def choose_release(self):
  self.choose_directory(self.release);self.describe_release()
 def bundled_firmware_dir(self):return application_dir()/'firmware'
 def select_bundled(self):
  folder=self.bundled_firmware_dir()/self.profile.get()
  if folder.is_dir():self.release.set(str(folder));self.describe_release()
 def describe_release(self):
  try:
   m=backend.load_json(Path(self.release.get())/'flash_manifest.json')
   self.firmware_info.set(f"型号：{m['model']}     版本：{m['version']}     配置：{m['profile']}")
  except Exception as error:self.firmware_info.set('固件目录不可用：'+str(error))
 def current_profile(self):return {k:v.get().strip() for k,v in self.fields.items()}
 def import_profile(self):
  path=self.dialog.askopenfilename(filetypes=[('JSON 工单','*.json')])
  if not path:return
  try:
   profile=backend.load_json(path)
   for k,v in self.fields.items():v.set(profile.get(k,''))
  except Exception as error:self.message.showerror('工单读取失败',str(error))
 def save_profile(self):
  path=self.dialog.asksaveasfilename(defaultextension='.json',filetypes=[('JSON 工单','*.json')])
  if path:
   try:backend.factory.save(path,self.current_profile())
   except Exception as error:self.message.showerror('工单保存失败',str(error))
 def load_snapshot(self):
  identity=(self.snapshot or {}).get('identity')
  if not identity:self.message.showinfo('尚无身份','请先查询已写入 factory 身份的设备。');return
  for k,v in self.fields.items():v.set(identity.get(k,''))
 def open_data(self):
  try:
   folder=Path(self.data.get()).resolve();folder.mkdir(parents=True,exist_ok=True);os.startfile(folder)
  except Exception as error:self.message.showerror('目录打开失败',str(error))
 def export_report(self):
  if not self.last_report:self.message.showinfo('尚无结果','请先查询设备或采集报告。');return
  path=self.dialog.asksaveasfilename(defaultextension='.json',filetypes=[('JSON 报告','*.json')])
  if path:
   try:backend.factory.save(path,self.last_report)
   except Exception as error:self.message.showerror('报告保存失败',str(error))

 def flash(self):
  self.describe_release()
  self.run('flash')

 def choose_batch_csv(self):
  path=self.dialog.askopenfilename(filetypes=[('批量工单 CSV','*.csv')])
  if path:self.batch_csv.set(path)

 def choose_production_serials(self):
  path=self.dialog.askopenfilename(filetypes=[('SN 工单','*.csv *.txt'),('所有文件','*.*')])
  if path:self.production_serial_file.set(path);self.production_source.set('导入 SN')

 def choose_production_firmware(self,kind):
  if kind=='固件目录':path=self.dialog.askdirectory()
  else:path=self.dialog.askopenfilename(filetypes=[('ESP32 固件','*.bin')])
  if path:self.production_firmware.set(path);self.production_firmware_kind.set(kind)

 def portable_production_values(self,values):
  from factory_servers import SERVER_FIELDS, validate_servers
  from panel_batch import PROFILE_NAMES
  if not isinstance(values,dict) or values.keys()-self.production_fields.keys():
   raise ValueError('配置单包含未知字段')
  clean={}
  for key,value in values.items():
   if type(value) not in (str,int) or len(str(value))>500:
    raise ValueError(f'配置项 {key} 格式无效')
   text=str(value).strip()
   clean[key]='' if text==PRODUCTION_INHERITED.get(key) else text
  clean.update({key:str(value) for key,value in validate_servers(
      {key:clean[key] for key in SERVER_FIELDS if clean.get(key)}).items()})
  for key,options in (('model',PROFILE_NAMES.values()),('uart_wiring',self.production_wiring),('parity',self.production_parities)):
   if key in clean and clean[key] not in options:raise ValueError(f'配置项 {key} 超出允许范围')
  return clean

 def export_production_config(self):
  path=self.dialog.asksaveasfilename(defaultextension='.json',initialfile='面板配置单.json',filetypes=[('配置单','*.json')])
  if not path:return
  try:
   values=self.portable_production_values({key:var.get() for key,var in self.production_fields.items()})
   backend.factory.save(path,{'format':'csergy-panel-settings','version':1,'settings':values})
   self.production_status.set('配置单已导出')
  except (OSError,ValueError) as error:self.message.showerror('配置单导出失败',str(error))

 def import_production_config(self):
  path=self.dialog.askopenfilename(filetypes=[('配置单','*.json')])
  if not path:return
  try:
   config=backend.load_json(path)
   if not isinstance(config,dict) or config.get('format')!='csergy-panel-settings' or config.get('version')!=1:
    raise ValueError('无法读取此种配置单')
   clean=self.portable_production_values(config.get('settings'))
   self.apply_production_values(clean)
   self.production_status.set(f'已导入 {len(clean)} 项配置，请核对后开始生产')
  except (OSError,ValueError) as error:self.message.showerror('配置单导入失败',str(error))

 def apply_production_values(self,values):
  for key,value in values.items():
   if key in self.production_fields:self.production_fields[key].set(value or PRODUCTION_INHERITED.get(key,''))

 def production_rows(self):
  model=self.production_fields['model'].get()
  if self.production_source.get()=='导入 SN':
   path=self.production_serial_file.get().strip()
   if not path:raise ValueError('请选择 SN 工单 CSV 或 TXT')
   return load_production_rows(path,model)
  try:count=int(self.production_count.get().strip())
  except ValueError as error:raise ValueError('批量数量须为正整数') from error
  if self.production_source.get()=='生成 SN':
   return generate_structured_rows({key:var.get() for key,var in self.production_sn_fields.items()},count,model)
  return generate_production_rows(self.production_first_sn.get(),count,model)

 def preview_production_serials(self):
  try:
   rows=self.production_rows()
   self.production_sn_preview.set(f"{len(rows)} 台 · 首号 {rows[0]['sn']} · 末号 {rows[-1]['sn']}")
  except (ValueError,OSError) as error:
   self.production_sn_preview.set('');self.message.showerror('工单无法读取',str(error))

 def start_production(self):
  if self.process or self.diag_active:return
  try:
   from panel_production import prepare_firmware, prepare_rows
   rows=self.production_rows()
   password=self.production_password.get().encode('ascii')
   if not (1<=len(password)<=64 and all(33<=byte<=126 for byte in password)):
    raise ValueError('请输入有效的设备管理员密码')
   selected=self.production_firmware.get().strip()
   if not selected:raise ValueError('请选择量产烧录固件')
   kind=self.production_firmware_kind.get()
   path=Path(selected).resolve()
   if kind=='固件目录':
    manifest=backend.load_json(path/'flash_manifest.json')
    backend.validate_flash_model('CS-MB-PANEL',manifest)
    firmware={'release':str(path)}
   else:
    import flash_single_bin
    bin_kind='merged' if kind=='4MB 合并 BIN' else 'app'
    info=flash_single_bin.describe(path,bin_kind)
    if info['model']!='CS-MB-PANEL':raise ValueError('请选择 CS-MB-PANEL 面板固件')
    firmware={'bin_file':str(path),'bin_kind':bin_kind}
    if bin_kind=='app':
     layout=Path(self.production_layout.get() or self.bundled_firmware_dir()/'modbus-panel').resolve()
     backend.validate_flash_model('CS-MB-PANEL',backend.load_json(layout/'flash_manifest.json'))
     firmware['layout']=str(layout)

   defaults=self.portable_production_values({key:var.get() for key,var in self.production_fields.items() if key!='model'})
   for key,label,low,high in (('led_percent','LED 亮度',0,100),('address','Modbus 地址',1,247),
                              ('baud','Modbus 波特率',1200,115200)):
    if not defaults[key].isdigit() or not low<=int(defaults[key])<=high:
     raise ValueError(f'{label}须为 {low} 至 {high} 的整数')
    defaults[key]=int(defaults[key])
   if defaults['display_brightness']:
    value=defaults['display_brightness']
    if not value.isdigit() or not 10<=int(value)<=100:raise ValueError('屏幕亮度须为 10 至 100 的整数')
    defaults['display_brightness']=int(value)
   defaults['uart_wiring']=self.production_wiring.index(defaults['uart_wiring'])
   defaults['parity']=self.production_parities.index(defaults['parity'])
   if not defaults['hardware_number_start']:raise ValueError('请输入带数字流水后缀的起始硬件编号')
   first_install=bool(self.production_first_install.get())
   image=prepare_firmware(firmware,first_install)
   prepare_rows(rows,defaults,image.version)
   from factory_servers import SERVER_CAPABILITY, SERVER_FIELDS
   if any(defaults.get(key) for key in SERVER_FIELDS) and SERVER_CAPABILITY.encode()+b'\0' not in image.app:
    raise ValueError('所选固件不支持服务器配置，请使用随包新版固件')
   data=Path(self.data.get()).resolve()
   reports=data/'reports';reports.mkdir(parents=True,exist_ok=True)
   stem=reports/f'{datetime.datetime.now():%Y%m%d_%H%M%S_%f}_panel-production'
   job={'operation':'panel-production','rows':rows,'defaults':defaults,'firmware':firmware,
        'registry':str(data/'factory_sn.sqlite3'),'backup_dir':str(data/'backups'),
        'first_install':first_install,'flash_baud':int(self.baud.get()),'firmware_sha256':image.digest,
        **{key:str(stem.with_suffix(ext)) for key,ext in (
            ('progress','.progress.json'),('stop_file','.stop'),('output','.json'),('log','.log'))}}
   install='\n首次装机会重新初始化分区。' if job['first_install'] else ''
   if not self.message.askyesno('开始逐台烧录',
       f"共 {len(rows)} 台 · {rows[0]['sn']} 到 {rows[-1]['sn']}\n固件：{image.version}\n工位数据库：{job['registry']}"
       f"{install}\n\n工位每次只连接一块待生产板，收到提示后换下一块。开始？"):
    return
   self.job_station(job).save_job(job)
   job_path=stem.with_suffix('.job.json');backend.factory.save(job_path,job)
   self.launch_password_job(job,job_path,password);self.production_last_progress=None
   self.production_password.set('')
   self.production_status.set('等待接入第一块待生产面板');self.status.set('批量烧录运行中')
   self.progress.start();self.update_gates()
  except (ValueError,OSError,RuntimeError,KeyError) as error:self.message.showerror('批量烧录未启动',str(error))

 def stop_production(self):
  if self.process and self.job.get('operation')=='panel-production':
   try:
    Path(self.job['stop_file']).touch(exist_ok=True)
    self.production_status.set('已请求停止，当前这块处理结束后停止')
   except OSError as error:self.message.showerror('停止请求未保存',str(error))

 def refresh_production_progress(self):
  path=Path(self.job['progress'])
  if not path.is_file():return
  # The worker atomically replaces the snapshot. A temporary access error can be retried on the next UI tick.
  try:progress=backend.load_json(path)
  except (ValueError,OSError):return
  if progress==self.production_last_progress:return
  self.production_last_progress=progress
  group=f"{progress.get('index',0)} / {progress.get('total',len(self.job['rows']))}"
  evidence=' · '.join(str(progress[key]) for key in ('sn','hardware_number','mac','port') if progress.get(key))
  text=' · '.join(filter(None,(group,progress.get('message'),evidence)))
  self.production_status.set(text)
  self.status.set('批量烧录 · '+text)

 def export_batch_ledger(self):
  path=self.dialog.asksaveasfilename(defaultextension='.csv',filetypes=[('出厂台账 CSV','*.csv')],
                                     initialfile=f'面板出厂台账_{datetime.date.today():%Y%m%d}.csv')
  if not path:return
  try:
   count=backend.export_panel_ledger(Path(self.data.get())/'factory_sn.sqlite3',path)
   self.status.set(f'已导出 {count} 台面板的出厂台账')
  except Exception as error:self.message.showerror('台账导出失败',str(error))

 def run_batch(self,operation):
  if self.process or self.diag_active:return
  try:
   from serial.tools import list_ports
   rows=backend.load_panel_batch(self.batch_csv.get())
   ports=[p.device for p in list_ports.comports() if (p.vid,p.pid)==(0x303A,0x1001)]
   if not ports:raise ValueError('请先连接至少一台 Modbus 面板')
   password=b''
   if operation=='panel-batch-write':
    auto='\n空 MAC 的工单按顺序处理。请确认只接入一台未登记的面板。' if any(not row['mac'] for row in rows) else ''
    if not self.message.askyesno('批量写入',f'工单 {len(rows)} 台，发现 {len(ports)} 个 USB 端口。将写入面板 SN 和机型。{auto}\n继续？'):
     return
    password=self.batch_password.get().encode('ascii')
    if not (1<=len(password)<=64 and all(33<=byte<=126 for byte in password)):
     raise ValueError('请输入有效的设备管理员密码')
   data=Path(self.data.get()).resolve();folder=data/'reports';folder.mkdir(parents=True,exist_ok=True)
   stem=folder/f"{datetime.datetime.now():%Y%m%d_%H%M%S_%f}_{operation}"
   job={'operation':operation,'ports':ports,'rows':rows,'output':str(stem.with_suffix('.json')),
        'log':str(stem.with_suffix('.log')),'registry':str(data/'factory_sn.sqlite3')}
   path=stem.with_suffix('.job.json');backend.factory.save(path,job)
   kwargs={'creationflags':subprocess.CREATE_NO_WINDOW} if os.name=='nt' else {}
   self.process=subprocess.Popen(backend.worker_command(path),stdin=subprocess.PIPE if password else None,**kwargs)
   self.job=job
   if password:
    self.batch_password.set('')
    try:
     with self.process.stdin as pipe:pipe.write(password)
    except BrokenPipeError:
     pass
   self.log_offset=0;self.decoder=codecs.getincrementaldecoder('utf-8')(errors='replace')
   self.batch_report.configure(state='normal');self.batch_report.delete('1.0','end');self.batch_report.configure(state='disabled')
   self.status.set('正在扫描串口并匹配工单');self.progress.start();self.update_gates()
  except Exception as error:self.message.showerror('批量操作未启动',str(error))

 def run(self,operation,automatic=False):
  if self.process:return
  if not self.port.get():self.message.showerror('未选择串口','请选择烧录电脑上的实际串口。');return
  if operation in ('diagnostic-start','provision','verify','lock','pairing'):
   caps=backend.capabilities(self.snapshot) if self.snapshot and self.peer_port==self.port.get() else {}
   required={'diagnostic-start':'diagnostics','provision':'identity_write','verify':'identity_verify','lock':'identity_lock','pairing':'pairing_write'}[operation]
   if not caps.get(required):
    self.message.showinfo('功能未开放','请先识别本台设备。诊断需同配置 v0.6.2；身份写入需未锁定的 Factory 配置。');return
  if self.diag_active and self.port.get()!=self.diag_port:
   self.message.showerror('测试尚未停止',f'请先选择 {self.diag_port} 停止测试，再切换设备。');return
  if operation=='test' and not self.diag_active:
   self.message.showerror('尚未开始测试','请先启动测试，按下六个按键并观察屏幕、蜂鸣器。');return
  if operation in ('flash','flash-bin','identify-rom') and self.diag_active:
   self.message.showerror('测试尚未停止','请先停止测试，再烧录固件。');return
  try:
   data=Path(self.data.get()).resolve();data.mkdir(parents=True,exist_ok=True)
   stamp=datetime.datetime.now().strftime('%Y%m%d_%H%M%S_%f');folder=data/'reports';folder.mkdir(exist_ok=True)
   job={'operation':operation,'port':self.port.get(),'output':str(folder/f'{stamp}_{operation}.json'),
        'log':str(folder/f'{stamp}_{operation}.log'),'registry':str(data/'factory_sn.sqlite3'),
        'port_epoch':self.inventory.epoch(self.port.get()),'automatic':automatic}
   if operation in backend.MUTATIONS:
    if not self.snapshot or self.peer_port!=job['port']:raise ValueError('请先识别本台设备；空白芯片请使用“ROM 芯片识别”')
    job['expected_mac']=backend.require_mac(self.snapshot.get('mac'))
    job['expected_model']=self.snapshot.get('model') or (self.snapshot.get('identity') or {}).get('model')
   if operation=='identify-rom' and not self.message.askyesno('ROM 芯片识别','将重启本台芯片进入下载模式，只读取芯片、MAC 和 Flash。设备运行会中断，请确认当前允许重启。继续？'):return
   if operation in ('provision','verify'):
    job['profile']=self.current_profile()
    # Only validates form syntax here; actual wire record uses device MAC.
    backend.factory.record(job['profile'],'02:00:00:00:00:01',schema=2)
   if operation=='provision' and not self.message.askyesno('写入身份',f"串口：{job['port']}\nSN：{job['profile']['sn']}\n型号：{job['profile']['model']}\n\n将写入并读回。继续？"):return
   if operation=='lock' and not self.message.askyesno('锁定身份','请确认实际硬件版本和校准/测试报告已完成审核。锁定后不能通过普通设置改写身份。继续？'):return
   if operation=='flash':
    release=Path(self.release.get()).resolve();m=backend.load_json(release/'flash_manifest.json')
    backend.validate_flash_model(job.get('expected_model'),m)
    job.update(release=str(release),backup_dir=str(data/'backups'),first_install=self.first_install.get(),baud=int(self.baud.get()))
    extra='\n首次迁移：旧 cache 区会在备份后清除。' if job['first_install'] else '\n常规更新：保留 factory 身份和用户 NVS。'
    if m.get('profile')=='device':extra+='\nDevice 优先使用管理员已设置的 SN，其次使用有效生产身份；空白设备才使用开发默认 SN。'
    if not self.message.askyesno('备份并烧录',f"串口：{job['port']}\n传输波特率：{job['baud']}\n型号：{m.get('model')}\n版本：{m.get('version')}\n配置：{m.get('profile')}\n目录：{release}{extra}\n\n开始备份、烧录和校验？"):return
   if operation=='flash-bin':
    import flash_single_bin
    kind='merged' if self.bin_type.get()=='完整 4MB 合并固件' else 'app'
    info=flash_single_bin.describe(self.bin_file.get(),kind)
    if job['expected_model'] and info['model']!=job['expected_model']:
     raise ValueError('固件型号与当前 USB 设备不一致')
    layout=Path(self.release.get()).resolve() if info['model']=='CS-MB-PANEL' else application_dir()/'firmware'/'device'
    if kind=='app' and info['model']=='CS-MB-PANEL':
     backend.validate_flash_model(info['model'],backend.load_json(layout/'flash_manifest.json'))
    job.update(bin_file=str(Path(self.bin_file.get()).resolve()),bin_kind=kind,bin_sha256=info['sha256'],baud=int(self.baud.get()),backup_dir=str(data/'backups'),layout=str(layout))
    if not self.message.askyesno('确认单个 BIN 烧录',f"串口：{job['port']}\n文件：{job['bin_file']}\n类型：{self.bin_type.get()}\n地址：{hex(info['offset'])}\n大小：{info['bytes']} 字节\n波特率：{job['baud']}\nSHA256：{info['sha256']}\n\n{info['scope']}\n\n先整片备份，再写入并校验。继续？"):return
   if operation=='test':
    reverse={v:k for k,v in STATUS.items()}
    job.update(evidence={k:reverse[v.get()] for k,v in self.evidence.items()},limits=self.limits.get(),references=self.references.get(),
               test_baseline=getattr(self,'test_baseline',{}))
    backend.load_json(job['limits']);backend.load_json(job['references'])
    snapshot=self.snapshot or {};sn=snapshot.get('runtime_sn') or '';identity=snapshot.get('identity') or {}
    saved=snapshot.get('saved_sn') or identity.get('sn')
    purpose=self.test_purpose.get() if hasattr(self,'test_purpose') else '单项诊断'
    fault=self.test_fault_id.get().strip() if purpose=='返修复测' else ''
    if sn and saved==sn and not snapshot.get('identity_pending_reboot'):
     mac=backend.require_mac(snapshot.get('mac'))
     station=self.job_station(job)
     if purpose=='返修复测' and not any(x['id']==fault and x['status']=='RETEST' for x in station.faults(sn)):
      raise ValueError('选择本设备待复测的故障单后再保存检测')
     station.attach(sn,mac,snapshot.get('model',''))
     job.update(expected_sn=sn,expected_mac=mac,test_purpose=purpose,test_fault=fault,
                operator=self.test_operator.get().strip() if hasattr(self,'test_operator') else '')
    elif purpose!='单项诊断':raise ValueError('出厂测试或返修复测须先识别已写入 SN 的设备')
   path=folder/f'{stamp}_{operation}.job.json';backend.factory.save(path,job)
   kwargs={'creationflags':subprocess.CREATE_NO_WINDOW} if os.name=='nt' else {}
   self.process=subprocess.Popen(backend.worker_command(path),**kwargs);self.job=job
   if operation in ('inspect','identify-rom'):
    self.inventory.attempted(job['port']);self.invalidate_snapshot('正在识别本台设备',clear_profile=False)
   self.log_offset=0;self.decoder=codecs.getincrementaldecoder('utf-8')(errors='replace')
   labels={'inspect':'识别设备','identify-rom':'ROM 芯片识别','live':'读取实时数据','flash':'备份并更新固件','flash-bin':'备份并烧录 BIN','diagnostic-start':'启动诊断','diagnostic-stop':'结束诊断','test':'保存检测报告','provision':'写入身份','verify':'复核身份','lock':'锁定身份','pairing':'写入扫码身份','bms-identity':'读取 BMS 身份'}
   self.status.set('正在执行：'+labels[operation]+' · '+job['port']);self.progress.start()
   for b in self.actions:b.configure(state='disabled')
   self.ports.configure(state='disabled')
   self.append_log('\n──── '+operation+' / '+job['port']+' ────\n')
  except Exception as error:self.message.showerror('操作未启动',str(error))

 def append_log(self,text):
  self.log.configure(state='normal');self.log.insert('end',text);self.log.see('end');self.log.configure(state='disabled')
 def poll(self):
  import time
  if time.monotonic()>self.next_inventory:
   self.next_inventory=time.monotonic()+1;self.refresh_ports()
  if self.process:
   try:
    path=Path(self.job['log'])
    if path.exists():
     with path.open('rb') as f:f.seek(self.log_offset);raw=f.read();self.log_offset=f.tell()
     if raw:self.append_log(self.decoder.decode(raw))
    if self.job['operation']=='panel-production':self.refresh_production_progress()
    code=self.process.poll()
    if code is not None:
     report=backend.load_json(self.job['output']) if Path(self.job['output']).exists() else {'result':'ERROR','message':'工作进程未返回结果，请查看日志'}
     self.progress.stop()
     okay=code==0 and report.get('result','OK')=='OK'
     if self.job['operation']=='panel-production':
      self.process=None;self.last_report=report;self.progress.set(0)
      stopped=report.get('state')=='stopped'
      title='已暂停' if stopped else '本批完成' if okay else '本批已停止，请查看报告'
      detail=report.get('message') or str(self.job['registry'])
      self.production_status.set(title+' · '+detail);self.status.set('批量烧录 · '+title)
      if not okay and not stopped:self.message.showerror('批量烧录已停止',detail)
      self.update_gates();self.station_updated();self.root.after(150,self.poll);return
     if self.job['operation']=='panel-settings':
      self.process=None;self.last_report=report;self.progress.set(0)
      if okay:
       self.invalidate_snapshot('运行参数已读回，请重新识别面板',clear_profile=False)
       self.status.set('运行参数变更已存档' if report.get('changed') else '当前参数和目标值一致')
      else:self.message.showerror('设备变更未通过复核',report.get('message','请查看日志'))
      self.update_gates();self.station_updated();self.root.after(150,self.poll);return
     if okay and self.job['operation']=='test' and report.get('station_test_id'):
      job=self.job
      self.failed_station_test=(job['expected_sn'],report['station_test_id'],job['registry']) if report['overall']=='FAIL' else None
      self.station_updated()
     if self.job['operation'] in backend.BATCH_OPERATIONS:
      self.process=None;self.last_report=report;self.progress.set(0)
      if okay:
       self.render_batch_report(report)
       if self.job['operation']=='panel-batch-write' and self.snapshot:
        self.invalidate_snapshot('批量操作完成，请重新识别当前面板',clear_profile=False)
        self.last_report=report
       self.status.set('批量操作完成 · 报告已保存在数据目录')
      else:
       self.status.set('批量操作失败')
       self.message.showerror('批量操作失败',report.get('message','请查看日志'))
      self.update_gates();self.root.after(150,self.poll);return
     current=self.port.get()==self.job['port'] and self.inventory.epoch(self.job['port'])==self.job['port_epoch']
     if not current:
      self.process=None;self.status.set('设备连接已变化，结果仅保存在报告目录；请重新识别')
      self.progress.set(0);self.update_gates();self.root.after(150,self.poll);return
     self.last_report=report
     self.status.set(('完成' if okay else '失败')+' · '+self.job['operation']+' · 报告已保存在数据目录')
     self.device_text.configure(state='normal');self.device_text.delete('1.0','end');self.device_text.insert('end',json.dumps(report,ensure_ascii=False,indent=2));self.device_text.configure(state='disabled')
     if okay and self.job['operation']=='diagnostic-start':
      self.diag_active=True;self.diag_port=self.job['port']
      self.test_baseline=report.get('inverter',{})
      for var in self.evidence.values():var.set('待验证')
      for i,b in enumerate(self.key_labels):b.configure(text=KEY_NAMES[i]+'  待按',text_color='#1267b9')
     if okay and self.job['operation'] in ('diagnostic-stop','test'):self.diag_active=False
     if 'checks' in report:
      self.test_tree.delete(*self.test_tree.get_children())
      for name,value in report['checks'].items():self.test_tree.insert('', 'end',values=(name,STATUS.get(value['status'],value['status']),json.dumps(value,ensure_ascii=False)))
      self.status.set('测试结论：'+STATUS.get(report['overall'],report['overall'])+' · 报告已保存')
     if okay:self.render_report(report,self.job['operation'],self.job['port'])
     if not okay:
      if self.job['operation'] in ('inspect','identify-rom') or self.job['operation'] in backend.MUTATIONS:self.invalidate_snapshot('识别或操作失败，请重新识别本台设备',clear_profile=False)
      if self.job['operation']=='live':self.diag_active=False
      if not self.job.get('automatic'):self.message.showerror('操作失败',report.get('message','请查看日志'))
      else:self.cap_hint.set('USB 设备未回复工厂协议：可能为空白芯片或旧固件。可主动执行 ROM 芯片识别。')
     self.process=None
     self.progress.set(0);self.update_gates()
   except Exception as error:
    self.append_log('\n日志/结果读取失败：'+str(error)+'\n')
    if not self.process or self.process.poll() is not None:
     self.process=None;self.progress.stop();self.status.set('读取结果失败，请查看数据目录日志')
     self.update_gates()
  if self.diag_active and not self.process and time.monotonic()>self.next_live:
   self.next_live=time.monotonic()+2;self.run('live')
  self.root.after(150,self.poll)

 def close(self):
  if self.process:self.message.showinfo('操作进行中','请等待当前操作结束，避免中断烧录或身份写入。');return
  if self.diag_active:
   choice=self.message.askyesnocancel('测试尚未停止','是：停止设备测试。\n否：设备已断电，直接退出。\n取消：返回工具。')
   if choice:
    self.port.set(self.diag_port)
    self.run('diagnostic-stop');return
   if choice is None:return
  self.flush_production_memory();self.root.destroy()

from factory_gui_modern import make_app, KEY_NAMES
App=make_app(App,FIELD_LABELS)

def self_test(output):
 import tkinter as tk, serial, esptool
 import customtkinter as ct
 from tempfile import TemporaryDirectory
 work=TemporaryDirectory(dir=Path(output).resolve().parent)
 ct.set_appearance_mode('light');root=ct.CTk();root.withdraw();app=App(root,Path(work.name)/'station',scan=False);root.update_idletasks()
 assert set(app.nav)=={'production','test','fault','change','archive','data'}
 assert app.fields['sn'].get()=='' and not app.port.get()
 assert app.production_fields['led_percent'].get()=='50' and app.production_stop.cget('state')=='disabled'
 assert app.production_fields['display_brightness'].get()=='100' and app.production_fields['hardware_number_start'].get()=='PANEL-00001'
 assert app.production_source.get()=='生成 SN' and app.sn_source_panels['导入 SN'].winfo_manager()==''
 for key,value in {'year':'2025','month':'10','sequence_start':'00088'}.items():app.production_sn_fields[key].set(value)
 app.production_count.set('2')
 app.preview_production_serials();assert app.production_sn_preview.get().startswith('2 台 · 首号 H1DEA0012A00088')
 assert app.production_rows()[1]['sn']=='H1DEA0012A00089M'
 app.production_source.set('按起始 SN');app.production_first_sn.set('H1DEA0012A00088')
 assert app.production_rows()[1]['sn'].startswith('H1DEA0012A00089')
 app.production_source.set('生成 SN')
 from types import SimpleNamespace
 from unittest.mock import patch
 import panel_production
 config_path=Path(output).parent/'station_smoke_config.json'
 app.production_fields['mqtt_host'].set('broker.example.test');app.production_fields['mqtt_port'].set('8883')
 app.production_fields['weather_forecast_url'].set('https://weather.example.test/v1/forecast')
 app.production_fields['ota_origin'].set('https://ota.example.test/')
 with patch.object(app.dialog,'asksaveasfilename',return_value=str(config_path)):
  app.export_production_config()
 assert backend.load_json(config_path)['settings']['ota_origin']=='https://ota.example.test'
 assert 'password' not in config_path.read_text(encoding='utf-8')
 app.production_fields['mqtt_host'].set('')
 with patch.object(app.dialog,'askopenfilename',return_value=str(config_path)):
  app.import_production_config()
 assert app.production_fields['mqtt_host'].get()=='broker.example.test'
 app.production_password.set('bench-test');app.production_firmware.set(str(Path(output).parent/'fake-panel-firmware'))
 app.production_fields['hardware_number_start'].set('MB-000001')
 with patch.object(app.message,'askyesno',return_value=True), \
      patch.object(backend,'load_json',return_value={'model':'CS-MB-PANEL','version':'bench'}), \
      patch.object(panel_production,'prepare_firmware',return_value=SimpleNamespace(version='bench',digest='a'*64,app=b'panel_server_config_v1\0')), \
      patch.object(subprocess,'Popen') as fake_worker:
  app.start_production()
  assert app.job['operation']=='panel-production' and app.job['defaults']['led_percent']==50
  assert app.job['defaults']['hardware_number_start']=='MB-000001' and app.job['firmware_sha256']=='a'*64
  assert not app.production_password.get() and app.production_stop.cget('state')=='normal'
  fake_worker.return_value.stdin.__enter__.return_value.write.assert_called_once_with(b'bench-test')
  app.stop_production();assert Path(app.job['stop_file']).exists()
  app.process=None;app.job=None;app.progress.stop();app.update_gates()
 app.production_fields['led_percent'].set('42');app.production_password.set('temporary-password')
 app.flush_production_memory()
 remembered=Station(app.production_memory_path).production_preferences()
 assert remembered['led_percent']=='42' and remembered['sn.sequence_start']=='00088'
 assert not any('password' in key for key in remembered) and 'temporary-password' not in str(remembered)
 app.production_fields['led_percent'].set('19');app.load_production_memory()
 assert app.production_fields['led_percent'].get()=='42' and app.production_fields['mqtt_host'].get()=='broker.example.test'
 assert app.fields['model'].get()=='CS-L10-6K2'
 assert app.baud.get()=='2000000'
 assert not app.bin_file.get() and app.bin_type.get()=='应用固件 app.bin'
 calls=[];app.message.showerror=lambda *args:calls.append(args);app.run('inspect')
 assert calls and app.process is None
 app.port.set('TEST');app.render_report({'firmware':'0.6.1','factory_write_enabled':False},'inspect','TEST')
 assert not backend.capabilities(app.snapshot)['diagnostics']
 assert all(b.cget('state')=='disabled' for b,g in app.gates.items() if g=='diagnostics')
 app.render_report({'firmware':'0.6.2','diagnostics_enabled':True,'factory_write_enabled':False,'runtime_sn':'H1ZZX0013900001P'},'inspect','TEST')
 assert backend.capabilities(app.snapshot)['diagnostics'] and not backend.capabilities(app.snapshot)['identity_write']
 assert app.stats['sn'].get()=='H1ZZX0013900001P'
 assert all(b.cget('state')=='normal' for b,g in app.gates.items() if g=='diagnostics')
 app.render_report({'firmware':'0.6.7-onboarding-dev','pairing_identity_v1':True,'pairing_ready':False,'factory_write_enabled':True,'identity':{'sn':'H1ZZX00139000000'},'runtime_sn':'H1ZZX00139000000'},'inspect','TEST')
 assert backend.capabilities(app.snapshot)['pairing_write']
 assert all(b.cget('state')=='normal' for b,g in app.gates.items() if g=='pairing_write')
 app.render_report({'firmware':'0.6.3','factory_write_enabled':True,'identity':{'sn':'H1ZZX00139000000'}},'inspect','TEST')
 assert not backend.capabilities(app.snapshot)['pairing_write']
 assert all(b.cget('state')=='disabled' for b,g in app.gates.items() if g=='pairing_write')
 assert not backend.capabilities(app.snapshot)['identity_write'] and not backend.capabilities(app.snapshot)['identity_verify']
 assert all(name in app.fields and name in FIELD_LABELS for name,_ in backend.factory.FIELDS)
 assert all(app.fields[name].get()=='' for name in ('controller_type','controller_code','controller_sn','dsp_sn','bms_sn','power_sn','work_order','station_id'))
 pending={'result':'OK','firmware':'self-test-v2','mac':'02:03:04:05:06:07','factory_api':3,'identity_schema':2,
          'provisioning_identity_v2':True,'factory_write_enabled':True,'runtime_sn':'H1ZZX0013900001P',
          'runtime_generation':1,'identity_pending_reboot':True,
          'identity':{'sn':'H1ZZX00139000000','generation':2,'controller_code':'CTRL-TEST','power_sn':'POWER-TEST'}}
 app.render_report(pending,'inspect','TEST')
 assert backend.capabilities(app.snapshot)['identity_write'] and backend.capabilities(app.snapshot)['identity_verify']
 assert app.stats['sn'].get()=='H1ZZX0013900001P'
 assert 'H1ZZX00139000000' in app.stats['configuration'].get() and '等待重启' in app.stats['configuration'].get()
 try:backend.require_runtime_identity(pending)
 except ValueError:pass
 else:raise AssertionError('Pending identity must require reboot')
 ready={**pending,'runtime_sn':'H1ZZX00139000000','runtime_generation':2,'identity_pending_reboot':False}
 backend.require_runtime_identity(ready);app.render_report(ready,'inspect','TEST')
 assert '运行身份已生效' in app.stats['configuration'].get()
 app.load_snapshot();assert app.fields['controller_code'].get()=='CTRL-TEST' and app.fields['power_sn'].get()=='POWER-TEST'
 app.invalidate_snapshot();assert not app.snapshot and not app.fields['sn'].get() and not app.fields['power_sn'].get()
 def usb(name,vid=0x303A):return SimpleNamespace(device=name,vid=vid,pid=0x1001,serial_number=name,location=name,hwid=name)
 inventory=factory_discovery.Inventory()
 assert inventory.update([usb('OTHER',0x0403)])['inspect'] is None
 assert inventory.update([usb('ONE')],busy=True)['inspect'] is None
 assert inventory.update([usb('ONE')])['inspect']=='ONE'
 assert inventory.update([usb('ONE')])['inspect'] is None
 assert inventory.update([usb('ONE'),usb('TWO')])['inspect'] is None
 assert 'ONE' in inventory.update([])['invalidated']
 import factory_pairing,os
 previous=os.environ.pop('PRODUCT_SECRET',None)
 try:
  try:factory_pairing.compute_pin('H1ZZX00139000000')
  except ValueError:pass
  else:raise AssertionError('Missing runtime secret must reject PIN generation')
 finally:
  if previous is not None:os.environ['PRODUCT_SECRET']=previous
 root.destroy()
 stubfiles=list(Path(esptool.__file__).parent.rglob('*esp32c3*.json'))
 assert stubfiles,'missing ESP32-C3 flasher stub resources'
 backend.factory.save(output,{'result':'OK','gui_version':backend.VERSION,'default_baud':'2000000','gui_tabs':6,'serial':serial.VERSION,
  'esptool':esptool.__version__,'esp32c3_stubs':len(stubfiles),'sn_default':'empty',
  'pairing_capability_checked':True,'secret_config_is_runtime_only':True,'hardware_accessed':False,'missing_port_rejected':True,
  'extended_identity_fields_checked':True,'identity_field_count':len(backend.factory.FIELDS),
  'pending_identity_ui_checked':True,'firmware_v2_gate_checked':True,'usb_auto_discovery_checked':True,'production_job_checked':True,
  'structured_sn_and_preferences_checked':True,'frozen':bool(getattr(sys,'frozen',False))})
 work.cleanup()

def main():
 parser=argparse.ArgumentParser();parser.add_argument('--worker');parser.add_argument('--self-test');parser.add_argument('--data-dir')
 args=parser.parse_args()
 if args.worker:return backend.worker_main(args.worker)
 if args.self_test:
  try:self_test(args.self_test);return 0
  except BaseException as error:
   import traceback
   backend.factory.save(args.self_test,{'result':'ERROR','message':str(error),'traceback':traceback.format_exc()});return 1
 import tkinter as tk
 import customtkinter as ct
 location=None if args.data_dir else station_location_file()
 ct.set_appearance_mode('light');root=ct.CTk()
 app=App(root,args.data_dir or remembered_station_directory(location));app.location_file=location
 root.mainloop();return 0

if __name__=='__main__':sys.exit(main())
