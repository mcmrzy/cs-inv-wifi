from pathlib import Path
import tempfile
import unittest

from factory_production_sn import generate_production_rows, generate_structured_rows, load_production_rows


class ProductionSerials(unittest.TestCase):
    def test_structured_form_matches_standalone_generator(self):
        fields = {'manufacturer_type':'H - 总部自研产线','site':'1','country':'DE - 德国',
                  'grade':'A - 海外战略大客户','customer_start':'001','year':'2025','month':'10','sequence_start':'00088'}
        rows = generate_structured_rows(fields,2,'3KU')
        self.assertEqual([row['sn'] for row in rows], ['H1DEA0012A00088V', 'H1DEA0012A00089M'])
        self.assertEqual(rows[0],generate_production_rows('H1DEA0012A00088',1,'3KU')[0])
        for overrides in ({'customer_start':'1000'}, {'sequence_start':'99999'}, {'year':'2090'},
                          {'customer_start':'1abc'}, {'month':'13'}):
            with self.assertRaises(ValueError):generate_structured_rows({**fields,**overrides},2,'3KU')

        batch = generate_structured_rows({**fields, 'sequence_start':'1'}, 10, '3KU')
        self.assertEqual([row['sn'] for row in batch], [
            'H1DEA0012A00001O', 'H1DEA0012A00002G', 'H1DEA0012A000035', 'H1DEA0012A00004W',
            'H1DEA0012A00005P', 'H1DEA0012A00006H', 'H1DEA0012A000074', 'H1DEA0012A00008W',
            'H1DEA0012A00009P', 'H1DEA0012A00010W',
        ])
        highest_customer = generate_structured_rows({**fields, 'customer_start':'999'}, 2, '3KU')
        self.assertEqual([row['sn'][4:8] for row in highest_customer], ['A999', 'A999'])

    def test_generate_with_checksum_and_preserve_prefix(self):
        rows = generate_production_rows('H1DEA0012A00088', 2, '3KU')
        self.assertEqual([row['sn'] for row in rows], ['H1DEA0012A00088V', 'H1DEA0012A00089M'])
        self.assertEqual(generate_production_rows(rows[0]['sn'], 2, '3KU'), rows)
        self.assertEqual([row['model'] for row in rows], ['3KU', '3KU'])
        self.assertTrue(all(row['mac'] == '' for row in rows))
        with self.assertRaises(ValueError):
            generate_production_rows('H1DEA0012A99999', 2, '3KU')

    def test_range_reports_the_expected_last_character(self):
        rows = generate_production_rows('h1cna0013500001', 1, '3KU')
        self.assertEqual(rows[0]['sn'], 'H1CNA00135000014')
        with self.assertRaisesRegex(ValueError, '校验位应为 4，实际为 O'):
            generate_production_rows('H1CNA0013500001O', 1, '3KU')

    def test_import_text_and_csv_with_fallback_model(self):
        a, b = [row['sn'] for row in generate_production_rows('H1DEA0012A00088', 2, '3KU')]
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'workorder.txt'
            path.write_text(f'{a}，{b}\n', encoding='utf-8')
            self.assertEqual([row['sn'] for row in load_production_rows(path, '3KU')], [a, b])
            path = path.with_suffix('.csv')
            path.write_text(f'sn,model,mac\n{a},,\n{b},6KU,02:00:00:00:00:01\n', encoding='utf-8-sig')
            rows = load_production_rows(path, '3KU')
            self.assertEqual([row['model'] for row in rows], ['3KU', '6KU'])
            self.assertEqual(rows[1]['mac'], '02:00:00:00:00:01')
            path.write_text(f'序号,序列号,客户流水,生产序列,校验位\n1,{a},1,88,{a[-1]}\n',encoding='utf-8-sig')
            self.assertEqual(load_production_rows(path, '3KU')[0]['sn'],a)
            path.write_text(f'sn\n{a}\n{a}\n', encoding='utf-8')
            with self.assertRaisesRegex(ValueError, '重复 SN'):
                load_production_rows(path, '3KU')


if __name__ == '__main__':
    unittest.main()
