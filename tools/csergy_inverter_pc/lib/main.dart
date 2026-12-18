import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_libserialport/flutter_libserialport.dart';

import 'connection.dart';
import 'customer_ui.dart';
import 'inverter.dart';
import 'usb_protocol.dart';

void main() => runApp(const CsergyApp());

typedef PanelSession = ({Inverter inverter, Future<void> Function() close});

Future<PanelSession> openPanel(String port) async {
  final serial = await SerialConnection.open(port);
  return (inverter: Inverter(serial.request), close: serial.close);
}

class CsergyApp extends StatelessWidget {
  const CsergyApp({super.key, this.listPorts, this.open = openPanel});

  final List<String> Function()? listPorts;
  final Future<PanelSession> Function(String) open;

  @override
  Widget build(BuildContext context) => MaterialApp(
    debugShowCheckedModeBanner: false,
    title: 'CSERGY 逆变器助手',
    theme: customerTheme(),
    home: _Console(
      listPorts: listPorts ?? () => SerialPort.availablePorts,
      open: open,
    ),
  );
}

enum _Page {
  overview('运行概览', Icons.space_dashboard_outlined),
  settings('参数设置', Icons.tune),
  control('设备控制', Icons.power_settings_new),
  alarms('故障告警', Icons.notifications_none),
  diagnostics('通信诊断', Icons.monitor_heart_outlined);

  const _Page(this.label, this.icon);
  final String label;
  final IconData icon;
}

class _Console extends StatefulWidget {
  const _Console({required this.listPorts, required this.open});

  final List<String> Function() listPorts;
  final Future<PanelSession> Function(String) open;

  @override
  State<_Console> createState() => _ConsoleState();
}

class _ConsoleState extends State<_Console> {
  List<String> ports = [];
  String? port;
  _Page page = _Page.overview;
  InverterSetting setting = InverterSetting.frequency;
  int? current, draft, editContext;
  String? settingDisplay;
  List<int>? settingOptions;
  Map<String, Object?> panel = {};
  Map<String, String> metrics = {};
  String? connectionIssue, parameterNotice;
  bool parameterSuccess = false;
  String? powerNotice;
  bool powerConfirmed = false, powerPending = false;
  bool busy = false, polling = true, background = false, reconnecting = false;
  bool hasSnapshot = false;
  int usbFailures = 0, usbErrors = 0, usbRestores = 0;
  DateTime? updatedAt, lastPanelReply, retryAfter;
  String? lastUsbError;
  PanelSession? session;
  Timer? ticker;

  bool get linked => session != null || reconnecting;
  bool get online => session != null && hasSnapshot && panel['online'] == true;
  int get settingsApi => panel['settings_api'] as int? ?? 1;
  bool get expanded => settingsApi >= 2;
  List<InverterSetting> get availableSettings {
    final registers = Inverter.settingRegisters(panel);
    return [
      for (final item in InverterSetting.values)
        if (registers?.contains(item.address) ??
            item.available(model, expanded))
          item,
    ];
  }

  bool get recovering => reconnecting || (linked && !hasSnapshot);
  List<int> get permitted =>
      settingOptions ??
      (setting.legacy && settingsApi < 3
          ? setting
                .choices(model)
                .keys
                .where(
                  (value) =>
                      model != null &&
                      setting.hasIndependentReadback(model!, value),
                )
                .toList()
          : const []);
  String? get model => switch (panel['model']) {
    '未知/自动' || '不支持' => null,
    final String name when name.isNotEmpty => name,
    _ => null,
  };

  @override
  void initState() {
    super.initState();
    WidgetsBinding.instance.addPostFrameCallback((_) => scan());
    ticker = Timer.periodic(const Duration(seconds: 3), (_) {
      if (!linked || busy) return;
      final next = retryAfter;
      if (next != null && DateTime.now().isBefore(next)) return;
      if (recovering ||
          polling &&
              (page == _Page.overview ||
                  page == _Page.alarms ||
                  page == _Page.control)) {
        unawaited(refresh(inBackground: true));
      }
    });
  }

  @override
  void dispose() {
    ticker?.cancel();
    final closing = session;
    if (closing != null) unawaited(closing.close().catchError((Object _) {}));
    super.dispose();
  }

