import 'package:csergy_inverter_pc/inverter.dart';
import 'package:csergy_inverter_pc/main.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

void main() {
  testWidgets(
    'expanded measurements survive scrolling and reopening the overview',
    (tester) async {
      await tester.binding.setSurfaceSize(const Size(1180, 620));
      addTearDown(() => tester.binding.setSurfaceSize(null));
      await tester.pumpWidget(
        CsergyApp(
          listPorts: () => ['COM20'],
          open: (_) async => (
            inverter: Inverter(
              (_, _) async => {
                'result': 'OK',
                'product': 'CS-MB-PANEL',
                'online': true,
                'context': 1,
                'model': '2KU',
                'settings_api': 2,
                'output_w': 100,
                'grid_a': 1.25,
                'battery_v': 14.7,
                'battery_pct': 60,
              },
            ),
            close: () async {},
          ),
        ),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('连接设备'));
      await tester.pumpAndSettle();
      await tester.ensureVisible(find.text('市电与负载'));
      await tester.tap(find.text('市电与负载'));
      await tester.pumpAndSettle();
      expect(find.text('1.25 A'), findsOneWidget);
      await tester.drag(
        find.byType(SingleChildScrollView).first,
        const Offset(0, -350),
      );
      await tester.pumpAndSettle();
      await tester.tap(find.text('参数设置'));
      await tester.pumpAndSettle();
      await tester.tap(find.text('运行概览').first);
      await tester.pumpAndSettle();
      expect(tester.takeException(), isNull);
      expect(find.text('1.25 A'), findsOneWidget);
    },
  );
}
