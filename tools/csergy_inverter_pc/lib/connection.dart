import 'dart:async';
import 'dart:isolate';

import 'package:flutter_libserialport/flutter_libserialport.dart';

import 'usb_protocol.dart';

final class UsbTransportError extends StateError {
  UsbTransportError(super.message);
}

class SerialConnection {
  SerialConnection._(this._worker, this._messages);
  final Isolate _worker;
  final SendPort _messages;
  Future<void>? _closing;

  static Future<SerialConnection> open(String name) async {
    final reply = ReceivePort();
    final worker = await Isolate.spawn(_serialWorker, (reply.sendPort, name));
    try {
      final result = await reply.first.timeout(const Duration(seconds: 5));
      if (result is! SendPort) throw UsbTransportError(result.toString());
      return SerialConnection._(worker, result);
    } catch (_) {
      worker.kill();
      rethrow;
    } finally {
      reply.close();
    }
  }

  Future<Map<String, Object?>> request(int command, List<int> payload) async {
    if (_closing != null) throw UsbTransportError('USB 端口已关闭');
    final reply = ReceivePort();
    _messages.send((reply.sendPort, command, payload));
    try {
      final result = await reply.first.timeout(const Duration(seconds: 5));
      if (result is Map<String, Object?>) return result;
      throw UsbTransportError(result.toString());
    } on TimeoutException {
      throw UsbTransportError('面板 USB 请求超时');
    } finally {
      reply.close();
    }
  }

  Future<void> close() => _closing ??= _close();

  Future<void> _close() async {
    final reply = ReceivePort();
    _messages.send((reply.sendPort, 0, <int>[]));
    try {
      await reply.first.timeout(const Duration(seconds: 5));
    } finally {
      reply.close();
      _worker.kill();
    }
  }
}

void _serialWorker((SendPort, String) args) {
  final (parent, name) = args;
  SerialPort? serial;
  try {
    final port = serial = SerialPort(name);
    if (!port.openReadWrite()) {
      throw StateError('无法打开 COM 口，请关闭正在使用它的串口工具');
    }
    final config = port.config;
    config.setFlowControl(SerialPortFlowControl.none);
    config.baudRate = 115200;
    config.bits = 8;
    config.stopBits = 1;
    config.parity = SerialPortParity.none;
    config.dtr = SerialPortDtr.off;
    config.rts = SerialPortRts.off;
    port.config = config;
    final channel = ReceivePort();
    var id = DateTime.now().microsecondsSinceEpoch & 0xffffffff;
    parent.send(channel.sendPort);
    channel.listen((message) {
      final (reply, command, payload) = message as (SendPort, int, List<int>);
      if (command == 0) {
        try {
          port.close();
        } finally {
          port.dispose();
          channel.close();
          reply.send(true);
        }
        return;
      }
      try {
        id = (id + 1) & 0xffffffff;
        final bytes = usbFrame(command, id, payload);
        final decoder = UsbReplyDecoder(command, id);
        if (port.write(bytes, timeout: 500) != bytes.length) {
          throw StateError('USB 请求未完整发送');
        }
        final watch = Stopwatch()..start();
        while (watch.elapsedMilliseconds < 2800) {
          final response = decoder.add(port.read(256, timeout: 40));
          if (response != null) {
            reply.send(response);
            return;
          }
        }
        reply.send('面板 USB 请求超时');
      } catch (error) {
        reply.send(error is StateError ? error.message : error.toString());
      }
    });
  } catch (error) {
    if (serial?.isOpen ?? false) serial!.close();
    serial?.dispose();
    parent.send(error is StateError ? error.message : error.toString());
  }
}