  void scan() {
    if (!mounted || linked || busy) return;
    try {
      final available = widget.listPorts().toList()..sort();
      setState(() {
        ports = available;
        if (!ports.contains(port)) {
          port = ports.length == 1 ? ports.single : null;
        }
        connectionIssue = null;
      });
    } catch (_) {
      setState(() {
        ports = [];
        port = null;
        connectionIssue = '无法查找 USB 端口。请重新插拔数据线，再点「查找端口」。';
      });
    }
  }

  String explain(Object error, String fallback) {
    var detail = error is StateError ? error.message.toString() : '';
    const prefix = 'Bad state: ';
    while (detail.startsWith(prefix)) {
      detail = detail.substring(prefix.length);
    }
    return switch (detail) {
      '面板 USB 请求超时' => '面板没有响应。请确认选对端口，或重新插拔 USB 数据线。',
      final String message when RegExp(r'[\u4e00-\u9fff]').hasMatch(message) =>
        message,
      _ => fallback,
    };
  }

  Future<void> run(
    Future<void> Function() action, {
    bool parameter = false,
    bool inBackground = false,
  }) async {
    if (busy) return;
    setState(() {
      busy = true;
      background = inBackground;
      if (parameter) {
        parameterNotice = null;
        parameterSuccess = false;
      }
    });
    try {
      await action();
    } catch (error) {
      if (mounted) {
        setState(() {
          if (parameter) {
            parameterNotice = explain(error, '参数操作未完成，请重新读取当前值。');
            if (error is UsbTransportError && linked) {
              noteConnectionFailure(parameterNotice!, transport: true);
            }
          } else {
            connectionIssue = explain(error, '与面板通信失败，请检查 USB 连接后重试。');
          }
        });
      }
    } finally {
      if (mounted) {
        setState(() {
          busy = false;
          background = false;
        });
      }
    }
  }

  void clearParameter({bool preserveNotice = false}) {
    current = draft = editContext = null;
    settingDisplay = null;
    settingOptions = null;
    if (!preserveNotice) {
      parameterNotice = null;
      parameterSuccess = false;
    }
  }

  Future<void> toggleConnection() => run(() async {
    if (linked) {
      final active = session;
      setState(() {
        session = null;
        reconnecting = false;
        panel = {};
        metrics = {};
        hasSnapshot = false;
        updatedAt = lastPanelReply = retryAfter = null;
        connectionIssue = lastUsbError = null;
        usbFailures = usbErrors = usbRestores = 0;
        powerNotice = null;
        powerConfirmed = false;
        clearParameter();
      });
      await active?.close();
      return;
    }
    final chosen = port;
    if (chosen == null) return;
    setState(() => connectionIssue = null);
    await open(chosen);
  });

  Future<void> open(String chosen) async {
    final active = await widget.open(chosen);
    var adopted = false;
    try {
      final snapshot = await active.inverter.snapshot();
      if (!mounted) return;
      setState(() {
        session = active;
        applySnapshot(snapshot);
      });
      adopted = true;
    } finally {
      if (!adopted) await active.close().catchError((Object _) {});
    }
  }

  void applySnapshot(Map<String, Object?> snapshot) {
    final previousUptime = panel['uptime_s'];
    final uptime = snapshot['uptime_s'];
    if (lastPanelReply != null && recovering) usbRestores++;
    if (panel['context'] != snapshot['context'] ||
        panel['model'] != snapshot['model'] ||
        previousUptime is int && uptime is int && uptime < previousUptime ||
        snapshot['online'] != true) {
      clearParameter(preserveNotice: true);
    }
    panel = snapshot;
    final available = availableSettings;
    if (available.isNotEmpty && !available.contains(setting)) {
      setting = available.contains(InverterSetting.frequency)
          ? InverterSetting.frequency
          : available.first;
      clearParameter();
    }
    hasSnapshot = true;
    reconnecting = false;
    usbFailures = 0;
    retryAfter = null;
    lastPanelReply = DateTime.now();
    metrics = online ? Inverter.measurements(snapshot) : {};
    updatedAt = online ? lastPanelReply : null;
    connectionIssue = null;
  }

