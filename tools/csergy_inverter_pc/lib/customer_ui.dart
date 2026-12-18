import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import 'alarms.dart';
import 'inverter.dart';

const ink = Color(0xff12263e);
const muted = Color(0xff53657b);
const line = Color(0xffdce5ef);
const blue = Color(0xff1565c0);
const canvas = Color(0xfff5f5f5);

ThemeData customerTheme() {
  final scheme = ColorScheme.fromSeed(
    seedColor: blue,
    primary: blue,
    onSurface: ink,
    surface: Colors.white,
  );
  final base = ThemeData(
    colorScheme: scheme,
    scaffoldBackgroundColor: canvas,
    fontFamily: 'Microsoft YaHei UI',
    useMaterial3: true,
  );
  final buttonShape = RoundedRectangleBorder(
    borderRadius: BorderRadius.circular(9),
  );
  return base.copyWith(
    textTheme: base.textTheme.apply(bodyColor: ink, displayColor: ink),
    filledButtonTheme: FilledButtonThemeData(
      style: FilledButton.styleFrom(
        shape: buttonShape,
        minimumSize: const Size(0, 44),
        padding: const EdgeInsets.symmetric(horizontal: 18),
      ),
    ),
    outlinedButtonTheme: OutlinedButtonThemeData(
      style: OutlinedButton.styleFrom(
        shape: buttonShape,
        minimumSize: const Size(0, 44),
        padding: const EdgeInsets.symmetric(horizontal: 14),
        side: const BorderSide(color: line),
        foregroundColor: ink,
      ),
    ),
    inputDecorationTheme: InputDecorationTheme(
      filled: true,
      fillColor: Colors.white,
      contentPadding: const EdgeInsets.symmetric(horizontal: 14, vertical: 13),
      border: OutlineInputBorder(borderRadius: BorderRadius.circular(9)),
      enabledBorder: OutlineInputBorder(
        borderRadius: BorderRadius.circular(9),
        borderSide: const BorderSide(color: line),
      ),
    ),
  );
}

const heading = TextStyle(
  fontSize: 22,
  fontWeight: FontWeight.w700,
  height: 1.35,
);
const bodyMuted = TextStyle(fontSize: 13, color: muted, height: 1.55);

enum StatusTone {
  neutral(muted, Color(0xffeaf0f7)),
  good(Color(0xff10694f), Color(0xffe8f7ee)),
  warning(Color(0xff93500d), Color(0xfffff1df));

  const StatusTone(this.ink, this.background);
  final Color ink;
  final Color background;
}

class WorkbenchSidebar extends StatelessWidget {
  const WorkbenchSidebar({
    super.key,
    required this.index,
    required this.destinations,
    required this.onNavigate,
  });

  final int index;
  final List<(String, IconData)> destinations;
  final ValueChanged<int> onNavigate;

  @override
  Widget build(BuildContext context) => Container(
    width: 212,
    decoration: const BoxDecoration(
      color: Colors.white,
      border: Border(right: BorderSide(color: line)),
    ),
    padding: const EdgeInsets.fromLTRB(14, 20, 14, 16),
    child: Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        const _Brand(),
        const SizedBox(height: 27),
        for (var i = 0; i < destinations.length; i++)
          Padding(
            padding: const EdgeInsets.only(bottom: 6),
            child: _NavItem(
              label: destinations[i].$1,
              icon: destinations[i].$2,
              active: index == i,
              onTap: () => onNavigate(i),
            ),
          ),
        const Spacer(),
        const Divider(color: line),
        const Padding(
          padding: EdgeInsets.fromLTRB(12, 6, 12, 0),
          child: Text('Windows · USB 直连', style: bodyMuted),
        ),
      ],
    ),
  );
}

class _Brand extends StatelessWidget {
  const _Brand();

  @override
  Widget build(BuildContext context) => Padding(
    padding: const EdgeInsets.symmetric(horizontal: 5),
    child: Row(
      children: [
        Image.asset(
          'assets/csergy_brand.png',
          width: 44,
          height: 44,
          excludeFromSemantics: true,
        ),
        const SizedBox(width: 8),
        const Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Text(
              'CSERGY',
              style: TextStyle(
                fontSize: 18,
                letterSpacing: 1.15,
                fontWeight: FontWeight.w800,
                color: Color(0xff074281),
              ),
            ),
            Text('逆变器助手', style: bodyMuted),
          ],
        ),
      ],
    ),
  );
}

class _NavItem extends StatelessWidget {
  const _NavItem({
    required this.label,
    required this.icon,
    required this.active,
    required this.onTap,
  });

  final String label;
  final IconData icon;
  final bool active;
  final VoidCallback onTap;

