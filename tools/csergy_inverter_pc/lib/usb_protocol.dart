import 'dart:convert';
import 'dart:typed_data';

const maxUsbPayload = 4096;

int usbCrc32(Iterable<int> bytes) {
  var crc = 0xffffffff;
  for (final byte in bytes) {
    crc ^= byte;
    for (var bit = 0; bit < 8; bit++) {
      crc = (crc >>> 1) ^ ((crc & 1) == 0 ? 0 : 0xedb88320);
    }
  }
  return crc ^ 0xffffffff;
}

Uint8List usbFrame(int command, int requestId, List<int> payload) {
  if (payload.length > maxUsbPayload) {
    throw ArgumentError('USB payload too long');
  }
  final bytes = Uint8List(payload.length + 14);
  final header = ByteData.sublistView(bytes);
  bytes.setAll(0, [0xc5, 0x46, 1, command]);
  header.setUint32(4, requestId, Endian.little);
  header.setUint16(8, payload.length, Endian.little);
  bytes.setAll(10, payload);
  header.setUint32(
    bytes.length - 4,
    usbCrc32(bytes.sublist(2, bytes.length - 4)),
    Endian.little,
  );
  return bytes;
}

final class UsbReplyDecoder {
  UsbReplyDecoder(this.command, this.requestId);
  final int command, requestId;
  final _buffer = <int>[];

  Map<String, Object?>? add(List<int> bytes) {
    _buffer.addAll(bytes);
    for (var start = 0; start + 9 < _buffer.length; start++) {
      if (_buffer[start] != 0xc5 ||
          _buffer[start + 1] != 0x46 ||
          _buffer[start + 2] != 1 ||
          _buffer[start + 3] != (command | 128)) {
        continue;
      }
      final id = ByteData.sublistView(
        Uint8List.fromList(_buffer.sublist(start + 4, start + 8)),
      ).getUint32(0, Endian.little);
      if (id != requestId) continue;
      final length = _buffer[start + 8] | (_buffer[start + 9] << 8);
      if (length > maxUsbPayload) continue;
      final end = start + length + 14;
      if (end > _buffer.length) continue;
      final body = Uint8List.fromList(_buffer.sublist(start, end));
      final crc = ByteData.sublistView(
        body,
      ).getUint32(body.length - 4, Endian.little);
      if (crc != usbCrc32(body.sublist(2, body.length - 4))) continue;
      final map = jsonDecode(utf8.decode(body.sublist(10, body.length - 4)));
      if (map is! Map<String, Object?>) {
        throw const FormatException('无效 USB 应答');
      }
      return map;
    }
    if (_buffer.length > maxUsbPayload * 2) {
      _buffer.removeRange(0, _buffer.length - maxUsbPayload - 14);
    }
    return null;
  }
}

String hex(int value, [int width = 4]) =>
    value.toRadixString(16).toUpperCase().padLeft(width, '0');