  void noteConnectionFailure(String issue, {required bool transport}) {
    hasSnapshot = false;
    current = draft = editContext = null;
    settingDisplay = null;
    settingOptions = null;
    connectionIssue = lastUsbError = issue;
    if (transport) {
      usbErrors++;
      usbFailures++;
    } else {
      usbFailures = 0;
    }
    if (usbFailures >= 3) {
      retryAfter = DateTime.now().add(const Duration(seconds: 6));
    }
  }

  Future<void> refresh({bool inBackground = false}) => run(() async {
    if (!linked) return;
    final active = session;
    try {
      if (active == null || usbFailures >= 2) {
        setState(() {
          reconnecting = true;
          session = null;
          // No pending edit belongs to a newly opened USB session.
          clearParameter(preserveNotice: true);
        });
        await active?.close().catchError((Object _) {});
        if (!mounted) return;
        if (!widget.listPorts().contains(port)) {
          throw UsbTransportError('等待面板 USB 端口恢复，请检查数据线。');
        }
        await open(port!);
      } else {
        final snapshot = await active.inverter.snapshot();
        if (mounted) setState(() => applySnapshot(snapshot));
      }
    } catch (error) {
      if (!mounted) return;
      final issue = explain(error, '面板暂未应答，正在尝试恢复连接。');
      setState(
        () => noteConnectionFailure(
          issue,
          transport: error is! PanelResponseError,
        ),
      );
    }
  }, inBackground: inBackground);

  Future<void> readParameter(InverterSetting item) => run(() async {
    final active = session;
    if (active == null || !online || !availableSettings.contains(item)) return;
    setState(() {
      setting = item;
      clearParameter();
    });
    final observed = await active.inverter.readSetting(item);
    if (!mounted || session != active) return;
    setState(() {
      current = draft = observed.value;
      settingDisplay = observed.display;
      settingOptions = observed.options;
      editContext = observed.editable ? observed.context : null;
      parameterNotice = observed.value == null
          ? '暂时未读到当前值，请稍后再试。'
          : !observed.editable
          ? observed.restriction ?? '当前机型或运行状态下，此参数仅可查看。'
          : null;
    });
  }, parameter: true);