  @override
  Widget build(BuildContext context) {
    const shape = RoundedRectangleBorder(
      borderRadius: BorderRadius.all(Radius.circular(9)),
    );
    return Semantics(
      selected: active,
      child: Material(
        color: active ? const Color(0xffeaf2ff) : Colors.transparent,
        shape: shape,
        child: InkWell(
          customBorder: shape,
          onTap: onTap,
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 13, vertical: 13),
            child: Row(
              children: [
                Icon(icon, color: active ? blue : muted, size: 20),
                const SizedBox(width: 12),
                Text(
                  label,
                  style: TextStyle(
                    color: active ? blue : ink,
                    fontWeight: active ? FontWeight.w700 : FontWeight.w500,
                  ),
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class WorkbenchHeader extends StatelessWidget {
  const WorkbenchHeader({
    super.key,
    required this.title,
    required this.status,
    required this.tone,
    required this.compact,
  });

  final String title, status;
  final StatusTone tone;
  final bool compact;

  @override
  Widget build(BuildContext context) => Container(
    height: 69,
    decoration: const BoxDecoration(
      color: Colors.white,
      border: Border(bottom: BorderSide(color: line)),
    ),
    padding: EdgeInsets.symmetric(horizontal: compact ? 20 : 32),
    child: Row(
      children: [
        Expanded(
          child: Text(
            title,
            maxLines: 1,
            overflow: TextOverflow.ellipsis,
            style: heading,
          ),
        ),
        DecoratedBox(
          decoration: BoxDecoration(
            color: tone.background,
            borderRadius: BorderRadius.circular(24),
          ),
          child: Padding(
            padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 7),
            child: Row(
              children: [
                Icon(Icons.circle, size: 7, color: tone.ink),
                const SizedBox(width: 7),
                Text(
                  status,
                  style: TextStyle(
                    fontSize: 12,
                    fontWeight: FontWeight.w700,
                    color: tone.ink,
                  ),
                ),
              ],
            ),
          ),
        ),
      ],
    ),
  );
}

class _Surface extends StatelessWidget {
  const _Surface({
    required this.child,
    this.padding = const EdgeInsets.all(22),
  });

  final Widget child;
  final EdgeInsetsGeometry padding;

  @override
  Widget build(BuildContext context) => Container(
    padding: padding,
    decoration: BoxDecoration(
      color: Colors.white,
      border: Border.all(color: line),
      borderRadius: BorderRadius.circular(16),
    ),
    child: child,
  );
}

class Notice extends StatelessWidget {
  const Notice({super.key, required this.message, required this.tone});

  final String message;
  final StatusTone tone;

  @override
  Widget build(BuildContext context) => Semantics(
    liveRegion: true,
    child: Container(
      width: double.infinity,
      padding: const EdgeInsets.all(13),
      decoration: BoxDecoration(
        color: tone.background,
        borderRadius: BorderRadius.circular(9),
      ),
      child: Row(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Icon(
            tone == StatusTone.good
                ? Icons.check_circle_outline
                : Icons.info_outline,
            size: 19,
            color: tone.ink,
          ),
          const SizedBox(width: 9),
          Expanded(
            child: Text(
              message,
              style: TextStyle(color: tone.ink, height: 1.4, fontSize: 13),
            ),
          ),
        ],
      ),
    ),
  );
}

class ConnectCard extends StatelessWidget {
  const ConnectCard({
    super.key,
    required this.ports,
    required this.port,
    required this.busy,
    required this.issue,
    required this.onSelect,
    required this.onScan,
    required this.onConnect,
  });

  final List<String> ports;
  final String? port, issue;
  final bool busy;
  final ValueChanged<String?> onSelect;
  final VoidCallback onScan, onConnect;

  @override
  Widget build(BuildContext context) => Column(
    crossAxisAlignment: CrossAxisAlignment.stretch,
    children: [
      const _ConnectionGuide(),
      const SizedBox(height: 18),
      _Surface(
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            const Text('连接面板', style: heading),
            const SizedBox(height: 5),
            const Text('把 USB 数据线插到面板，选中它在电脑上显示的端口。', style: bodyMuted),
            const SizedBox(height: 18),
            Wrap(
              spacing: 10,
              runSpacing: 10,
              crossAxisAlignment: WrapCrossAlignment.center,
              children: [
                SizedBox(
                  width: 212,
                  child: DropdownButtonFormField<String>(
                    key: ValueKey(port),
                    initialValue: port,
                    isExpanded: true,
                    decoration: const InputDecoration(labelText: 'USB 端口'),
                    hint: Text(ports.isEmpty ? '暂无可用端口' : '请选择端口'),
                    items: [
                      for (final value in ports)
                        DropdownMenuItem(value: value, child: Text(value)),
                    ],
                    onChanged: ports.isEmpty || busy ? null : onSelect,
                  ),
                ),
                OutlinedButton.icon(
                  onPressed: busy ? null : onScan,
                  icon: const Icon(Icons.refresh, size: 18),
                  label: const Text('查找端口'),
                ),
                FilledButton.icon(
                  onPressed: busy || port == null ? null : onConnect,
                  icon: const Icon(Icons.link, size: 20),
                  label: Text(busy ? '正在连接…' : '连接设备'),
                ),
              ],
            ),
            if (issue case final message?) ...[
              const SizedBox(height: 16),
              Notice(message: message, tone: StatusTone.warning),
            ] else if (ports.isEmpty) ...[
              const SizedBox(height: 16),
              const Text('插好数据线后，点击「查找端口」。', style: bodyMuted),
            ],
          ],
        ),
      ),
      const SizedBox(height: 16),
      const Padding(
        padding: EdgeInsets.symmetric(horizontal: 2),
        child: Text('适用于面板固件 0.4.78 及以上版本。', style: bodyMuted),
      ),
    ],
  );
}

class _ConnectionGuide extends StatelessWidget {
  const _ConnectionGuide();

  @override
  Widget build(BuildContext context) => Container(
    padding: const EdgeInsets.symmetric(horizontal: 26, vertical: 24),
    decoration: BoxDecoration(
      gradient: const LinearGradient(
        colors: [Color(0xff102d53), Color(0xff153e71), Color(0xff12589b)],
      ),
      borderRadius: BorderRadius.circular(16),
    ),
    child: LayoutBuilder(
      builder: (context, bounds) {
        const copy = Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          mainAxisSize: MainAxisSize.min,
          children: [
            Text(
              '逆变器 USB 直连',
              style: TextStyle(
                fontSize: 25,
                fontWeight: FontWeight.w700,
                color: Colors.white,
                height: 1.3,
              ),
            ),
            SizedBox(height: 9),
            Text(
              '通过面板查看市电、光伏、负载和电池数据，\n也可读取和修改设备参数。',
              style: TextStyle(
                color: Color(0xffe1ebfb),
                fontSize: 14,
                height: 1.6,
              ),
            ),
          ],
        );
        if (bounds.maxWidth < 610) return copy;
        return const Row(
          children: [
            Expanded(child: copy),
            _LinkNode(icon: Icons.desktop_windows_outlined, label: '电脑'),
            SizedBox(width: 98, child: _LinkWire()),
            _LinkNode(icon: Icons.developer_board_outlined, label: '逆变器面板'),
          ],
        );
      },
    ),
  );
}

class _LinkNode extends StatelessWidget {
  const _LinkNode({required this.icon, required this.label});

  final IconData icon;
  final String label;

  @override
  Widget build(BuildContext context) => SizedBox(
    width: 108,
    child: Column(
      children: [
        Container(
          width: 66,
          height: 62,
          decoration: BoxDecoration(
            color: const Color(0x227bccff),
            border: Border.all(color: const Color(0x69bde7ff)),
            borderRadius: BorderRadius.circular(14),
          ),
          child: Icon(icon, size: 30, color: const Color(0xfff4faff)),
        ),
        const SizedBox(height: 8),
        Text(label, style: const TextStyle(color: Colors.white, fontSize: 12)),
      ],
    ),
  );
}

class _LinkWire extends StatelessWidget {
  const _LinkWire();

  @override
  Widget build(BuildContext context) => Padding(
    padding: const EdgeInsets.only(bottom: 22),
    child: Column(
      mainAxisSize: MainAxisSize.min,
      children: [
        const Text(
          'USB',
          style: TextStyle(fontSize: 11, color: Color(0xffe2f3ff)),
        ),
        const SizedBox(height: 4),
        Container(height: 1, color: const Color(0xa0bde7ff)),
      ],
    ),
  );
}

class DeviceSummary extends StatelessWidget {
  const DeviceSummary({
    super.key,
    required this.port,
    required this.model,
    required this.mode,
    required this.firmware,
    required this.onDisconnect,
  });

  final String port;
  final String? model, mode, firmware;
  final VoidCallback? onDisconnect;

  @override
  Widget build(BuildContext context) => _Surface(
    padding: const EdgeInsets.symmetric(horizontal: 21, vertical: 15),
    child: Wrap(
      alignment: WrapAlignment.spaceBetween,
      crossAxisAlignment: WrapCrossAlignment.center,
      runSpacing: 12,
      spacing: 20,
      children: [
        Row(
          mainAxisSize: MainAxisSize.min,
          children: [
            const _IconTile(icon: Icons.developer_board_outlined, color: blue),
            const SizedBox(width: 12),
            Flexible(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    model == null ? '逆变器 · 机型待识别' : '$model 逆变器',
                    style: heading,
                  ),
                  Wrap(
                    spacing: 12,
                    runSpacing: 4,
                    children: [
                      Text('$port · USB', style: bodyMuted),
                      if (firmware != null)
                        Text('面板 $firmware', style: bodyMuted),
                      if (mode != null) Text('运行模式  $mode', style: bodyMuted),
                    ],
                  ),
                ],
              ),
            ),
          ],
        ),
        OutlinedButton.icon(
          onPressed: onDisconnect,
          icon: const Icon(Icons.link_off, size: 18),
          label: const Text('断开连接'),
        ),
      ],
    ),
  );
}

