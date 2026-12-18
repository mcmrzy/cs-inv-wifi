"""Build ordered work orders from an existing SN list or CS-SN-STD-001 serials."""
import csv
import io
import re
import sys
from pathlib import Path

from panel_batch import validate_rows

try:
    import sn_encoder
except ModuleNotFoundError as error:
    if error.name != 'sn_encoder' or getattr(sys, 'frozen', False):
        raise
    # Source checkout keeps the shared encoder next to the label-printing tools.
    sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tools'))
    try:
        import sn_encoder
    finally:
        sys.path.pop(0)


SN_MANUFACTURERS = tuple(f'{code} - {name}' for code, name in sn_encoder.MANUFACTURER_TYPES.items())
SN_COUNTRIES = tuple(f'{code} - {name}' for code, name in sn_encoder.COMMON_COUNTRIES)
SN_GRADES = tuple(f'{code} - {sn_encoder.GRADE_NAMES[code]}' for code in sn_encoder.VALID_GRADES)
SN_YEARS = tuple(str(year) for year in range(sn_encoder.YEAR_BASE, sn_encoder.YEAR_BASE + len(sn_encoder.YEAR_CODES)))


def generate_structured_rows(fields, count, default_model):
    """Generate a batch for one customer by advancing the production sequence."""
    manufacturer = fields['manufacturer_type'].split(' - ', 1)[0].strip().upper()
    site = fields['site'].strip()
    country = fields['country'].split(' - ', 1)[0].strip().upper()
    grade = fields['grade'].split(' - ', 1)[0].strip().upper()
    if manufacturer not in sn_encoder.MANUFACTURER_TYPES or not re.fullmatch(r'[0-9]', site):
        raise ValueError('请选择厂商类型和 0 至 9 的厂区序号')
    if not re.fullmatch(r'[A-Z]{2}|99', country) or grade not in sn_encoder.VALID_GRADES:
        raise ValueError('请填写两位国家或地区代码并选择客户等级')
    year, month = fields['year'].strip(), fields['month'].strip()
    if year not in SN_YEARS or month not in tuple(map(str, sn_encoder.MONTH_CODES)):
        raise ValueError('请选择编码规则支持的生产年份和月份')
    customer, sequence = fields['customer_start'].strip(), fields['sequence_start'].strip()
    if not re.fullmatch(r'[0-9]{1,3}', customer) or not re.fullmatch(r'[0-9]{1,5}', sequence):
        raise ValueError('客户流水须为 1 至 3 位数字，生产序列须为 1 至 5 位数字')
    customer, sequence = int(customer), int(sequence)
    if type(count) is not int or not 1 <= count <= 9999:
        raise ValueError('生成数量须为 1 至 9999')
    if sequence + count - 1 > 99999:
        raise ValueError('这一批会超出生产序列 99999')
    date_code = sn_encoder.year_encode(int(year)) + sn_encoder.month_encode(int(month))
    return validate_rows({'sn': sn_encoder.generate(manufacturer + site, country, f'{grade}{customer:03d}',
                           date_code, f'{sequence+i:05d}'), 'model': default_model} for i in range(count))


def load_production_rows(path, default_model):
    return parse_production_rows(Path(path).read_text(encoding='utf-8-sig'), default_model)


def parse_production_rows(text, default_model):
    text = text.lstrip('\ufeff').strip()
    aliases = {'序列号': 'sn', '设备sn': 'sn', '机型': 'model', '型号': 'model', 'mac地址': 'mac'}
    manifest_columns = {'序号','可读格式','厂商','国家','客户编码','客户等级',
                        '客户流水','年份','月份','生产序列','校验位'}
    try:
        records = csv.reader(io.StringIO(text), strict=True)
        names = [name.strip().lower() for name in next(records, [])]
        fields = [aliases.get(name, name) for name in names]
        if 'sn' in fields:
            accepted = {'sn','mac','model'}
            if '序列号' in names and {'序号','校验位'} <= set(names):
                accepted |= manifest_columns
            if len(fields) != len(set(fields)) or set(fields) - accepted:
                raise ValueError('请选择原 SN 工具生成的 manifest.csv，或使用 sn、model、mac 表头')
            rows = []
            for record in records:
                if not any(value.strip() for value in record):
                    continue
                if len(record) != len(fields):
                    raise ValueError(f'工单 CSV 第 {records.line_num} 行的列数不正确')
                fields_by_name = dict(zip(fields, record))
                rows.append({'sn': fields_by_name['sn'].strip().upper(),
                             'model': fields_by_name.get('model', '').strip() or default_model,
                             'mac': fields_by_name.get('mac', '')})
        else:
            rows = [{'sn': sn.upper(), 'model': default_model}
                    for sn in re.split(r'[\s,，;；]+', text) if sn]
    except csv.Error as error:
        raise ValueError(f'工单 CSV 格式无效：{error}') from error
    return validate_rows(rows)


def generate_production_rows(first_sn, count, default_model):
    first = first_sn.strip().upper()
    if not re.fullmatch(r'[A-Z0-9]{15,16}', first):
        raise ValueError('起始 SN 须为 15 位主体或 16 位完整 SN')
    prefix = first[:15]
    if not sn_encoder.validate_format(prefix + '0'):
        raise ValueError('起始 SN 前 15 位的格式与 CS-SN-STD-001 不符')
    if len(first) == 16:
        expected = sn_encoder.compute_check_digit(prefix)
        if first[-1] != expected:
            raise ValueError(f'起始 SN 校验位应为 {expected}，实际为 {first[-1]}。也可只输入前 15 位自动计算。')
    sequence = int(prefix[10:])
    if type(count) is not int or count < 1 or sequence + count - 1 > 99999:
        raise ValueError('批量数量须大于零，流水号不能超过 99999')
    prefixes = (f'{prefix[:10]}{number:05d}' for number in range(sequence, sequence + count))
    return validate_rows({'sn': prefix + sn_encoder.compute_check_digit(prefix), 'model': default_model}
                         for prefix in prefixes)
