"""Factory workstation organized by production and service workflow."""
import json
import customtkinter as ct
import factory_gui_backend as backend
import factory_discovery
from panel_batch import PROFILE_NAMES
from factory_gui_scenarios import ScenarioPages

KEY_NAMES=('返回','确认','上','左','下','右')
BATCH_STATUS={
 'REBOOT_REQUIRED':'已保存，待重启', 'VERIFIED':'复核通过', 'NOT_CONNECTED':'未连接',
 'DUPLICATE_MAC':'多个串口返回同一 MAC', 'UNSUPPORTED_FIRMWARE':'面板固件不支持',
 'MODEL_PENDING':'SN 和配置一致，待识别逆变器', 'MODEL_MISMATCH':'实际机型与工单冲突',
 'READBACK_MISMATCH':'SN 或配置回读不一致', 'NO_WRITE_RECORD':'本工位没有对应的成功写入记录',
 'AUTH_FAILED':'管理员密码错误', 'MAC_MISMATCH':'设备 MAC 已变化', 'LOCKED':'SN 已锁定',
 'MODEL_LOCKED':'固件已固定机型', 'UNPROVISIONED':'面板缺少必要的出厂身份',
 'BUSY':'设备忙，稍后重试', 'NOT_READY':'面板配置尚未就绪',
 'WRITE_UNCERTAIN':'写入结果待确认，请重试同一工单', 'STATION_ERROR':'工位台账错误',
 'CONNECT_NEXT_PANEL':'请接入下一台未登记的面板', 'WAITING_IN_QUEUE':'等待前一条工单',
 'AUTO_MULTIPLE_PANELS':'发现多个未登记面板，请只保留本次要写的一台',
 'AUTO_DISCOVERY_INCOMPLETE':'部分 USB 设备未识别，请检查串口后重试',
 'AUTO_EXISTING_SN':'面板已有不同 SN，请核对设备与工单',
}