class _IconTile extends StatelessWidget {
  const _IconTile({required this.icon, required this.color});

  final IconData icon;
  final Color color;

  @override
  Widget build(BuildContext context) => DecoratedBox(
    decoration: BoxDecoration(
      color: color.withValues(alpha: .10),
      borderRadius: BorderRadius.circular(11),
    ),
    child: Padding(
      padding: const EdgeInsets.all(10),
      child: Icon(icon, color: color, size: 22),
    ),
  );
}

class EmptyPanel extends StatelessWidget {
  const EmptyPanel({
    super.key,
    required this.icon,
    required this.title,
    required this.detail,
    required this.action,
  });

  final IconData icon;
  final String title, detail;
  final Widget action;

  @override
  Widget build(BuildContext context) => SizedBox(
    width: double.infinity,
    child: _Surface(
      padding: const EdgeInsets.symmetric(horizontal: 22, vertical: 32),
      child: Column(
        mainAxisSize: MainAxisSize.min,
        children: [
          _IconTile(icon: icon, color: blue),
          const SizedBox(height: 13),
          Text(title, style: heading, textAlign: TextAlign.center),
          const SizedBox(height: 5),
          Text(detail, style: bodyMuted, textAlign: TextAlign.center),
          const SizedBox(height: 17),
          action,
        ],
      ),
    ),
  );
}

