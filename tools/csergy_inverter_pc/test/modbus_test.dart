import 'dart:convert';
import 'dart:typed_data';

import 'package:csergy_inverter_pc/connection.dart';
import 'package:csergy_inverter_pc/inverter.dart';
import 'package:csergy_inverter_pc/usb_protocol.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  test(
    'matches the ESP-IDF USB wire format and ignores logs and wrong IDs',
    () {
      expect(usbCrc32(ascii.encode('123456789')), 0xcbf43926);
      expect(usbFrame(16, 1, []), [
        197,
        70,
        1,
        16,
        1,
        0,
        0,
        0,
        0,
        0,
        156,
        144,
        10,
        5,
      ]);
      final payload = utf8.encode('{"result":"OK","product":"CS-MB-PANEL"}');
      final reply = usbFrame(0x90, 5, payload);
      final broken = [...reply]..[12] ^= 1;
      final decoder = UsbReplyDecoder(16, 5);
      expect(
        decoder.add([
          ...utf8.encode('I panel log\n'),
          ...usbFrame(0x90, 4, payload),
          ...broken,
          ...reply.take(8),
        ]),
        isNull,
      );
      expect(decoder.add(reply.skip(8).toList())?['product'], 'CS-MB-PANEL');
    },
  );

  test('USB health and metrics come from the panel', () async {
    final device = Inverter((command, bytes) async {
      expect(command, 16);
      expect(bytes, isEmpty);
      return {
        'result': 'OK',
        'product': 'CS-MB-PANEL',
        'model': '3KU',
        'online': true,
        'grid_w': -110,
        'output_v': 232.3,
        'output_w': 0,
      };
    });
    final data = await device.snapshot();
    expect(data['model'], '3KU');
    expect(Inverter.measurements(data)['市电功率'], '-110 W');
    expect(Inverter.measurements(data)['负载功率'], '0 W');
  });

  test(
    'read requests only the selected parameter and preserves context',
    () async {
      var requests = 0;
      final device = Inverter((command, bytes) async {
        expect(command, 17);
        expect(bytes, [1, 65]);
        return ++requests == 1
            ? {'result': 'READING'}
            : {'result': 'OK', 'context': 24, 'value': 0, 'editable': true};
      });
      expect(await device.readSetting(InverterSetting.frequency), (
        value: 50,
        context: 24,
        editable: true,
        display: null,
        restriction: null,
        options: null,
      ));
      expect(requests, 2);
    },
  );

  test(
    'writes once with expected current and polls the panel receipt',
    () async {
      var writes = 0, receipts = 0;
      final device = Inverter((command, bytes) async {
        if (command == 18) {
          writes++;
          expect(bytes, [1, 65, 1, 0, 0, 0, 7, 0, 0, 0]);
          return {'result': 'OK', 'sequence': 42};
        }
        expect(command, 19);
        expect(
          ByteData.sublistView(
            Uint8List.fromList(bytes),
          ).getUint32(0, Endian.little),
          42,
        );
        return ++receipts == 1
            ? {'result': 'PENDING', 'context': 7}
            : {'result': 'OK', 'context': 7, 'state': 5, 'value': 1};
      });
      expect(
        await device.saveSetting(InverterSetting.frequency, 60, 50, 7, '3KU'),
        '设置已生效 · 60 Hz',
      );
      expect((writes, receipts), (1, 2));
    },
  );

  test('decodes model-allowed options from an expanded panel', () async {
    final device = Inverter((command, bytes) async {
      expect(command, 17);
      expect(bytes, [0, 65]);
      return {
        'result': 'OK',
        'context': 7,
        'editable': true,
        'value': 2,
        'display': '230 V',
        'option_bits': 'e',
      };
    });
    final read = await device.readSetting(InverterSetting.voltage);
    expect(read.value, 2);
    expect(read.display, '230 V');
    expect(read.options, [1, 2, 3]);
  });

  test('resends only the selected read after a USB timeout', () async {
    var reads = 0;
    final device = Inverter((command, bytes) async {
      expect(command, 17);
      expect(bytes, [2, 65]);
      if (++reads == 1) throw UsbTransportError('面板 USB 请求超时');
      return {
        'result': 'OK',
        'context': 4,
        'value': 1,
        'editable': false,
        'restriction': '当前运行状态禁止设置',
      };
    });
    final read = await device.readSetting(InverterSetting.outputPriority);
    expect(read.value, 1);
    expect(read.restriction, '当前运行状态禁止设置');
    expect(reads, 2);
  });

  test(
    'power submits once and waits for independently confirmed output',
    () async {
      final calls = <int>[];
      final device = Inverter((command, bytes) async {
        calls.add(command);
        if (command == 20) {
          expect(bytes, [2, 7, 0, 0, 0]);
          return {'result': 'OK', 'sequence': 5};
        }
        expect(command, 19);
        expect(bytes, [5, 0, 0, 0]);
        if (calls.length == 2) throw UsbTransportError('面板 USB 请求超时');
        return {'result': 'OK', 'context': 7, 'state': 5};
      });
      expect(
        (await device.controlOutput(enable: false, context: 7)).confirmed,
        isTrue,
      );
      expect(calls, [20, 19, 19]);
      final lost = Inverter((command, bytes) async {
        expect(command, 20);
        throw UsbTransportError('USB 断开');
      });
      expect(
        (await lost.controlOutput(enable: true, context: 7)).confirmed,
        isFalse,
      );
    },
  );

  test('missing acknowledgement never resends a parameter write', () async {
    var writes = 0;
    final device = Inverter((command, bytes) async {
      expect(command, 18);
      writes++;
      throw StateError('USB gone');
    });
    expect(
      await device.saveSetting(InverterSetting.outputPriority, 1, 0, 7, '3KU'),
      contains('设置结果未确认'),
    );
    expect(writes, 1);
  });

  test('displays mismatch and rejects a stale context', () async {
    final mismatch = Inverter(
      (command, bytes) async => command == 18
          ? {'result': 'OK', 'sequence': 15}
          : {'result': 'OK', 'context': 7, 'state': 4, 'value': 0},
    );
    expect(
      await mismatch.saveSetting(
        InverterSetting.outputPriority,
        1,
        0,
        7,
        '3KU',
      ),
      '回读不一致 · 当前 市电优先',
    );
    final stale = Inverter(
      (command, bytes) async => {'result': 'CONTEXT_CHANGED'},
    );
    await expectLater(
      stale.saveSetting(InverterSetting.outputPriority, 1, 0, 7, '3KU'),
      throwsStateError,
    );
  });
}
