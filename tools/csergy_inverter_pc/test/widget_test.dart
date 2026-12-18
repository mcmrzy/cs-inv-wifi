import 'package:csergy_inverter_pc/connection.dart';
import 'package:csergy_inverter_pc/inverter.dart';
import 'package:csergy_inverter_pc/main.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  testWidgets('empty workbench guides customers to a USB port', (tester) async {
    await tester.pumpWidget(CsergyApp(listPorts: () => []));
    await tester.pumpAndSettle();
    expect(find.text('暂无可用端口'), findsOneWidget);
    expect(find.text('负载功率'), findsNothing);

    await tester.tap(find.text('参数设置'));
    await tester.pumpAndSettle();
    expect(find.text('连接设备后设置参数'), findsOneWidget);
    await tester.tap(find.text('通信诊断'));
    await tester.pumpAndSettle();
    expect(find.textContaining('0x0039'), findsOneWidget);
  });

  testWidgets('legacy panel shows upgrade guidance and releases the port', (
    tester,
  ) async {
    var closed = false;
    await tester.pumpWidget(
      CsergyApp(
        listPorts: () => ['COM20'],
        open: (port) async => (
          inverter: Inverter((_, _) async => {'result': 'UNSUPPORTED'}),
          close: () async => closed = true,
        ),
      ),
    );
    await tester.pumpAndSettle();
    await tester.tap(find.text('连接设备'));
    await tester.pumpAndSettle();
    expect(find.textContaining('请升级到 0.4.78'), findsOneWidget);
    expect(find.textContaining('Bad state'), findsNothing);
    expect(closed, isTrue);
  });

  testWidgets(
    'connected view keeps zero values and confirms parameter writes',
    (tester) async {
      await tester.binding.setSurfaceSize(const Size(1280, 720));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      final calls = <int>[];
      await tester.pumpWidget(
        CsergyApp(
          listPorts: () => ['COM20'],
          open: (port) async => (
            inverter: Inverter((command, _) async {
              calls.add(command);
              return switch (command) {
                16 => {
                  'result': 'OK',
                  'product': 'CS-MB-PANEL',
                  'online': true,
                  'model': '3KU',
                  'firmware': '0.4.79',
                  'context': 1,
                  'grid_v': 232.5,
                  'grid_w': 113,
                  'output_w': 0,
                  'output_v': 231.1,
                  'pv_w': 1436,
                  'battery_v': 51.4,
                  'battery_w': 186,
                },
                17 => {
                  'result': 'OK',
                  'context': 1,
                  'value': 0,
                  'editable': true,
                },
                18 => {'result': 'OK', 'sequence': 10},
                19 => {'result': 'OK', 'context': 1, 'state': 5, 'value': 1},
                _ => throw ArgumentError.value(command),
              };
            }),
            close: () async {},
          ),
        ),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('连接设备'));
      await tester.pumpAndSettle();
      expect(find.text('3KU 逆变器'), findsOneWidget);
      expect(find.text('0 W'), findsOneWidget);
      expect(find.text('电池功率'), findsOneWidget);
      expect(find.text('186 W'), findsOneWidget);
      expect(find.text('电池电压  51.4 V'), findsOneWidget);

      await tester.tap(find.text('参数设置').first);
      await tester.pumpAndSettle();
      await tester.pump(const Duration(seconds: 5));
      expect(calls, [16]);
      await tester.tap(find.text('输出与模式'));
      await tester.pumpAndSettle();
      expect(calls, [16]);
      await tester.enterText(find.byType(TextField), '0x4101');
      await tester.pumpAndSettle();
      expect(calls, [16]);
      await tester.tap(find.text('输出频率'));
      await tester.pumpAndSettle();
      expect(calls, [16, 17]);
      await tester.tap(find.text('60 Hz'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('应用更改'));
      await tester.pumpAndSettle();
      expect(calls, [16, 17]);
      await tester.tap(find.text('确认修改'));
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 300));
      await tester.pumpAndSettle();
      expect(find.textContaining('设置已生效'), findsOneWidget);
      expect(calls, [16, 17, 18, 19]);
    },
  );

  testWidgets(
    'keeps the last sample during timeouts and reopens the same port',
    (tester) async {
      var opens = 0;
      var closes = 0;
      var requests = 0;
      await tester.binding.setSurfaceSize(const Size(1280, 720));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      await tester.pumpWidget(
        CsergyApp(
          listPorts: () => ['COM20'],
          open: (port) async {
            expect(port, 'COM20');
            final opened = ++opens;
            return (
              inverter: Inverter((command, _) async {
                expect(command, 16);
                requests++;
                if (opened == 1 && requests > 1) {
                  throw UsbTransportError('面板 USB 请求超时');
                }
                return {
                  'result': 'OK',
                  'product': 'CS-MB-PANEL',
                  'online': true,
                  'context': 1,
                  'model': '2KU',
                  'output_w': opened == 1 ? 120 : 325,
                  'battery_v': 14.7,
                  if (opened == 2) 'battery_w': 0,
                  'settings_api': 2,
                  'fault_1': 16,
                  'fault_2': 0,
                  'warn_1': 0,
                  'warn_2': 0,
                };
              }),
              close: () async => closes++,
            );
          },
        ),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('连接设备'));
      await tester.pumpAndSettle();
      expect(find.text('120 W'), findsOneWidget);
      expect(find.text('电池电压  14.7 V'), findsOneWidget);
      expect(find.bySemanticsLabel('面板未返回电池功率'), findsOneWidget);
      expect(find.text('0 W'), findsNothing);

      await tester.pump(const Duration(seconds: 3));
      await tester.pumpAndSettle();
      expect(find.text('上次有效读数'), findsOneWidget);
      expect(find.text('120 W'), findsOneWidget);
      expect(opens, 1);

      await tester.pump(const Duration(seconds: 3));
      await tester.pumpAndSettle();
      await tester.pump(const Duration(seconds: 3));
      await tester.pumpAndSettle();
      expect(opens, 2);
      expect(closes, 1);
      expect(find.text('325 W'), findsOneWidget);
      expect(find.text('0 W'), findsOneWidget);
      expect(find.text('上次有效读数'), findsNothing);

      await tester.tap(find.text('故障告警'));
      await tester.pumpAndSettle();
      expect(find.text('F05'), findsOneWidget);
      expect(find.text('过温'), findsOneWidget);

      await tester.tap(find.text('参数设置'));
      await tester.pumpAndSettle();
      expect(find.text('充电与电池'), findsOneWidget);
      expect(find.text('均衡充电'), findsOneWidget);
    },
  );

  testWidgets(
    'shows the device setting catalog and requires confirmation to stop output',
    (tester) async {
      await tester.binding.setSurfaceSize(const Size(1180, 670));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      final commands = <int>[];
      var output = 1;
      await tester.pumpWidget(
        CsergyApp(
          listPorts: () => ['COM20'],
          open: (_) async => (
            inverter: Inverter((command, _) async {
              commands.add(command);
              return switch (command) {
                16 => {
                  'result': 'OK',
                  'product': 'CS-MB-PANEL',
                  'online': true,
                  'context': 7,
                  'model': '2KU',
                  'settings_api': 3,
                  'settings_registers': '4102410a',
                  'power_output': output,
                  'power_options': output == 1 ? 2 : 1,
                  'output_v': output == 1 ? 230 : 0,
                },
                20 => {'result': 'OK', 'sequence': 8},
                19 => {
                  'result': 'OK',
                  'context': 7,
                  'state': 5,
                  'value': output = 0,
                },
                _ => throw ArgumentError.value(command),
              };
            }),
            close: () async {},
          ),
        ),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('连接设备'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('参数设置').first);
      await tester.pumpAndSettle();
      expect(find.text('输出与模式'), findsOneWidget);
      expect(find.text('系统功能'), findsNothing);
      await tester.tap(find.text('输出与模式'));
      await tester.pumpAndSettle();
      expect(find.text('输出优先级'), findsOneWidget);
      expect(find.text('输出频率'), findsNothing);
      expect(commands, [16]);

      await tester.tap(find.text('设备控制').first);
      await tester.pumpAndSettle();
      expect(find.text('230.0 V'), findsOneWidget);
      await tester.tap(find.text('关闭逆变器'));
      await tester.pumpAndSettle();
      expect(commands.where((command) => command == 20), isEmpty);
      await tester.tap(find.text('关闭逆变器').last);
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 300));
      await tester.pumpAndSettle();
      expect(commands.where((command) => command == 20), hasLength(1));
      expect(find.text('已验证交流输出停止。'), findsOneWidget);
      expect(find.text('无输出'), findsOneWidget);
    },
  );
}