class LiveMeasurements extends StatelessWidget {
  const LiveMeasurements({
    super.key,
    required this.metrics,
    required this.stale,
    required this.updatedAt,
    required this.polling,
    required this.onPolling,
    required this.onRefresh,
  });

  final Map<String, String> metrics;
  final bool stale;
  final DateTime? updatedAt;
  final bool polling;
  final ValueChanged<bool> onPolling;
  final VoidCallback? onRefresh;

  @override
  Widget build(BuildContext context) {
    final time = updatedAt;
    final clock = time == null
        ? null
        : MaterialLocalizations.of(context).formatTimeOfDay(
            TimeOfDay.fromDateTime(time),
            alwaysUse24HourFormat: true,
          );
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Wrap(
          alignment: WrapAlignment.spaceBetween,
          crossAxisAlignment: WrapCrossAlignment.center,
          spacing: 16,
          runSpacing: 8,
          children: [
            Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(stale ? '上次有效读数' : '实时数据', style: heading),
                if (time != null)
                  Text(
                    '更新于 $clock:'
                    '${time.second.toString().padLeft(2, '0')}',
                    style: bodyMuted,
                  ),
              ],
            ),
            Wrap(
              crossAxisAlignment: WrapCrossAlignment.center,
              spacing: 8,
              children: [
                const Text('自动刷新', style: bodyMuted),
                Semantics(
                  label: '自动刷新',
                  child: Switch(value: polling, onChanged: onPolling),
                ),
                OutlinedButton.icon(
                  onPressed: onRefresh,
                  icon: const Icon(Icons.refresh, size: 18),
                  label: const Text('刷新数据'),
                ),
              ],
            ),
          ],
        ),
        const SizedBox(height: 13),
        LayoutBuilder(
          builder: (context, bounds) {
            final columns = bounds.maxWidth >= 860
                ? 4
                : bounds.maxWidth >= 365
                ? 2
                : 1;
            final width = (bounds.maxWidth - (columns - 1) * 12) / columns;
            return Wrap(
              spacing: 12,
              runSpacing: 12,
              children: [
                for (final (title, icon, color, primary, secondary)
                    in _metricGroups)
                  SizedBox(
                    width: width,
                    child: _MetricCard(
                      title: title,
                      icon: icon,
                      color: color,
                      primary: (primary, metrics[primary]),
                      secondary: secondary == null
                          ? null
                          : (secondary, metrics[secondary]),
                    ),
                  ),
              ],
            );
          },
        ),
        if (_detailGroups.values
            .expand((labels) => labels)
            .any(metrics.containsKey)) ...[
          const SizedBox(height: 20),
          _MeasurementDetails(metrics: metrics),
        ],
      ],
    );
  }
}

const _detailGroups = {
  '市电与负载': ['市电电流', '市电频率', '负载电流', '输出频率', '负载视在功率', '负载比例'],
  '光伏与发电量': [
    '光伏 1 电压',
    '光伏 1 电流',
    '光伏 1 功率',
    '光伏 2 电压',
    '光伏 2 电流',
    '光伏 2 功率',
    '今日发电量',
    '累计发电量',
  ],
  '电池与温度': ['电池电量', '电池电流', '电池功率', '逆变器温度'],
};

class _MeasurementDetails extends StatelessWidget {
  const _MeasurementDetails({required this.metrics});

  final Map<String, String> metrics;

  @override
  Widget build(BuildContext context) => _Surface(
    child: Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        const Text('运行明细', style: heading),
        const SizedBox(height: 8),
        for (final group in _detailGroups.entries)
          if (group.value.any(metrics.containsKey))
            ExpansionTile(
              key: PageStorageKey(('measurement', group.key)),
              tilePadding: EdgeInsets.zero,
              shape: const Border(bottom: BorderSide(color: line)),
              collapsedShape: const Border(bottom: BorderSide(color: line)),
              title: Text(group.key),
              children: [
                for (final name in group.value)
                  if (metrics[name] case final value?)
                    _DetailRow(label: name, value: value),
              ],
            ),
      ],
    ),
  );
}

class _DetailRow extends StatelessWidget {
  const _DetailRow({required this.label, required this.value});

  final String label, value;

