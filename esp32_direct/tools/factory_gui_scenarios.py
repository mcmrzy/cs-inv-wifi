"""Views for stationary records, fault handling and runtime changes."""
import json
from pathlib import Path

import customtkinter as ct
from panel_batch import PROFILE_NAMES


FAULT_STATES = {
    'OPEN': '待处理',
    'IN_REPAIR': '返修中',
    'RETEST': '待复测',
    'CLOSED': '已结案',
}
ARCHIVE_FIELDS = {
    'model': '档案机型',
    'hardware_code': '面板硬件代号',
    'hw_controller': '面板硬件版本',
    'hw_system': '整机硬件版本',
    'hw_dsp': '逆变器板硬件版本',
    'hw_bms': 'BMS 硬件版本',
    'inverter_version': '逆变器软件版本',
    'batch': '生产批次',
    'work_order': '工单号',
    'station_id': '工位编号',
    'remarks': '备注',
}
ARCHIVE_STATES = {
    'RESERVED': '已分配',
    'VERIFIED': '复核通过',
    'SUCCESS': '已完成',
    'FAILED': '失败',
    'IMPORTED': '已导入',
}
RUNTIME_CHOICES = {
    'wiring': {'固件默认': 0, '直连（软件反相）': 1, '硬件反相': 2},
    'parity': {'无校验': 0, '偶校验': 1, '奇校验': 2},
    'profile': {label: code for code, label in PROFILE_NAMES.items()},
    'baud': {str(baud): baud for baud in (1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200)},
}