  Future<void> saveParameter() async {
    final target = draft;
    final actual = current;
    final device = model;
    final revision = editContext;
    final parameter = setting;
    final active = session;
    if (target == null ||
        actual == null ||
        target == actual ||
        device == null ||
        revision == null ||
        active == null ||
        !online ||
        !permitted.contains(target) ||
        busy) {
      return;
    }
    final allowed = permitted;
    final before = settingDisplay ?? parameter.format(actual, device);
    final confirmed = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        title: Text('确认修改${parameter.label}'),
        content: Text(
          '将 $device 的${parameter.label}从「$before」改为「${parameter.format(target, device)}」。',
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(context, false),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(context, true),
            child: const Text('确认修改'),
          ),
        ],
      ),
    );
    if (confirmed != true ||
        !mounted ||
        session != active ||
        !online ||
        editContext != revision ||
        current != actual ||
        setting != parameter) {
      return;
    }
    await run(() async {
      setState(clearParameter);
      final outcome = await active.inverter.saveSetting(
        parameter,
        target,
        actual,
        revision,
        device,
        permitted: allowed,
      );
      if (!mounted) return;
      setState(() {
        parameterNotice = outcome;
        parameterSuccess =
            outcome.startsWith('设置已生效') || outcome.startsWith('当前已是');
        if (parameterSuccess) current = draft = target;
        if (outcome.startsWith('设置结果未确认')) {
          noteConnectionFailure('设置回执未确认，正在重新检查面板通信。', transport: false);
        }
      });
    }, parameter: true);
  }

  Future<void> changePower(int action) async {
    final active = session;
    final revision = panel['context'];
    final device = model;
    if (active == null ||
        device == null ||
        revision is! int ||
        busy ||
        !online ||
        settingsApi < 3 ||
        panel['power_options'] != action ||
        (action != 1 && action != 2)) {
      return;
    }
    final enable = action == 1;
    final label = enable ? '开启逆变器' : '关闭逆变器';
    final confirmed = await showDialog<bool>(
      context: context,
      builder: (context) => AlertDialog(
        title: Text('确认$label'),
        content: Text(
          enable
              ? '$device 可能立即向所接设备供电。请确认现场设备可以通电。'
              : '$device 停止输出后，所接设备可能断电。请确认现场设备可以停机。',
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(context, false),
            child: const Text('取消'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(context, true),
            child: Text(label),
          ),
        ],
      ),
    );
    if (confirmed != true ||
        !mounted ||
        session != active ||
        !online ||
        panel['context'] != revision ||
        panel['power_options'] != action ||
        model != device ||
        busy) {
      return;
    }
    await run(() async {
      setState(() {
        powerPending = true;
        powerNotice = null;
        powerConfirmed = false;
      });
      try {
        final result = await active.inverter.controlOutput(
          enable: enable,
          context: revision,
        );
        if (mounted) {
          setState(() {
            powerNotice = result.message;
            powerConfirmed = result.confirmed;
          });
        }
      } catch (error) {
        if (mounted) setState(() => powerNotice = explain(error, '未能确认输出状态。'));
      } finally {
        if (mounted) setState(() => powerPending = false);
      }
      if (!mounted) return;
      try {
        final snapshot = await active.inverter.snapshot();
        if (mounted) setState(() => applySnapshot(snapshot));
      } catch (error) {
        if (mounted) {
          setState(
            () => noteConnectionFailure(
              explain(error, '无法刷新当前输出，正在恢复连接。'),
              transport: error is UsbTransportError,
            ),
          );
        }
      }
    });
  }

  void navigate(_Page target) {
    if (page == target) return;
    setState(() => page = target);
    if ((target == _Page.overview ||
            target == _Page.alarms ||
            target == _Page.control) &&
        linked &&
        !busy) {
      unawaited(refresh(inBackground: true));
    }
  }

  @override
  Widget build(BuildContext context) {
    final (status, tone) = switch ((linked, online, hasSnapshot)) {
      (false, _, _) => (busy ? '正在连接' : '未连接', StatusTone.neutral),
      (true, true, _) => ('设备在线', StatusTone.good),
      (true, false, true) => ('逆变器离线', StatusTone.warning),
      _ => ('正在恢复 USB', StatusTone.warning),
    };
    return LayoutBuilder(
      builder: (context, constraints) {
        final compact = constraints.maxWidth < 780;
        return Scaffold(
          body: Row(
            children: [
              if (!compact)
                WorkbenchSidebar(
                  index: page.index,
                  destinations: [
                    for (final item in _Page.values) (item.label, item.icon),
                  ],
                  onNavigate: (index) => navigate(_Page.values[index]),
                ),
              Expanded(
                child: Column(
                  children: [
                    WorkbenchHeader(
                      title: page.label,
                      status: status,
                      tone: tone,
                      compact: compact,
                    ),
                    SizedBox(
                      height: 2,
                      child: busy && !background
                          ? const LinearProgressIndicator()
                          : null,
                    ),
                    Expanded(
                      child: SingleChildScrollView(
                        key: PageStorageKey(page),
                        padding: EdgeInsets.fromLTRB(
                          compact ? 20 : 32,
                          24,
                          compact ? 20 : 32,
                          32,
                        ),
                        child: Center(
                          child: ConstrainedBox(
                            constraints: const BoxConstraints(maxWidth: 1150),
                            child: switch (page) {
                              _Page.overview => overview(),
                              _Page.settings => settings(),
                              _Page.control => controls(),
                              _Page.alarms => alarms(),
                              _Page.diagnostics => diagnostics(),
                            },
                          ),
                        ),
                      ),
                    ),
                  ],
                ),
              ),
            ],
          ),
          bottomNavigationBar: compact
              ? NavigationBar(
                  selectedIndex: page.index,
                  labelBehavior:
                      NavigationDestinationLabelBehavior.onlyShowSelected,
                  onDestinationSelected: (i) => navigate(_Page.values[i]),
                  destinations: [
                    for (final item in _Page.values)
                      NavigationDestination(
                        icon: Icon(item.icon),
                        label: item.label,
                      ),
                  ],
                )
              : null,
        );
      },
    );
  }

  Widget overview() {
    if (!linked) {
      return ConnectCard(
        ports: ports,
        port: port,
        busy: busy,
        issue: connectionIssue,
        onSelect: (value) => setState(() => port = value),
        onScan: scan,
        onConnect: toggleConnection,
      );
    }
    return Column(
      crossAxisAlignment: CrossAxisAlignment.stretch,
      children: [
        DeviceSummary(
          port: port!,
          model: model,
          mode: metrics['运行模式'],
          firmware: panel['firmware'] as String?,
          onDisconnect: busy ? null : toggleConnection,
        ),
        const SizedBox(height: 22),
        if (connectionIssue case final issue?) ...[
          Notice(
            message: metrics.isNotEmpty
                ? '$issue 以下为上次有效读数，连接恢复后会自动更新。'
                : issue,
            tone: StatusTone.warning,
          ),
          const SizedBox(height: 16),
        ],
        if (online || recovering && metrics.isNotEmpty)
          LiveMeasurements(
            stale: !online,
            metrics: metrics,
            updatedAt: updatedAt,
            polling: polling,
            onPolling: (enabled) {
              setState(() => polling = enabled);
              if (enabled && !busy) refresh();
            },
            onRefresh: busy ? null : refresh,
          )
        else
          EmptyPanel(
            icon: Icons.link_off,
            title: hasSnapshot ? '面板已连接，逆变器暂未响应' : '暂时读不到设备数据',
            detail: hasSnapshot
                ? '请确认逆变器已开机，且面板与逆变器的通信线已插牢。'
                : '上位机会自动重试原端口。若 Windows 更换了端口号，请断开后重新选择。',
            action: OutlinedButton.icon(
              onPressed: busy ? null : refresh,
              icon: const Icon(Icons.refresh),
              label: const Text('重新读取'),
            ),
          ),
      ],
    );
  }

  Widget settings() => ParameterPanel(
    linked: linked,
    online: online,
    busy: busy,
    model: model,
    setting: setting,
    settings: availableSettings,
    options: permitted,
    display: settingDisplay,
    expanded: expanded,
    current: current,
    draft: draft,
    editable: editContext != null,
    notice: parameterNotice,
    success: parameterSuccess,
    onConnect: () => navigate(_Page.overview),
    onDraft: (value) => setState(() => draft = value),
    onRead: readParameter,
    onSave: saveParameter,
  );

  Widget controls() => PowerPanel(
    linked: linked,
    online: online,
    supported: settingsApi >= 3,
    model: model,
    mode: metrics['运行模式'],
    voltage: online ? metrics['负载电压'] : null,
    output: online ? panel['power_output'] as int? : null,
    action: online && !busy ? panel['power_options'] as int? : null,
    pending: powerPending,
    notice: powerNotice,
    confirmed: powerConfirmed,
    onConnect: () => navigate(_Page.overview),
    onRefresh: linked && !busy ? refresh : null,
    onPower: changePower,
  );

  Widget alarms() => AlarmPanel(
    linked: linked,
    online: online,
    supported: expanded,
    snapshot: panel,
    onConnect: () => navigate(_Page.overview),
    onRefresh: linked && !busy ? refresh : null,
  );

  Widget diagnostics() {
    String id(String field) =>
        panel[field] is int ? '0x${hex(panel[field] as int)}' : '—';
    return DiagnosticsPanel(
      linked: linked,
      port: port,
      issue: connectionIssue,
      online: online,
      onConnect: () => navigate(_Page.overview),
      onRefresh: linked && !busy ? refresh : null,
      fields: {
        '面板固件版本': panel['firmware'],
        '运行机型': model,
        '候选机型': panel['candidate'],
        '识别码 0x0038': id('id38'),
        '识别码 0x0039': id('id39'),
        '逆变器站号': panel['station'],
        '通信波特率': panel['baud'],
        '逆变器读取失败次数': panel['errors'],
        'USB 请求失败次数': usbErrors,
        'USB 已恢复次数': usbRestores,
        '最近一次面板应答': lastPanelReply?.toLocal().toString().split('.').first,
        '最近一次 USB 异常': lastUsbError,
        '面板运行秒数': panel['uptime_s'],
        '面板复位原因代码': panel['reset_reason'],
      },
    );
  }
}