  @override
  Widget build(BuildContext context) => Padding(
    padding: const EdgeInsets.symmetric(vertical: 10),
    child: Row(
      children: [
        Expanded(child: Text(label, style: bodyMuted)),
        Flexible(child: Text(value, textAlign: TextAlign.end)),
      ],
    ),
  );
}

const _metricGroups = [
  ('市电', Icons.electrical_services_outlined, blue, '市电功率', '市电电压'),
  ('光伏', Icons.wb_sunny_outlined, Color(0xff986114), '光伏功率', null),
  ('负载', Icons.bolt_outlined, Color(0xff644bb3), '负载功率', '负载电压'),
  (
    '电池',
    Icons.battery_charging_full_outlined,
    Color(0xff0f795d),
    '电池功率',
    '电池电压',
  ),
];

class _MetricCard extends StatelessWidget {
  const _MetricCard({
    required this.title,
    required this.icon,
    required this.color,
    required this.primary,
    required this.secondary,
  });

  final String title;
  final IconData icon;
  final Color color;
  final (String, String?) primary;
  final (String, String?)? secondary;

  @override
  Widget build(BuildContext context) => _Surface(
    padding: const EdgeInsets.all(16),
    child: Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        Row(
          children: [
            _IconTile(icon: icon, color: color),
            const SizedBox(width: 9),
            Text(
              title,
              style: const TextStyle(fontSize: 15, fontWeight: FontWeight.w700),
            ),
          ],
        ),
        const SizedBox(height: 16),
        Text(primary.$1, style: bodyMuted),
        FittedBox(
          fit: BoxFit.scaleDown,
          alignment: Alignment.centerLeft,
          child: Text(
            primary.$2 ?? '—',
            semanticsLabel: primary.$2 == null ? '面板未返回${primary.$1}' : null,
            style: const TextStyle(
              fontSize: 33,
              fontWeight: FontWeight.w700,
              fontFeatures: [FontFeature.tabularFigures()],
            ),
          ),
        ),
        const Divider(color: line, height: 19),
        if (secondary case final field?)
          Text('${field.$1}  ${field.$2 ?? '—'}', style: bodyMuted)
        else if (primary.$2 == null)
          const Text('暂无数据', style: bodyMuted)
        else
          const SizedBox(height: 20),
      ],
    ),
  );
}

class ParameterPanel extends StatefulWidget {
  const ParameterPanel({
    super.key,
    required this.linked,
    required this.online,
    required this.busy,
    required this.model,
    required this.setting,
    required this.settings,
    required this.options,
    required this.display,
    required this.expanded,
    required this.current,
    required this.draft,
    required this.editable,
    required this.notice,
    required this.success,
    required this.onConnect,
    required this.onDraft,
    required this.onRead,
    required this.onSave,
  });

  final bool linked, online, busy, editable, success, expanded;
  final String? model, notice, display;
  final InverterSetting setting;
  final List<InverterSetting> settings;
  final List<int> options;
  final int? current, draft;
  final VoidCallback onConnect, onSave;
  final ValueChanged<InverterSetting> onRead;
  final ValueChanged<int> onDraft;

  @override
  State<ParameterPanel> createState() => _ParameterPanelState();
}

class _ParameterPanelState extends State<ParameterPanel> {
  final search = TextEditingController();
  SettingGroup? category;
  InverterSetting? opened;

  @override
  void dispose() {
    search.dispose();
    super.dispose();
  }

  void selectCategory(SettingGroup? group) {
    setState(() {
      search.clear();
      category = group;
      opened = null;
    });
  }

  void toggleParameter(InverterSetting item) {
    final show = opened != item;
    setState(() => opened = show ? item : null);
    if (show && widget.online) widget.onRead(item);
  }