class ScenarioPages:
    def station(self):
        from factory_station import Station
        return Station(Path(self.data.get()).resolve() / 'factory_sn.sqlite3')

    def page_link(self, parent, text, key, title):
        return self.button(parent, text, lambda: self.show_page(key, title)).pack(anchor='w', pady=(4, 8))

    def section(self, parent, title):
        frame = self.card(parent)
        frame.pack(fill='x', pady=6)
        heading = ct.CTkLabel(frame, text=title, text_color='#123d6b',
                              font=('Microsoft YaHei UI', 16, 'bold'))
        heading.pack(anchor='w', padx=12, pady=(10, 4))
        return frame

    def form_row(self, parent):
        row = ct.CTkFrame(parent, fg_color='transparent')
        row.pack(fill='x', padx=12, pady=5)
        return row

    def station_entry(self, parent, label, variable, *, values=None, width=170, show=None):
        cell = ct.CTkFrame(parent, fg_color='transparent')
        cell.pack(side='left', fill='x', expand=True, padx=(0, 8))
        ct.CTkLabel(cell, text=label, text_color='#32618d').pack(anchor='w')
        if values:
            field = ct.CTkComboBox(cell, variable=variable, values=list(values), state='readonly', width=width)
        else:
            field = ct.CTkEntry(cell, textvariable=variable, width=width, show=show)
        field.pack(fill='x')
        return field

    def station_table(self, parent, columns, height):
        table = self.ttk.Treeview(parent, columns=[key for key, _, _ in columns],
                                  show='headings', height=height, selectmode='browse')
        for key, label, width in columns:
            table.heading(key, text=label)
            table.column(key, width=width, minwidth=min(width, 65))
        table.pack(fill='x', padx=12, pady=8)
        return table

    @staticmethod
    def set_text(widget, value):
        widget.configure(state='normal')
        widget.delete('1.0', 'end')
        widget.insert('1.0', value)
        widget.configure(state='disabled')

    def station_directory_changed(self, *_):
        self.flush_production_memory()
        self.load_production_memory()
        self.station_db_path.set(str(Path(self.data.get()).resolve() / 'factory_sn.sqlite3'))
        self.archive_table.delete(*self.archive_table.get_children())
        self.fault_table.delete(*self.fault_table.get_children())
        self.clear_archive_detail()
        self.clear_archive_change()
        self.station_data_result.set('')
        self.refresh_station_view()

    def refresh_station_view(self):
        if self.active_page == 'archive':
            self.refresh_archive()
        elif self.active_page == 'fault':
            self.refresh_faults()
        elif self.active_page == 'production':
            self.refresh_production_templates()

    def identified_sn(self):
        report = self.snapshot or {}
        if self.peer_port != self.port.get():
            return ''
        return report.get('runtime_sn') or (report.get('identity') or {}).get('sn') or ''

    def use_identified_sn(self, target, callback=None):
        sn = self.identified_sn()
        if not sn:
            self.message.showinfo('未读到设备 SN', '请连接设备并点击「识别设备」。')
            return
        target.set(sn)
        if callback:
            callback()

    def build_production_templates(self, parent):
        self.station_db_path = self.tk.StringVar(value=str(Path(self.data.get()).resolve() / 'factory_sn.sqlite3'))
        self.production_template_name = self.tk.StringVar()
        row = self.form_row(parent)
        self.production_templates_box = ct.CTkComboBox(
            row, variable=self.production_template_name, values=[], width=240)
        self.production_templates_box.pack(side='left', padx=(0, 8))
        self.button(row, '应用生产模板', self.load_production_template).pack(side='left', padx=(0, 8))
        self.button(row, '按名称保存当前默认参数', self.save_production_template).pack(side='left')
        self.button(row, '恢复预填值', self.reset_production_memory).pack(side='left', padx=8)

    def refresh_production_templates(self):
        try:
            names = sorted(self.station().templates())
            self.production_templates_box.configure(values=names)
        except (OSError, ValueError) as error:
            self.production_status.set(str(error))

    def load_production_template(self):
        try:
            name = self.production_template_name.get().strip()
            options = self.station().templates().get(name)
            if options is None:
                raise ValueError('请选择已保存的生产模板。')
            self.apply_production_values({key:str(value) for key,value in options.items()})
            self.production_status.set(f'已应用生产模板 {name}')
        except Exception as error:
            self.message.showerror('生产模板读取失败', str(error))

    def save_production_template(self):
        from factory_servers import SERVER_FIELDS
        name = self.production_template_name.get().strip()
        fields = ('model', 'led_percent', 'display_brightness', 'uart_wiring', 'address', 'baud', 'parity',
                  'hardware_code', 'hw_controller', 'hw_system', 'hw_dsp', 'hw_bms',
                  'inverter_version', 'expected_firmware', *SERVER_FIELDS)
        try:
            options = self.portable_production_values({key:self.production_fields[key].get() for key in fields})
            station = self.station()
            if name in station.templates() and not self.message.askyesno(
                    '覆盖生产模板', f'要用当前默认参数更新模板「{name}」吗？'):
                return
            station.save_template(name, options)
            self.refresh_production_templates()
            self.production_status.set(f'已保存生产模板 {name}')
        except Exception as error:
            self.message.showerror('生产模板保存失败', str(error))

    def build_test_context(self, parent):
        card = self.section(parent, '测试用途')
        self.test_purpose = self.tk.StringVar(value='出厂测试')
        self.test_operator = self.tk.StringVar()
        self.test_fault_id = self.tk.StringVar()
        row = self.form_row(card)
        self.station_entry(row, '用途', self.test_purpose, values=('出厂测试', '单项诊断', '返修复测'))
        self.station_entry(row, '操作员', self.test_operator)
        field = self.station_entry(row, '返修单号', self.test_fault_id)
        field.configure(state='readonly')
        self.note(card, '单项诊断可保留未测项目。返修复测请从对应的返修单进入。')
        self.test_purpose.trace_add('write', self.test_purpose_changed)

    def test_purpose_changed(self, *_):
        if self.test_purpose.get() != '返修复测':
            self.test_fault_id.set('')

    def build_archive(self):
        page = self.tabs['archive']
        self.archive_search = self.tk.StringVar()
        self.archive_message = self.tk.StringVar()
        row = self.form_row(page)
        entry = ct.CTkEntry(row, textvariable=self.archive_search,
                            placeholder_text='搜索 SN、MAC 或硬件编号')
        entry.pack(side='left', fill='x', expand=True, padx=(0, 8))
        entry.bind('<Return>', lambda _: self.refresh_archive())
        self.button(row, '搜索', self.refresh_archive, True).pack(side='left', padx=(0, 8))
        self.button(row, '已识别设备', lambda: self.use_identified_sn(
            self.archive_search, self.refresh_archive)).pack(side='left', padx=(0, 8))
        self.button(row, 'USB 设备概览', lambda: self.show_page('device', 'USB 设备概览')).pack(side='left')
        self.archive_table = self.station_table(page, (
            ('sn', 'SN', 185), ('mac', 'MAC', 160), ('hardware_number', '硬件编号', 155),
            ('model', '机型', 115), ('status', '状态', 125)), 6)
        self.archive_table.bind('<<TreeviewSelect>>', self.refresh_archive_detail)
        ct.CTkLabel(page, textvariable=self.archive_message, text_color='#32618d').pack(anchor='w', padx=12)
        detail = self.section(page, '设备资料与操作记录')
        self.archive_detail = ct.CTkTextbox(detail, state='disabled', height=240, wrap='word')
        self.archive_detail.pack(fill='x', padx=12, pady=6)
        row = self.form_row(detail)
        self.button(row, '登记故障 / 查看返修', self.open_archive_fault).pack(side='left', padx=(0, 8))
        self.button(row, '修改档案资料', self.open_archive_change).pack(side='left')

    def refresh_archive(self):
        selected = self.archive_table.selection()
        self.archive_table.delete(*self.archive_table.get_children())
        try:
            records = self.station().search(self.archive_search.get().strip())
        except Exception as error:
            self.archive_message.set(f'无法读取设备档案 · {error}')
            self.clear_archive_detail()
            return
        for record in records:
            status = record.get('status', '')
            self.archive_table.insert('', 'end', iid=record['sn'],
                                      values=(record['sn'], record.get('mac', ''), record.get('hardware_number', ''),
                                              record.get('model', ''), ARCHIVE_STATES.get(status, status)))
        self.archive_message.set(f'共 {len(records)} 台设备' if records else '暂无匹配的设备。')
        if selected and self.archive_table.exists(selected[0]):
            self.archive_table.selection_set(selected[0])
            self.refresh_archive_detail()
        else:
            self.clear_archive_detail()

    def clear_archive_detail(self):
        self.set_text(self.archive_detail, '请选择一台设备。')

    def refresh_archive_detail(self, _=None):
        selected = self.archive_table.selection()
        if not selected:
            self.clear_archive_detail()
            return
        try:
            record = self.station().device(selected[0])
            details = record.get('details') or {}
            lines = [f"SN {record['sn']}   MAC {record.get('mac', '')}   硬件编号 {record.get('hardware_number', '')}"]
            lines += [f'{label}  {details.get(key) or record.get(key)}' for key, label in ARCHIVE_FIELDS.items()
                      if details.get(key) or record.get(key)]
            for event in record.get('timeline', []):
                lines.extend(('', f"{event.get('time', '')}   {event.get('title') or event.get('kind', '')}"))
                info = event.get('details')
                if isinstance(info, dict):
                    info = '\n'.join(f'{ARCHIVE_FIELDS.get(key, key)}  {value}' for key, value in info.items()
                                     if value not in ('', None))
                if info:
                    lines.append(str(info))
            self.set_text(self.archive_detail, '\n'.join(lines))
        except Exception as error:
            self.set_text(self.archive_detail, f'读取设备资料失败 · {error}')

    def open_archive_fault(self):
        selected = self.archive_table.selection()
        if not selected:
            self.message.showinfo('未选择设备', '请先从设备档案选择一台设备。')
            return
        self.fault_sn.set(selected[0])
        self.show_page('fault', '故障与返修')

    def open_archive_change(self):
        selected = self.archive_table.selection()
        if not selected:
            self.message.showinfo('未选择设备', '请先从设备档案选择一台设备。')
            return
        self.change_sn.set(selected[0])
        self.show_page('change', '设备变更')
        self.load_archive_change()

    def build_faults(self):
        page = self.tabs['fault']
        card = self.section(page, '故障登记与查询')
        self.fault_sn = self.tk.StringVar()
        self.fault_operator = self.tk.StringVar()
        self.linked_fault_test = None
        self.fault_sn.trace_add('write',lambda *_:setattr(self,'linked_fault_test',None))
        self.fault_symptom = self.tk.StringVar()
        self.fault_note = self.tk.StringVar()
        self.fault_state = self.tk.StringVar(value='待处理')
        self.fault_message = self.tk.StringVar()
        row = self.form_row(card)
        sn = self.station_entry(row, 'SN', self.fault_sn)
        sn.bind('<Return>', lambda _: self.refresh_faults())
        self.station_entry(row, '操作员', self.fault_operator)
        self.button(row, '已识别设备', lambda: self.use_identified_sn(
            self.fault_sn, self.refresh_faults)).pack(side='left', padx=(0, 8), pady=(18, 0))
        self.button(row, '查询故障单', self.refresh_faults).pack(side='left', pady=(18, 0))
        row = self.form_row(card)
        self.station_entry(row, '故障现象', self.fault_symptom)
        self.button(row, '新建故障单', self.add_station_fault, True).pack(side='left', pady=(18, 0))
        self.fault_table = self.station_table(page, (
            ('sn', 'SN', 185), ('status', '状态', 110), ('symptom', '故障现象', 420)), 6)
        self.fault_table.bind('<<TreeviewSelect>>', self.select_fault)
        ct.CTkLabel(page, textvariable=self.fault_message, text_color='#32618d').pack(anchor='w', padx=12)
        card = self.section(page, '处理与返修复测')
        row = self.form_row(card)
        self.station_entry(row, '处理状态', self.fault_state, values=FAULT_STATES.values(), width=100)
        self.station_entry(row, '处理说明 / 更换元件 / 结案结论', self.fault_note)
        self.button(row, '保存处理记录', self.save_station_fault, True).pack(side='left', pady=(18, 0))
        row = self.form_row(card)
        self.button(row, '进入返修复测', self.open_fault_retest).pack(side='left')

    def refresh_faults(self):
        selected = self.fault_table.selection()
        self.fault_table.delete(*self.fault_table.get_children())
        try:
            records = self.station().faults(self.fault_sn.get().strip())
            for record in records:
                state = FAULT_STATES.get(record['status'], record['status'])
                self.fault_table.insert('', 'end', iid=str(record['id']),
                                        values=(record['sn'], state, record['symptom']))
            if selected and self.fault_table.exists(selected[0]):
                self.fault_table.selection_set(selected[0])
                self.select_fault()
            self.fault_message.set(f'共 {len(records)} 张故障单' if records else '暂无故障单。')
        except Exception as error:
            self.fault_message.set(f'无法读取故障单 · {error}')

    def select_fault(self, _=None):
        selected = self.fault_table.selection()
        if selected:
            self.fault_state.set(self.fault_table.item(selected[0], 'values')[1])

    def add_station_fault(self):
        try:
            self.station().add_fault(self.fault_sn.get().strip(), self.fault_symptom.get().strip(),
                                     self.fault_operator.get().strip(), self.linked_fault_test)
            self.fault_symptom.set('')
            self.linked_fault_test = None
            self.refresh_faults()
        except Exception as error:
            self.message.showerror('故障单创建失败', str(error))

    def open_failed_test_fault(self):
        failed=getattr(self,'failed_station_test',None)
        if not failed or Path(failed[2])!=self.station().path:
            self.message.showinfo('暂无可关联的失败报告','请先保存该设备的失败测试报告。')
            return
        self.fault_sn.set(failed[0]);self.linked_fault_test=failed[1]
        self.show_page('fault','故障与返修')
        self.fault_message.set('已关联最近的失败报告，填写故障现象后保存。')

    def save_station_fault(self):
        selected = self.fault_table.selection()
        if not selected:
            self.message.showinfo('未选择故障单', '请先选择一张故障单。')
            return
        state = next(code for code, label in FAULT_STATES.items() if label == self.fault_state.get())
        try:
            self.station().update_fault(selected[0], state, self.fault_note.get().strip(),
                                        self.fault_operator.get().strip())
            self.fault_note.set('')
            self.refresh_faults()
        except Exception as error:
            self.message.showerror('返修记录保存失败', str(error))

    def open_fault_retest(self):
        selected = self.fault_table.selection()
        if not selected:
            self.message.showinfo('未选择故障单', '请先选择一张故障单。')
            return
        sn, state, _ = self.fault_table.item(selected[0], 'values')
        if state != FAULT_STATES['RETEST']:
            self.message.showinfo('故障单未进入复测', '请先保存处理记录，并将状态设为「待复测」。')
            return
        if self.identified_sn() != sn:
            self.message.showinfo('当前 USB 设备不匹配', f'请接入并识别 SN 为 {sn} 的设备。')
            return
        self.test_purpose.set('返修复测')
        self.test_operator.set(self.fault_operator.get())
        self.test_fault_id.set(selected[0])
        self.show_page('test', '测试')

    def build_change(self):
        from factory_servers import SERVER_FIELDS
        page = self.tabs['change']
        links = self.form_row(page)
        self.button(links, '固件维护', lambda: self.show_page('flash', '固件维护')).pack(side='left', padx=(0, 8))
        self.button(links, 'L10 旧版身份 / 配网 PIN', lambda: self.show_page('identity', 'L10 身份工单')).pack(side='left')
        self.change_sn = self.tk.StringVar()
        self.change_operator = self.tk.StringVar()
        self.change_message = self.tk.StringVar()
        self.change_loaded_sn = ''
        self.archive_change_fields = {}
        card = self.section(page, '修改设备档案')
        row = self.form_row(card)
        field = self.station_entry(row, '设备 SN', self.change_sn)
        field.bind('<Return>', lambda _: self.load_archive_change())
        self.station_entry(row, '操作员', self.change_operator)
        self.button(row, '读取档案', self.load_archive_change).pack(side='left', pady=(18, 0))
        names = list(ARCHIVE_FIELDS.items())
        for index in range(0, len(names), 3):
            row = self.form_row(card)
            for key, label in names[index:index+3]:
                var = self.archive_change_fields[key] = self.tk.StringVar()
                self.station_entry(row, label, var, width=140)
        row = self.form_row(card)
        self.button(row, '保存并记录档案修改', self.save_archive_change, True).pack(side='left')
        ct.CTkLabel(row, textvariable=self.change_message, text_color='#32618d').pack(side='left', padx=12)

        card = self.section(page, '写入当前 USB 面板')
        self.note(card, '留空的项目保持原设置。提交前请识别设备并核对 SN。')
        names = (
            ('led_brightness', 'LED 亮度（%）'), ('display_brightness', '屏幕亮度（%）'),
            ('profile', '机型'), ('address', 'Modbus 地址'), ('baud', '波特率'),
            ('parity', '校验方式'), ('wiring', '接线方式'),
        )
        self.runtime_fields = {}
        for index in range(0, len(names), 3):
            row = self.form_row(card)
            for key, label in names[index:index+3]:
                var = self.runtime_fields[key] = self.tk.StringVar()
                choices = ('', *RUNTIME_CHOICES[key]) if key in RUNTIME_CHOICES else None
                self.station_entry(row, label, var, values=choices, width=145)
        self.runtime_servers = {}
        for index,(key,label) in enumerate(SERVER_FIELDS.items()):
            if index%2==0:row = self.form_row(card)
            value = self.runtime_servers[key] = self.tk.StringVar()
            self.station_entry(row,label,value,width=245)
        self.reset_servers = self.tk.BooleanVar()
        ct.CTkCheckBox(self.form_row(card),text='将服务器设置恢复为固件默认值',variable=self.reset_servers).pack(side='left')
        self.runtime_password = self.tk.StringVar()
        row = self.form_row(card)
        self.station_entry(row, '管理员密码', self.runtime_password, show='*')
        self.button(row, '写入并复核', self.submit_runtime_change, True, 'runtime_change').pack(
            side='left', pady=(18, 0))

    def clear_archive_change(self):
        self.change_loaded_sn = ''
        for var in self.archive_change_fields.values():
            var.set('')
        self.change_message.set('')

    def load_archive_change(self):
        self.clear_archive_change()
        try:
            record = self.station().device(self.change_sn.get().strip())
            self.change_loaded_sn = record['sn']
            self.change_sn.set(record['sn'])
            details = record.get('details') or {}
            for key, var in self.archive_change_fields.items():
                var.set(str(details.get(key) or record.get(key) or ''))
            self.change_message.set(f"已读取  {record.get('hardware_number', '')}  {record.get('mac', '')}")
        except Exception as error:
            self.message.showerror('档案读取失败', str(error))

    def save_archive_change(self):
        sn = self.change_sn.get().strip()
        if not sn or sn != self.change_loaded_sn:
            self.message.showinfo('未读取档案', '请输入设备 SN 并点击「读取档案」。')
            return
        try:
            changes = {key: var.get().strip() for key, var in self.archive_change_fields.items()}
            self.station().update_archive(sn, changes, self.change_operator.get().strip())
            self.change_message.set(f'已保存 {sn} 的档案资料')
        except Exception as error:
            self.message.showerror('档案修改失败', str(error))

    def submit_runtime_change(self):
        from factory_servers import validate_servers
        try:
            changes = {}
            for key, var in self.runtime_fields.items():
                value = var.get().strip()
                if value:
                    changes[key] = RUNTIME_CHOICES[key][value] if key in RUNTIME_CHOICES else int(value)
            servers = {key:var.get().strip() for key,var in self.runtime_servers.items() if var.get().strip()}
            if self.reset_servers.get():
                if servers:raise ValueError('恢复默认时请清空服务器输入项。')
                servers = {key:0 if key=='mqtt_port' else '' for key in self.runtime_servers}
            changes.update(validate_servers(servers))
            if not changes:
                raise ValueError('请至少填写一项要修改的设置。')
            if not self.runtime_password.get():
                raise ValueError('请输入管理员密码。')
            self.start_runtime_change(changes, self.runtime_password.get(), self.change_operator.get().strip())
        except Exception as error:
            self.message.showerror('面板参数写入失败', str(error))
        finally:
            self.runtime_password.set('')

    def build_data(self):
        page = self.tabs['data']
        card = self.section(page, '工位数据库')
        self.station_data_result = self.tk.StringVar()
        ct.CTkLabel(card, textvariable=self.station_db_path, text_color='#32618d', wraplength=720,
                    justify='left').pack(anchor='w', padx=12, pady=6)
        row = self.form_row(card)
        self.button(row, '更改工位目录', self.choose_station_directory).pack(side='left', padx=(0, 8))
        self.button(row, '打开报告与备份目录', self.open_data).pack(side='left')
        row = self.form_row(card)
        self.button(row, '备份 SQLite 数据库', self.export_station_database, True).pack(side='left', padx=(0, 8))
        self.button(row, '导入 SQLite / CSV', self.import_station_data).pack(side='left', padx=(0, 8))
        self.button(row, '导出硬件档案 CSV', self.export_station_csv).pack(side='left')
        ct.CTkLabel(card, textvariable=self.station_data_result, wraplength=770, justify='left',
                    text_color='#124777').pack(anchor='w', padx=12, pady=(10, 14))

    def export_station_database(self):
        path = self.dialog.asksaveasfilename(defaultextension='.sqlite3',
                                             filetypes=[('SQLite 数据库', '*.sqlite3')])
        if path:
            try:
                self.station().backup(path)
                self.station_data_result.set(f'数据库已备份至 {path}')
            except Exception as error:
                self.message.showerror('数据库备份失败', str(error))

    def export_station_csv(self):
        path = self.dialog.asksaveasfilename(defaultextension='.csv', filetypes=[('CSV 文件', '*.csv')])
        if path:
            try:
                count = self.station().export_csv(path)
                self.station_data_result.set(f'已导出 {count} 台设备至 {path}')
            except Exception as error:
                self.message.showerror('档案导出失败', str(error))

    def import_station_data(self):
        path = self.dialog.askopenfilename(filetypes=[('SQLite / CSV', '*.db *.sqlite *.sqlite3 *.csv')])
        if not path:
            return
        try:
            self.flush_production_memory()
            station = self.station()
            preview = station.import_data(path, preview=True)
            if preview['conflicts']:
                details = '\n'.join(str(item) for item in preview['conflicts'])
                self.station_data_result.set(f"发现 {len(preview['conflicts'])} 项档案冲突\n{details}")
                return
            text = f"可新增 {preview['added']} 台设备，已有 {preview['existing']} 台。要合并到当前工位吗？"
            if not self.message.askyesno('确认合并工位数据', text):
                return
            result = station.import_data(path)
            if result['conflicts']:
                raise ValueError('\n'.join(str(item) for item in result['conflicts']))
            self.station_data_result.set(f"导入完成，新增 {result['added']} 台，已有 {result['existing']} 台。")
            self.load_production_memory()
            self.refresh_station_view()
        except Exception as error:
            self.message.showerror('工位数据导入失败', str(error))