def make_app(base,field_labels):
 class ModernApp(ScenarioPages,base):
  def __init__(self,root,data_dir=None,scan=True):
   import tkinter as tk
   from tkinter import ttk,filedialog,messagebox
   from pathlib import Path
   self.tk=tk;self.ttk=ttk;self.dialog=filedialog;self.message=messagebox;self.root=root
   self.process=None;self.job=None;self.snapshot=None;self.last_report=None;self.log_offset=0
   self.actions=[];self.gates={};self.peer_port='';self.diag_active=False;self.diag_port='';self.next_live=0
   self.inventory=factory_discovery.Inventory();self.next_inventory=0
   root.title('CSERGY · 设备服务工作台');root.geometry('1220x870');root.minsize(1120,800)
   root.configure(fg_color='#eef4fc');root.protocol('WM_DELETE_WINDOW',self.close)
   self.data=tk.StringVar(value=str(data_dir or Path(__file__).parent/'工位数据'))
   side=ct.CTkFrame(root,width=200,corner_radius=0,fg_color='#082a4e');side.pack(side='left',fill='y');side.pack_propagate(False)
   ct.CTkLabel(side,text='CSERGY',font=('Arial',29,'bold'),text_color='white').pack(anchor='w',padx=22,pady=(32,0))
   ct.CTkLabel(side,text='辰烁科技 / 工位工具',text_color='#9bcfff').pack(anchor='w',padx=22,pady=(6,24))
   body=ct.CTkFrame(root,fg_color='transparent');body.pack(side='left',fill='both',expand=True,padx=24,pady=22)
   self.title=ct.CTkLabel(body,text='设备概览',font=('Microsoft YaHei UI',26,'bold'),text_color='#123d6b');self.title.pack(anchor='w')
   bar=self.card(body);bar.pack(fill='x',pady=(0,16));self.port=tk.StringVar()
   self.ports=ct.CTkComboBox(bar,variable=self.port,values=[],state='readonly',width=140,command=lambda _:self.selected_port_changed());self.ports.pack(side='left',padx=16,pady=16)
   self.port.trace_add('write',self.selected_port_changed)
   self.button(bar,'刷新串口',self.refresh_ports).pack(side='left',padx=(0,10))
   self.button(bar,'识别设备',lambda:self.run('inspect'),True).pack(side='left')
   self.button(bar,'ROM 芯片识别',lambda:self.run('identify-rom')).pack(side='left',padx=(8,0))
   self.port_hint=tk.StringVar(value='先选择设备 USB 串口');ct.CTkLabel(bar,textvariable=self.port_hint,text_color='#32618d',wraplength=280).pack(side='left',padx=14)
   content=ct.CTkFrame(body,fg_color='transparent');content.pack(fill='both',expand=True)
   self.tabs={};self.nav={}
   for key,label in [('production','生产'),('test','测试'),('fault','故障与返修'),('change','设备变更'),('archive','设备档案'),('data','数据管理')]:
    self.tabs[key]=ct.CTkScrollableFrame(content,fg_color='transparent')
    b=ct.CTkButton(side,text=label,height=42,anchor='w',font=('Microsoft YaHei UI',15),fg_color='transparent',hover_color='#164577',command=lambda k=key,l=label:self.show_page(k,l));b.pack(fill='x',padx=14,pady=3);self.nav[key]=b
   for key in ('device','flash','identity','batch'):
    self.tabs[key]=ct.CTkScrollableFrame(content,fg_color='transparent')
   ct.CTkLabel(side,text='工作台 v'+backend.VERSION,text_color='#9bcfff').pack(side='bottom',pady=18)
   self.build_device();self.build_flash();self.build_identity();self.build_batch();self.build_production();self.build_test()
   self.build_faults();self.build_change();self.build_archive();self.build_data()
   self.status=tk.StringVar(value='就绪 · 识别设备后显示可用功能');ct.CTkLabel(body,textvariable=self.status,text_color='#124777',wraplength=880).pack(anchor='w',pady=8)
   self.progress=ct.CTkProgressBar(body,mode='indeterminate',height=4);self.progress.pack(fill='x');self.progress.set(0)
   self.log_panel=ct.CTkFrame(body,fg_color='#0b2949');self.log=ct.CTkTextbox(self.log_panel,height=125,font=('Consolas',11),fg_color='#0b2949',text_color='#cbe6ff',state='disabled');self.log.pack(fill='x')
   ct.CTkButton(body,text='查看 / 收起技术日志',fg_color='transparent',text_color='#1267b9',height=26,command=self.toggle_log).pack(anchor='w',pady=4)
   self.device_text=ct.CTkTextbox(self.tabs['device'],state='disabled',height=250);self.device_text.pack(fill='both',expand=True,pady=8)
   self.init_production_memory()
   self.show_page('archive','设备档案');self.update_gates()
   self.data.trace_add('write',self.station_directory_changed)
   if scan:self.refresh_ports()
   root.after(150,self.poll)
  def card(self,parent):return ct.CTkFrame(parent,fg_color='white',corner_radius=16,border_width=1,border_color='#dce9f8')
  def button(self,parent,text,command,accent=False,gate=None):
   b=ct.CTkButton(parent,text=text,command=command,height=36,font=('Microsoft YaHei UI',13),corner_radius=9,fg_color='#126ee5' if accent else '#e4f0ff',text_color='white' if accent else '#164577',hover_color='#0a59c1' if accent else '#c9e2ff');self.actions.append(b)
   if gate:self.gates[b]=gate
   return b
  def note(self,parent,text):ct.CTkLabel(parent,text=text,wraplength=850,justify='left',anchor='w',text_color='#32618d',font=('Microsoft YaHei UI',13)).pack(fill='x',padx=10,pady=(8,12))
  def show_page(self,key,label):
   parents={'device':'archive','flash':'change','identity':'change','batch':'production'}
   for page in self.tabs.values():page.pack_forget()
   for k,button in self.nav.items():button.configure(fg_color='#126ee5' if k==parents.get(key,key) else 'transparent')
   self.active_page=key
   self.tabs[key].pack(fill='both',expand=True);self.title.configure(text=label)
   self.refresh_station_view()
  def toggle_log(self):
   if self.log_panel.winfo_manager():self.log_panel.pack_forget()
   else:self.log_panel.pack(fill='x',pady=4)
  def build_device(self):
   f=self.tabs['device'];self.page_link(f,'返回设备档案','archive','设备档案')
   grid=ct.CTkFrame(f,fg_color='transparent');grid.pack(fill='x');grid.columnconfigure((0,1),weight=1);self.stats={}
   for i,(key,label) in enumerate([('product','USB 设备 / MAC'),('inverter','连接的逆变器'),('sn','运行设备序列号'),('firmware','运行固件'),('diagnostics','诊断能力'),('identity','身份权限'),('configuration','持久身份 / 重启状态')]):
    c=self.card(grid);c.grid(row=i//2,column=i%2,sticky='ew',padx=5,pady=6)
    ct.CTkLabel(c,text=label,text_color='#32618d').pack(anchor='w',padx=20,pady=(17,6))
    v=self.tk.StringVar(value='等待识别');self.stats[key]=v;ct.CTkLabel(c,textvariable=v,text_color='#123d6b',font=('Microsoft YaHei UI',19,'bold'),wraplength=380,justify='left').pack(anchor='w',padx=20,pady=(0,20))
   self.cap_hint=self.tk.StringVar(value='连接设备 → 识别设备 → 选择可用功能。更换串口后需要重新识别。')
   ct.CTkLabel(f,textvariable=self.cap_hint,wraplength=860,justify='left',text_color='#1267b9',font=('Microsoft YaHei UI',14)).pack(fill='x',pady=18)
   row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x')
   for label,op in [('刷新实时测量','live'),('读取 BMS 身份','bms-identity')]:self.button(row,label,lambda o=op:self.run(o),op=='live').pack(side='left',padx=5)
   self.button(row,'导出结果',self.export_report).pack(side='left',padx=5)
   self.measure=self.tk.StringVar(value='尚未读取测量数据');ct.CTkLabel(f,textvariable=self.measure,text_color='#123d6b',justify='left',font=('Microsoft YaHei UI',15),wraplength=860).pack(anchor='w',padx=5,pady=22)
  def build_flash(self):
   f=self.tabs['flash'];self.page_link(f,'返回设备变更','change','设备变更')
   self.note(f,'选择固件，备份现有设备，再写入并校验。')
   c=self.card(f);c.pack(fill='x');self.note(c,'日常使用 Device；Factory 用于写入生产身份。新版诊断可在同配置固件中使用。')
   profiles=['device','factory','production']
   firmware=self.bundled_firmware_dir()
   if (firmware/'modbus-panel').is_dir():profiles.append('modbus-panel')
   default='modbus-panel' if 'modbus-panel' in profiles and not (firmware/'device').is_dir() else 'device'
   self.profile=self.tk.StringVar(value=default);ct.CTkComboBox(c,variable=self.profile,values=profiles,state='readonly',command=lambda _:self.select_bundled()).pack(anchor='w',padx=18,pady=8)
   self.release=self.tk.StringVar();ct.CTkEntry(c,textvariable=self.release,height=36).pack(fill='x',padx=18,pady=8)
   self.button(c,'选择其他固件目录',self.choose_release).pack(anchor='w',padx=18,pady=8)
   self.firmware_info=self.tk.StringVar();ct.CTkLabel(c,textvariable=self.firmware_info,text_color='#1267b9',wraplength=820).pack(anchor='w',padx=18,pady=12)
   speed=ct.CTkFrame(c,fg_color='transparent');speed.pack(fill='x',padx=18,pady=(0,16))
   ct.CTkLabel(speed,text='传输波特率',text_color='#32618d').pack(side='left',padx=(0,12))
   self.baud=self.tk.StringVar(value=str(backend.flasher.DEFAULT_BAUD))
   ct.CTkComboBox(speed,variable=self.baud,values=[str(v) for v in reversed(backend.flasher.BAUD_RATES)],state='readonly',width=140).pack(side='left')
   ct.CTkLabel(speed,text='默认 2M · 备份、写入与校验均使用所选速率',text_color='#1267b9').pack(side='left',padx=14)
   self.first_install=self.tk.BooleanVar(value=False);ct.CTkCheckBox(f,text='首次迁移旧分区（仅用于分区不匹配的旧设备）',variable=self.first_install,text_color='#164577').pack(anchor='w',pady=20)
   self.note(f,'常规更新保留身份区与用户设置。Device 优先使用管理员已设置的 SN，其次使用有效生产身份；空白设备才使用开发默认 SN。Factory 用于逐台写身份，Production 使用量产身份。')
   self.button(f,'备份并更新固件',self.flash,True).pack(anchor='w',pady=12);self.select_bundled()
   bin_card=self.card(f);bin_card.pack(fill='x',pady=16)
   self.note(bin_card,'或者选择单个 .bin 文件 · 支持应用固件和完整 4MB 合并固件')
   self.bin_file=self.tk.StringVar();ct.CTkEntry(bin_card,textvariable=self.bin_file,height=36).pack(fill='x',padx=18,pady=6)
   row=ct.CTkFrame(bin_card,fg_color='transparent');row.pack(fill='x',padx=18,pady=8)
   self.button(row,'选择 BIN 文件',self.choose_bin).pack(side='left',padx=(0,12))
   self.bin_type=self.tk.StringVar(value='应用固件 app.bin')
   ct.CTkComboBox(row,variable=self.bin_type,values=['应用固件 app.bin','完整 4MB 合并固件'],state='readonly',width=220,command=lambda _:self.describe_bin()).pack(side='left')
   self.bin_info=self.tk.StringVar(value='应用：0x20000，保留设置和身份；完整4MB：0x0，覆盖整片。')
   ct.CTkLabel(bin_card,textvariable=self.bin_info,wraplength=820,justify='left',text_color='#1267b9').pack(anchor='w',padx=18,pady=8)
   self.button(bin_card,'备份并烧录所选 BIN',lambda:self.run('flash-bin'),True).pack(anchor='w',padx=18,pady=(6,18))
  def choose_bin(self):
   from pathlib import Path
   path=self.dialog.askopenfilename(filetypes=[('固件 BIN','*.bin')])
   if path:
    self.bin_file.set(path);self.bin_type.set('完整 4MB 合并固件' if Path(path).stat().st_size==0x400000 else '应用固件 app.bin');self.describe_bin()
  def describe_bin(self):
   import flash_single_bin
   try:
    info=flash_single_bin.describe(self.bin_file.get(),'merged' if self.bin_type.get()=='完整 4MB 合并固件' else 'app')
    self.bin_info.set(f"ESP32-C3 · 地址 {hex(info['offset'])} · {info['bytes']} 字节\n{info['scope']}")
   except Exception as error:self.bin_info.set('文件不可用：'+str(error))
  def build_identity(self):
   f=self.tabs['identity'];self.page_link(f,'返回设备变更','change','设备变更')
   self.note(f,'L10 单台身份工单。请先确认实际硬件版本，再锁定出厂身份。')
   self.fields={};form=self.card(f);form.pack(fill='x');form.columnconfigure((0,1),weight=1)
   for i,(name,_) in enumerate(backend.factory.FIELDS):
    cell=ct.CTkFrame(form,fg_color='transparent');cell.grid(row=i//2,column=i%2,sticky='ew',padx=16,pady=8)
    ct.CTkLabel(cell,text=field_labels[name],text_color='#32618d',anchor='w').pack(fill='x')
    v=self.tk.StringVar(value=backend.default_profile()[name]);self.fields[name]=v;ct.CTkEntry(cell,textvariable=v,height=34).pack(fill='x')
   row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=16);row.columnconfigure((0,1,2,3),weight=1)
   actions=[('导入工单',self.import_profile,None),('保存工单',self.save_profile,None),('填入已读身份',self.load_snapshot,None),('写入并读回',lambda:self.run('provision'),'identity_write'),('重启后复核',lambda:self.run('verify'),'identity_verify'),('写入扫码PIN',lambda:self.run('pairing'),'pairing_write'),('锁定身份',lambda:self.run('lock'),'identity_lock')]
   for i,(text,action,gate) in enumerate(actions):self.button(row,text,action,text=='写入并读回',gate).grid(row=i//4,column=i%4,sticky='ew',padx=3,pady=4)
   self.note(f,'本工位保存 SN / MAC 登记，拒绝重复绑定。写入后请断电重启并复核；只读配置的写入按钮自动禁用。')
  def build_batch(self):
   f=self.tabs['batch']
   self.page_link(f,'返回生产','production','生产')
   self.note(f,'选择 UTF-8 CSV 工单。只需填写 sn,model。工具从面板读取 MAC，SN 使用 16 位大写字母或数字。')
   self.note(f,'机型可填 2KU、3KU、6KU、6KU Parallel、12KU 或 AUTO。填写 AUTO 时，由面板识别实际机型。')
   row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=8)
   self.batch_csv=self.tk.StringVar()
   ct.CTkEntry(row,textvariable=self.batch_csv,placeholder_text='工单 CSV 路径').pack(side='left',fill='x',expand=True,padx=(0,8))
   self.button(row,'选择 CSV',self.choose_batch_csv).pack(side='left',padx=(0,8))
   self.button(row,'导出出厂台账',self.export_batch_ledger,gate='batch').pack(side='left')
   row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=8)
   self.batch_password=self.tk.StringVar()
   ct.CTkLabel(row,text='设备管理员密码').pack(side='left',padx=(0,8))
   ct.CTkEntry(row,textvariable=self.batch_password,show='*').pack(side='left',padx=(0,8))
   self.button(row,'批量写入并回读',lambda:self.run_batch('panel-batch-write'),True,'batch').pack(side='left',padx=(0,8))
   self.button(row,'重启后批量复核',lambda:self.run_batch('panel-batch-verify'),gate='batch').pack(side='left')
   self.note(f,'工单未填 MAC 时，每次接入一台未登记面板，按工单顺序配置。写入后重启面板，接上逆变器，使用同一工单复核。')
   self.batch_report=ct.CTkTextbox(f,state='disabled',height=280,wrap='none')
   self.batch_report.pack(fill='both',expand=True,pady=8)
  def render_batch_report(self,report):
   self.batch_report.configure(state='normal');self.batch_report.delete('1.0','end')
   for row in report['rows']:
    state=BATCH_STATUS.get(row['status'],row['status'])
    actual=PROFILE_NAMES.get(row.get('live_profile')) if row.get('live_profile') else None
    if actual:state+=f' · 识别到 {actual}'
    self.batch_report.insert('end',f"{row['mac'] or '—'}   {row['sn']}   {row['model']}   {row['port'] or '—'}   {state}\n")
   for error in report['port_errors']:
    self.batch_report.insert('end',f"{error['port']}   无法读取设备：{error['code']}\n")
   self.batch_report.configure(state='disabled')
  def build_production(self):
   from datetime import date
   from factory_production_sn import SN_MANUFACTURERS, SN_COUNTRIES, SN_GRADES, SN_YEARS
   from factory_servers import SERVER_FIELDS
   today=date.today()
   f=self.tabs['production'];self.production_fields={};self.production_controls=[]
   self.page_link(f,'配置已经烧录固件的面板','batch','批量配置现有面板')
   self.production_source=self.tk.StringVar(value='生成 SN')
   self.production_serial_file=self.tk.StringVar();self.production_first_sn=self.tk.StringVar()
   self.production_count=self.tk.StringVar(value='1')
   self.build_production_templates(f)
   bundled=self.bundled_firmware_dir()/'modbus-panel'
   self.production_firmware=self.tk.StringVar(value=str(bundled) if (bundled/'flash_manifest.json').is_file() else '')
   self.production_firmware_kind=self.tk.StringVar(value='固件目录')
   self.production_layout=self.tk.StringVar();self.production_first_install=self.tk.BooleanVar(value=False)
   self.production_password=self.tk.StringVar();self.production_status=self.tk.StringVar(value='请选择 SN 来源和固件')
   self.production_sn_preview=self.tk.StringVar()
   self.production_wiring=['固件默认','直连（软件双反相）','硬件反相'];self.production_parities=['无校验','偶校验','奇校验']

   def form(title):
    card=self.card(f);card.pack(fill='x',pady=(3,7));card.grid_columnconfigure((1,3),weight=1)
    ct.CTkLabel(card,text=title,font=('Microsoft YaHei UI',16,'bold'),text_color='#123d6b').grid(
        row=0,column=0,columnspan=4,sticky='w',padx=12,pady=(10,5))
    return card

   def field(card,row,column,label,variable,options=(),show=None,placeholder='',editable=False):
    ct.CTkLabel(card,text=label,anchor='w').grid(row=row,column=column,sticky='w',padx=(12,6),pady=4)
    state='readonly' if options and not editable else 'normal'
    if options:
     item=ct.CTkComboBox(card,variable=variable,values=list(options),state=state)
    else:
     item=ct.CTkEntry(card,textvariable=variable,show=show,placeholder_text=placeholder)
    item.grid(row=row,column=column+1,sticky='ew',padx=(0,12),pady=4)
    self.production_controls.append((item,state))

   sn=form('SN 工单')
   self.sn_source_panels={}
   for mode in ('生成 SN','导入 SN','按起始 SN'):
    group=self.sn_source_panels[mode]=ct.CTkFrame(sn,fg_color='transparent')
    group.grid_columnconfigure((1,3),weight=1)
    group.grid(row=2,column=0,columnspan=4,sticky='ew')
   field(sn,1,0,'来源',self.production_source,tuple(self.sn_source_panels))
   imported=self.sn_source_panels['导入 SN']
   field(imported,0,0,'导入文件',self.production_serial_file)
   self.button(imported,'选择 CSV / TXT',self.choose_production_serials).grid(row=0,column=2,columnspan=2,sticky='e',padx=12)
   legacy=self.sn_source_panels['按起始 SN']
   field(legacy,0,0,'起始 SN',self.production_first_sn,placeholder='15 位主体或 16 位完整 SN')
   field(legacy,0,2,'生成数量',self.production_count)
   generator=self.sn_source_panels['生成 SN'];self.production_sn_fields={}
   for index,(key,label,value,options) in enumerate((
       ('manufacturer_type','厂商类型',SN_MANUFACTURERS[0],SN_MANUFACTURERS),
       ('site','厂区序号','1',tuple(map(str,range(10)))),
       ('country','国家 / 地区','DE - 德国',SN_COUNTRIES),
       ('grade','客户等级',SN_GRADES[0],SN_GRADES),
       ('customer_start','客户流水（同批固定）','001',()),
       ('sequence_start','生产序列起始','00001',()),
       ('year','生产年份',str(today.year),SN_YEARS),
       ('month','生产月份',str(today.month),tuple(map(str,range(1,13)))),
   )):
    variable=self.tk.StringVar(value=value);self.production_sn_fields[key]=variable
    field(generator,index//2,2*(index%2),label,variable,options,editable=key=='country')
   field(generator,4,0,'生成数量',self.production_count)
   self.production_source.trace_add('write',self.update_production_sn_mode)
   self.update_production_sn_mode()
   self.button(sn,'预览首尾 SN',self.preview_production_serials).grid(row=3,column=3,sticky='e',padx=12,pady=(1,8))
   ct.CTkLabel(sn,textvariable=self.production_sn_preview,anchor='w',text_color='#124777').grid(
       row=3,column=0,columnspan=3,sticky='ew',padx=12,pady=(1,8))

   config=form('出厂默认参数')
   for index,(key,label,default,options,placeholder) in enumerate((
       ('model','逆变器型号','3KU',tuple(PROFILE_NAMES.values()),''),
       ('led_percent','LED 亮度（%）','50',(),''),
       ('display_brightness','屏幕亮度（%）','100',(),''),
       ('uart_wiring','接线方式','固件默认',self.production_wiring,''),
       ('address','Modbus 地址','1',(),''),
       ('baud','Modbus 波特率','9600',('1200','2400','4800','9600','19200','38400','57600','115200'),''),
       ('parity','校验方式','无校验',self.production_parities,''),
       ('hardware_number_start','起始硬件编号','PANEL-00001',(),''),
       ('hardware_code','面板硬件代号','',(),'用于设备识别，最多 15 个 ASCII 字符'),
       ('hw_controller','面板硬件版本','',(),'例如 V1.2'),
       ('hw_system','整机硬件版本','',(),''),
       ('hw_dsp','逆变器板硬件版本','',(),''),
       ('hw_bms','BMS 硬件版本','',(),''),
       ('inverter_version','逆变器软件版本','',(),'工单值'),
       ('expected_firmware','面板软件版本','',(),'留空从固件读取'),
       ('batch','生产批次',today.strftime('%Y%m%d'),(),''),
       ('work_order','生产工单号','',(),''),
       ('station_id','工位编号','',(),''),
       ('operator','操作员','',(),''),
       ('remarks','备注','',(),''),
   )):
    variable=self.tk.StringVar(value=default or self.production_inherited.get(key,''));self.production_fields[key]=variable
    field(config,1+index//2,2*(index%2),label,variable,options,placeholder=placeholder)

   network=form('服务器配置')
   for index,(key,label) in enumerate(SERVER_FIELDS.items()):
    variable=self.tk.StringVar(value=self.production_inherited[key]);self.production_fields[key]=variable
    field(network,1+index//2,2*(index%2),label,variable,placeholder='留空使用默认设置')
   self.button(network,'导入配置单',self.import_production_config).grid(row=4,column=0,columnspan=2,sticky='w',padx=12,pady=(5,10))
   self.button(network,'导出配置单',self.export_production_config).grid(row=4,column=2,columnspan=2,sticky='w',padx=12,pady=(5,10))

   flash=form('烧录与归档')
   field(flash,1,0,'固件类型',self.production_firmware_kind,('固件目录','应用 BIN','4MB 合并 BIN'))
   field(flash,1,2,'固件路径',self.production_firmware)
   self.button(flash,'选择固件',lambda:self.choose_production_firmware(self.production_firmware_kind.get())).grid(
       row=2,column=3,sticky='e',padx=12)
   field(flash,2,0,'应用 BIN 分区模板',self.production_layout,placeholder='默认使用随工具附带的分区')
   self.button(flash,'选择模板',lambda:self.choose_directory(self.production_layout)).grid(row=3,column=1,sticky='e',padx=12)
   first=ct.CTkCheckBox(flash,text='首次装机 / 分区迁移',variable=self.production_first_install)
   first.grid(row=3,column=2,columnspan=2,sticky='w',padx=12,pady=3);self.production_controls.append((first,'normal'))
   field(flash,4,0,'管理员密码',self.production_password,show='*')
   ct.CTkLabel(flash,textvariable=self.station_db_path,text_color='#32618d',anchor='w',wraplength=700).grid(
       row=5,column=0,columnspan=4,sticky='ew',padx=12,pady=(3,8))
   self.note(f,'每次只连接一块待生产的面板。读回复核完成后按提示更换下一块。')
   row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=(0,6))
   self.button(row,'开始 / 继续批量烧录',self.start_production,True,'batch').pack(side='left',padx=(0,8))
   self.production_stop=ct.CTkButton(row,text='处理完当前板后停止',command=self.stop_production,state='disabled')
   self.production_stop.pack(side='left',padx=(0,8))
   self.button(row,'查看设备档案',lambda:self.show_page('archive','设备档案')).pack(side='left')
   ct.CTkLabel(f,textvariable=self.production_status,anchor='w',wraplength=870,
               justify='left',text_color='#124777').pack(fill='x',pady=(3,8))

  def update_production_sn_mode(self,*_):
   selected=self.production_source.get()
   for mode,panel in self.sn_source_panels.items():
    if mode==selected:panel.grid()
    else:panel.grid_remove()

  def build_test(self):
   f=self.tabs['test'];self.build_test_context(f)
   self.note(f,'启动诊断后，按下全部按键并观察屏幕、蜂鸣器和 LED，再保存报告。')
   row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=8)
   self.button(row,'开始检测',lambda:self.run('diagnostic-start'),True,'diagnostics').pack(side='left',padx=5)
   self.button(row,'结束诊断',lambda:self.run('diagnostic-stop'),False,'diagnostic_stop').pack(side='left',padx=5)
   self.key_labels=[];keys=self.card(f);keys.pack(fill='x',pady=12)
   for i in range(6):
    b=ct.CTkLabel(keys,text=KEY_NAMES[i]+'  待按',text_color='#1267b9',font=('Microsoft YaHei UI',13,'bold'));b.pack(side='left',expand=True,pady=20);self.key_labels.append(b)
   self.evidence={};row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=8)
   for index,(name,label) in enumerate([('display','屏幕观察'),('buzzer','蜂鸣器观察'),('led','LED 观察'),('keys','按键观察')]):
    if index==2:row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=(0,8))
    ct.CTkLabel(row,text=label,text_color='#164577').pack(side='left',padx=8);v=self.tk.StringVar(value='待验证');self.evidence[name]=v;ct.CTkComboBox(row,variable=v,values=['待验证','通过','失败'],state='readonly',width=110).pack(side='left',padx=8)
   self.limits=self.tk.StringVar();self.references=self.tk.StringVar()
   for label,var in [('误差 / 阈值模板',self.limits),('仪器参考值 JSON',self.references)]:
    row=ct.CTkFrame(f,fg_color='transparent');row.pack(fill='x',pady=5);ct.CTkLabel(row,text=label,width=120,text_color='#32618d').pack(side='left');ct.CTkEntry(row,textvariable=var).pack(side='left',fill='x',expand=True,padx=8);self.button(row,'选择',lambda v=var:self.choose_json(v)).pack(side='left')
   self.note(f,'Modbus 面板用串口采集通信指标，屏幕、按键、LED 和蜂鸣器由操作员确认。')
   finish=self.form_row(f)
   self.button(finish,'保存报告并结束诊断',lambda:self.run('test'),True,'test').pack(side='left',padx=(0,8))
   self.button(finish,'从失败报告登记故障',self.open_failed_test_fault).pack(side='left')
   style=self.ttk.Style();style.theme_use('clam');style.configure('Treeview',font=('Microsoft YaHei UI',11),rowheight=34);style.configure('Treeview.Heading',font=('Microsoft YaHei UI',11,'bold'),background='#dcecff')
   self.test_tree=self.ttk.Treeview(f,columns=('item','status','detail'),show='headings',height=5)
   for name,label,width in [('item','项目',170),('status','结论',80),('detail','测量 / 说明',550)]:self.test_tree.heading(name,text=label);self.test_tree.column(name,width=width)
   self.test_tree.pack(fill='x',pady=8)
  def refresh_ports(self):
   return super().refresh_ports()
  def update_gates(self):
   known=self.snapshot and self.peer_port==self.port.get();caps=backend.capabilities(self.snapshot) if known else {}
   caps.update(diagnostic_stop=bool(known and self.diag_active),test=bool(known and caps.get('diagnostics') and self.diag_active),batch=not self.diag_active)
   for b in self.actions:b.configure(state='disabled' if self.process or (b in self.gates and not caps.get(self.gates[b])) else 'normal')
   producing=bool(self.process and self.job and self.job['operation']=='panel-production')
   self.production_stop.configure(state='normal' if producing else 'disabled')
   for widget,state in self.production_controls:widget.configure(state='disabled' if producing else state)
   self.ports.configure(state='disabled' if self.process or self.diag_active else 'readonly')
  def render_report(self,report,operation,port):
   if ('firmware' in report and operation!='test') or operation=='identify-rom' or operation in ('provision','verify','lock','pairing') and report.get('mac'):
    self.snapshot=report;self.peer_port=port;caps=backend.capabilities(report)
    attached=report.get('model')
    self.stats['product'].set(f"{attached or '型号未知'}\n{report.get('mac') or 'MAC 未读取'}")
    self.stats['inverter'].set(backend.inverter_summary(report))
    if operation=='inspect' and attached and not self.fields['sn'].get().strip():
     self.fields['model'].set(attached)
    self.stats['sn'].set((report.get('runtime_sn') or '尚无运行身份') if 'runtime_sn' in report else '固件未提供运行 SN')
    identity=report.get('identity') or {}
    if identity:
     state='等待重启' if report.get('identity_pending_reboot') else '运行身份已生效' if (
       backend.provisioning_v2(report) and report.get('identity_pending_reboot') is False and
       report.get('runtime_sn')==identity.get('sn') and report.get('runtime_generation')==identity.get('generation')) else '需更新固件后复核重启状态'
     self.stats['configuration'].set(f"{identity.get('sn') or '未知 SN'} · 修订 {identity.get('generation','未知')}\n{state} · 运行修订 {report.get('runtime_generation','未知')}")
    else:self.stats['configuration'].set('尚无生产身份记录')
    self.stats['firmware'].set(report.get('firmware','ROM 查询 · 无运行固件信息')+' / '+report.get('firmware_profile',''))
    self.stats['diagnostics'].set('可用 · 屏幕 / 按键 / 蜂鸣器' if caps['diagnostics'] else '需更新同配置固件')
    self.stats['identity'].set('允许写入' if caps['identity_write'] else '受保护 · 只读')
    self.cap_hint.set('已读取芯片 MAC，可选择适配固件烧录。板卡身份需按真实工单填写。' if operation=='identify-rom' else
                      '设备已识别，可读取或填写身份工单。' if backend.provisioning_v2(report) else
                      '旧固件保留查询与维护；扩展工单与重启复核需更新支持新版身份的固件。')
   if 'keys' in report:
    for i,b in enumerate(self.key_labels):b.configure(text=KEY_NAMES[i]+'  '+('已按' if int(report['keys'])&(1<<i) else '待按'),text_color='#00875a' if int(report['keys'])&(1<<i) else '#1267b9')
   if 'diagnostic_active' in report:self.diag_active=bool(report['diagnostic_active'])
   if 'dsp_online' in report:
    lines=['DSP：'+('在线' if report['dsp_online'] else '未收到数据')+'    BMS：'+('在线' if report.get('bms_online') else '未收到数据')]
    labels={'battery_v':'电池电压 V','output_v':'输出电压 V','grid_v':'电网电压 V','output_w':'输出功率 W','inverter_c':'逆变温度 ℃'}
    lines += [labels[k]+'：'+str(v) for k,v in report.get('measurements',{}).items() if k in labels]
    labels={'voltage_v':'BMS电压 V','current_a':'BMS电流 A','soc':'电量 %'}
    lines += [labels[k]+'：'+str(v) for k,v in report.get('bms',{}).items() if k in labels]
    self.measure.set('\n'.join(lines))
   if operation=='bms-identity':
    labels={'software':'BMS软件版本','hardware':'BMS硬件版本','compile_time':'编译时间','module_sn':'模组SN','pcb_sn':'PCB SN','product':'产品','cpuid':'芯片标识'}
    lines=[label+'：'+str(report[k]) for k,label in labels.items() if k in report]
    state=report.get('capability','')
    if state!='IDENTITY_READ_ONLY':lines.append('查询未完整：'+{'PARTIAL':'仅返回部分字段','UNSUPPORTED_OR_NO_REPLY':'无回复或协议不支持','QUERYING':'查询中','NOT_QUERIED':'尚未查询完成'}.get(state,state))
    self.measure.set('\n'.join(lines) or 'BMS未返回身份字段')
   if report.get('next_step'):self.cap_hint.set(report['next_step'])
   if operation in ('flash','flash-bin'):
    self.invalidate_snapshot('固件已校验。请断电重启，再识别设备。');self.last_report=report
    self.device_text.configure(state='normal');self.device_text.insert('end',json.dumps(report,ensure_ascii=False,indent=2));self.device_text.configure(state='disabled')
   self.update_gates()
 return ModernApp