  @override
  Widget build(BuildContext context) {
    if (!widget.linked) {
      return EmptyPanel(
        icon: Icons.tune,
        title: '连接设备后设置参数',
        detail: '连接后可查看当前机型的参数。',
        action: FilledButton.icon(
          onPressed: widget.onConnect,
          icon: const Icon(Icons.link),
          label: const Text('去连接'),
        ),
      );
    }

    final query = search.text.trim().toLowerCase();
    final groups = <SettingGroup, List<InverterSetting>>{};
    for (final item in widget.settings) {
      final matches =
          item.label.toLowerCase().contains(query) ||
          item.group.label.toLowerCase().contains(query) ||
          '0x${item.address.toRadixString(16)}'.contains(query);
      if (query.isNotEmpty
          ? matches
          : category == null || category == item.group) {
        (groups[item.group] ??= []).add(item);
      }
    }
    final directory = query.isEmpty && category == null;
    final selectedCategory = query.isEmpty ? category : null;

    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        _Surface(
          padding: const EdgeInsets.all(16),
          child: Row(
            children: [
              const _IconTile(icon: Icons.tune_rounded, color: blue),
              const SizedBox(width: 12),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    const Text('逆变器参数', style: heading),
                    Text(
                      [
                        widget.model ?? '机型待识别',
                        if (widget.settings.isNotEmpty)
                          '${widget.settings.length} 项参数',
                      ].join(' · '),
                      style: bodyMuted,
                    ),
                  ],
                ),
              ),
            ],
          ),
        ),
        if (!widget.expanded || !widget.online) ...[
          const SizedBox(height: 12),
          Notice(
            message: widget.online ? '当前面板版本可使用三项基础参数。' : '等待设备通信恢复后读取参数。',
            tone: StatusTone.neutral,
          ),
        ],
        const SizedBox(height: 14),
        TextField(
          controller: search,
          enabled: !widget.busy,
          onChanged: (_) => setState(() => opened = null),
          decoration: InputDecoration(
            hintText: '搜索参数',
            prefixIcon: const Icon(Icons.search_rounded),
            suffixIcon: search.text.isEmpty
                ? null
                : IconButton(
                    tooltip: '清空搜索',
                    icon: const Icon(Icons.close),
                    onPressed: widget.busy
                        ? null
                        : () => setState(() {
                            search.clear();
                            opened = null;
                          }),
                  ),
          ),
        ),
        if (selectedCategory != null)
          Align(
            alignment: Alignment.centerLeft,
            child: TextButton.icon(
              onPressed: widget.busy ? null : () => selectCategory(null),
              icon: const Icon(Icons.arrow_back_rounded, size: 18),
              label: const Text('全部分类'),
            ),
          )
        else
          const SizedBox(height: 16),
        if (groups.isEmpty)
          Notice(
            message: query.isNotEmpty
                ? '未找到匹配的参数。'
                : widget.settings.isEmpty
                ? '等待面板确认可用参数。'
                : '当前机型没有此分类的参数。',
            tone: StatusTone.neutral,
          )
        else if (directory)
          _settingsCard([
            for (final entry in groups.entries)
              _groupTile(
                entry.key,
                entry.value,
                onTap: widget.busy ? null : () => selectCategory(entry.key),
              ),
          ])
        else
          for (final entry in groups.entries) ...[
            _settingsCard([
              _groupTile(entry.key, entry.value),
              for (final item in entry.value) _parameterRow(item),
            ]),
            const SizedBox(height: 12),
          ],
      ],
    );
  }

  Widget _settingsCard(List<Widget> children) => Card(
    margin: EdgeInsets.zero,
    elevation: 0,
    clipBehavior: Clip.antiAlias,
    color: Colors.white,
    shape: RoundedRectangleBorder(
      borderRadius: BorderRadius.circular(16),
      side: const BorderSide(color: line),
    ),
    child: Column(
      children: [
        for (var index = 0; index < children.length; index++) ...[
          if (index > 0)
            const Divider(height: 1, indent: 16, endIndent: 16, color: line),
          children[index],
        ],
      ],
    ),
  );

  Widget _groupTile(
    SettingGroup group,
    List<InverterSetting> items, {
    VoidCallback? onTap,
  }) {
    final (icon, color) = switch (group) {
      SettingGroup.output => (Icons.power_outlined, blue),
      SettingGroup.battery => (
        Icons.battery_charging_full_outlined,
        const Color(0xff00796b),
      ),
      SettingGroup.equalize => (Icons.balance_rounded, const Color(0xff3949ab)),
      SettingGroup.parallel => (Icons.hub_outlined, const Color(0xff3949ab)),
      SettingGroup.dualOutput => (
        Icons.electrical_services_rounded,
        const Color(0xff00838f),
      ),
      SettingGroup.generator => (
        Icons.local_gas_station_outlined,
        const Color(0xffaa5600),
      ),
      SettingGroup.bms => (Icons.cable_rounded, const Color(0xff00838f)),
      SettingGroup.system => (Icons.settings_outlined, const Color(0xff7b1fa2)),
    };
    return ListTile(
      contentPadding: const EdgeInsets.symmetric(horizontal: 16, vertical: 3),
      leading: _IconTile(icon: icon, color: color),
      title: Text(
        group.label,
        style: const TextStyle(fontWeight: FontWeight.w600),
      ),
      subtitle: Text(
        onTap == null
            ? '${items.length} 项参数'
            : items.take(3).map((item) => item.label).join(' · '),
        style: bodyMuted,
      ),
      trailing: onTap == null ? null : const Icon(Icons.chevron_right_rounded),
      onTap: onTap,
    );
  }

  Widget _parameterRow(InverterSetting item) {
    final show = opened == item;
    final selected = widget.setting == item;
    final current = selected ? widget.current : null;
    final value = current == null
        ? null
        : widget.display ?? item.format(current, widget.model);
    return Column(
      key: ValueKey(item),
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        ListTile(
          contentPadding: const EdgeInsets.symmetric(horizontal: 18),
          title: Text(item.label),
          subtitle: show && widget.busy && current == null
              ? const Text('正在与设备通信…', style: bodyMuted)
              : null,
          trailing: Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              if (value != null) ...[
                ConstrainedBox(
                  constraints: const BoxConstraints(maxWidth: 136),
                  child: Text(
                    value,
                    maxLines: 2,
                    overflow: TextOverflow.ellipsis,
                    textAlign: TextAlign.end,
                    style: const TextStyle(
                      color: blue,
                      fontWeight: FontWeight.w600,
                    ),
                  ),
                ),
                const SizedBox(width: 8),
              ],
              Icon(
                show ? Icons.expand_less : Icons.chevron_right_rounded,
                color: muted,
              ),
            ],
          ),
          onTap: widget.busy ? null : () => toggleParameter(item),
        ),
        if (show) _parameterEditor(item, selected, current),
      ],
    );
  }

  Widget _parameterEditor(InverterSetting item, bool selected, int? current) {
    final editable =
        selected &&
        widget.editable &&
        current != null &&
        widget.options.isNotEmpty;
    final ready =
        editable && widget.online && widget.model != null && !widget.busy;
    return Padding(
      padding: const EdgeInsets.fromLTRB(18, 0, 18, 16),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          if (editable) ...[
            const Text('设置为', style: bodyMuted),
            const SizedBox(height: 7),
            if (widget.options.length > 6)
              ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 300),
                child: DropdownMenu<int>(
                  key: ValueKey((item, widget.options)),
                  expandedInsets: EdgeInsets.zero,
                  menuHeight: 320,
                  enabled: ready,
                  enableFilter: true,
                  requestFocusOnTap: true,
                  initialSelection: widget.options.contains(widget.draft)
                      ? widget.draft
                      : null,
                  hintText: '搜索或选择新值',
                  dropdownMenuEntries: [
                    for (final option in widget.options)
                      DropdownMenuEntry(
                        value: option,
                        label: item.format(option, widget.model),
                      ),
                  ],
                  onSelected: (value) {
                    if (ready && value != null) widget.onDraft(value);
                  },
                ),
              )
            else
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: [
                  for (final option in widget.options)
                    ChoiceChip(
                      label: Text(item.format(option, widget.model)),
                      selected: widget.draft == option,
                      onSelected: ready ? (_) => widget.onDraft(option) : null,
                    ),
                ],
              ),
            const SizedBox(height: 10),
          ],
          if (selected && widget.notice != null) ...[
            Notice(
              message: widget.notice!,
              tone: widget.success ? StatusTone.good : StatusTone.neutral,
            ),
            const SizedBox(height: 10),
          ],
          Wrap(
            spacing: 10,
            runSpacing: 8,
            children: [
              if (editable)
                FilledButton(
                  onPressed:
                      ready && widget.draft != null && widget.draft != current
                      ? widget.onSave
                      : null,
                  child: const Text('应用更改'),
                ),
              OutlinedButton.icon(
                onPressed: widget.online && !widget.busy
                    ? () => widget.onRead(item)
                    : null,
                icon: const Icon(Icons.refresh, size: 18),
                label: Text(current == null ? '读取当前值' : '重新读取'),
              ),
            ],
          ),
        ],
      ),
    );
  }
}

