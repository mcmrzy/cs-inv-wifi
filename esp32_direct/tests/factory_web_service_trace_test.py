import unittest
from factory_web import service_trace


class ServiceTraceTest(unittest.TestCase):
    def test_only_public_milestones(self):
        record = dict(sn='INVTEST01', mac='001122334455', details={'work_order':'W42'},
                      timeline=[dict(time='2026-12-01', kind='production', details={'pin':'private'}),
                                dict(time='2026-12-02', kind='test', details={'purpose':'出厂测试',
                                     'report':{'overall':'PASS', 'notes':'private'}})])
        trace = service_trace(record)
        self.assertNotIn('private', str(trace))
        self.assertIn('W42', trace['timeline'][0]['detail'])
        self.assertEqual(trace['timeline'][1]['detail'], '出厂测试 PASS')
        with self.assertRaises(ValueError):
            service_trace(dict(record, trashed=True))