class DiagnosticsPanel extends StatelessWidget {
  const DiagnosticsPanel({
    super.key,
    required this.linked,
    required this.port,
    required this.issue,
    required this.online,
    required this.fields,
    required this.onConnect,
    required this.onRefresh,
  });

  final bool linked, online;
  final String? port, issue;
  final Map<String, Object?> fields;
  final VoidCallback onConnect;
  final VoidCallback? onRefresh;

  @override
  Widget build(BuildContext context) {
    final entries = {
      'USB 端口': linked ? port : null,
      '逆变器通信': linked ? (online ? '在线' : '无实时数据') : null,
      ...fields,
    };
    return _Surface(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Wrap(
            alignment: WrapAlignment.spaceBetween,
            crossAxisAlignment: WrapCrossAlignment.center,
            spacing: 16,
            runSpacing: 12,
            children: [
              const Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text('连接详情', style: heading),
                  SizedBox(height: 4),
                  Text('查看面板版本、逆变器机型和通信状态。', style: bodyMuted),
                ],
              ),
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: [
                  if (linked)
                    OutlinedButton.icon(
                      onPressed: () async {
                        final text = entries.entries
                            .map(
                              (entry) => '${entry.key}  ${entry.value ?? '—'}',
                            )
                            .join('\n');
                        await Clipboard.setData(ClipboardData(text: text));
                        if (!context.mounted) return;
                        ScaffoldMessenger.of(context).showSnackBar(
                          const SnackBar(content: Text('已复制诊断信息')),
                        );
                      },
                      icon: const Icon(Icons.copy, size: 18),
                      label: const Text('复制诊断'),
                    ),
                  OutlinedButton.icon(
                    onPressed: linked ? onRefresh : onConnect,
                    icon: Icon(linked ? Icons.refresh : Icons.link, size: 18),
                    label: Text(linked ? '更新详情' : '去连接'),
                  ),
                ],
              ),
            ],
          ),
          if (issue case final message?) ...[
            const SizedBox(height: 14),
            Notice(message: message, tone: StatusTone.warning),
          ],
          const SizedBox(height: 12),
          for (final entry in entries.entries) ...[
            const Divider(color: line, height: 1),
            Padding(
              padding: const EdgeInsets.symmetric(vertical: 11, horizontal: 2),
              child: Row(
                children: [
                  Expanded(child: Text(entry.key, style: bodyMuted)),
                  Flexible(
                    child: Text(
                      entry.value?.toString() ?? '—',
                      textAlign: TextAlign.end,
                    ),
                  ),
                ],
              ),
            ),
          ],
        ],
      ),
    );
  }
}

class AlarmPanel extends StatelessWidget {
  const AlarmPanel({
    super.key,
    required this.linked,
    required this.online,
    required this.supported,
    required this.snapshot,
    required this.onConnect,
    required this.onRefresh,
  });

  final bool linked, online, supported;
  final Map<String, Object?> snapshot;
  final VoidCallback onConnect;
  final VoidCallback? onRefresh;

  @override
  Widget build(BuildContext context) {
    if (!linked) {
      return EmptyPanel(
        icon: Icons.notifications_none,
        title: '连接设备后查看告警',
        detail: '查看逆变器当前报告的故障和告警。',
        action: FilledButton(onPressed: onConnect, child: const Text('去连接')),
      );
    }
    final (known, active) = online
        ? activeAlarms(snapshot)
        : (0, <(String, String)>[]);
    return _Surface(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Wrap(
            alignment: WrapAlignment.spaceBetween,
            runSpacing: 8,
            spacing: 12,
            crossAxisAlignment: WrapCrossAlignment.center,
            children: [
              const Text('当前故障与告警', style: heading),
              OutlinedButton.icon(
                onPressed: onRefresh,
                icon: const Icon(Icons.refresh, size: 18),
                label: const Text('刷新告警'),
              ),
            ],
          ),
          const SizedBox(height: 16),
          if (!supported)
            const Notice(
              message: '查看当前告警需要面板固件 0.4.80 或更新版本。',
              tone: StatusTone.neutral,
            )
          else if (known < 4)
            Notice(
              message: known == 0 ? '暂未获得有效告警数据。' : '部分告警数据未收到，以下为已收到的故障和告警。',
              tone: StatusTone.warning,
            )
          else if (active.isEmpty)
            const Notice(message: '设备当前未报告故障或告警。', tone: StatusTone.good),
          for (final (code, name) in active)
            _DetailRow(label: name, value: code),
        ],
      ),
    );
  }
}

class PowerPanel extends StatelessWidget {
  const PowerPanel({
    super.key,
    required this.linked,
    required this.online,
    required this.supported,
    required this.model,
    required this.mode,
    required this.voltage,
    required this.output,
    required this.action,
    required this.pending,
    required this.notice,
    required this.confirmed,
    required this.onConnect,
    required this.onRefresh,
    required this.onPower,
  });

  final bool linked, online, supported, pending, confirmed;
  final int? output, action;
  final String? model, mode, voltage, notice;
  final VoidCallback onConnect;
  final VoidCallback? onRefresh;
  final ValueChanged<int> onPower;

  @override
  Widget build(BuildContext context) {
    if (!linked) {
      return EmptyPanel(
        icon: Icons.power_settings_new,
        title: '连接设备后可控制输出',
        detail: '连接后会显示当前交流输出和可执行的操作。',
        action: FilledButton(onPressed: onConnect, child: const Text('去连接')),
      );
    }
    return _Surface(
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.stretch,
        children: [
          Wrap(
            spacing: 12,
            runSpacing: 8,
            alignment: WrapAlignment.spaceBetween,
            crossAxisAlignment: WrapCrossAlignment.center,
            children: [
              Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  const Text('逆变器开关机', style: heading),
                  Text(model ?? '机型待识别', style: bodyMuted),
                ],
              ),
              OutlinedButton.icon(
                onPressed: onRefresh,
                icon: const Icon(Icons.refresh, size: 18),
                label: const Text('刷新状态'),
              ),
            ],
          ),
          const SizedBox(height: 12),
          _DetailRow(
            label: '交流输出',
            value: switch (output) {
              1 => '有输出',
              0 => '无输出',
              _ => '待确认',
            },
          ),
          _DetailRow(label: '输出电压', value: voltage ?? '—'),
          _DetailRow(label: '运行模式', value: online ? mode ?? '—' : '—'),
          const SizedBox(height: 12),
          if (!supported)
            const Notice(
              message: '设备控制需要面板固件 0.4.81 或更新版本。',
              tone: StatusTone.neutral,
            )
          else if (pending)
            const Notice(
              message: '正在执行操作，等待验证实际交流输出。',
              tone: StatusTone.neutral,
            )
          else if (online && (action == 1 || action == 2))
            Align(
              alignment: Alignment.centerLeft,
              child: FilledButton.icon(
                onPressed: () => onPower(action!),
                icon: const Icon(Icons.power_settings_new),
                label: Text(action == 1 ? '开启逆变器' : '关闭逆变器'),
              ),
            )
          else
            Notice(
              message: online ? '当前运行状态暂不允许远程开关机。' : '等待设备通信恢复。',
              tone: StatusTone.neutral,
            ),
          if (notice case final message?) ...[
            const SizedBox(height: 14),
            Notice(
              message: message,
              tone: confirmed ? StatusTone.good : StatusTone.warning,
            ),
          ],
        ],
      ),
    );
  }
}
