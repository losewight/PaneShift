import 'dart:math';

import 'package:flutter_test/flutter_test.dart';
import 'package:paneshift/ipc/engine_launcher.dart';
import 'package:paneshift/ipc/ipc_client.dart';
import 'package:paneshift/ipc/ipc_models.dart';

void main() {
  group('EngineLauncher token generation', () {
    test('generates 64 lowercase hex characters', () {
      final tokenA = generateAuthTokenHex(random: Random(1));
      final tokenB = generateAuthTokenHex(random: Random(2));

      expect(tokenA, hasLength(64));
      expect(tokenB, hasLength(64));
      expect(RegExp(r'^[0-9a-f]{64}$').hasMatch(tokenA), isTrue);
      expect(tokenA, isNot(equals(tokenB)));
    });
  });

  group('IpcFrameCodec and IpcFrameDecoder', () {
    test('handles split chunks and sticky multi-frame packets', () {
      final f1 = IpcFrameCodec.encodeJson(<String, dynamic>{
        'op': 'auth',
        'request_id': 1,
        'token': 'a' * 64,
      });
      final f2 = IpcFrameCodec.encodeJson(<String, dynamic>{
        'op': 'open_test_window',
        'request_id': 2,
        'width': 1280,
        'height': 720,
      });

      final combined = <int>[...f1, ...f2];
      final decoder = IpcFrameDecoder();
      final decoded = <Map<String, dynamic>>[];

      // Feed 3 bytes at a time to exercise both fragmentation and sticky boundaries.
      for (var i = 0; i < combined.length; i += 3) {
        final end = min(i + 3, combined.length);
        decoded.addAll(decoder.addChunk(combined.sublist(i, end)));
      }

      expect(decoded, hasLength(2));
      expect(decoded[0]['op'], equals('auth'));
      expect(decoded[1]['op'], equals('open_test_window'));
      expect(decoded[1]['width'], equals(1280));
    });

    test('rejects zero-length and >4MiB frame headers', () {
      final decoderZero = IpcFrameDecoder();
      expect(
        () => decoderZero.addChunk(<int>[0, 0, 0, 0]),
        throwsFormatException,
      );

      final decoderOversized = IpcFrameDecoder();
      // 0x00400001 = 4 MiB + 1 byte
      expect(
        () => decoderOversized.addChunk(<int>[0x00, 0x40, 0x00, 0x01]),
        throwsFormatException,
      );
    });
  });

  group('EngineEvent parsing', () {
    test('parses telemetry_tick with window metrics', () {
      final ev = EngineEvent.fromJson(<String, dynamic>{
        'type': 'event',
        'event': 'telemetry_tick',
        'state': 'client_connected',
        'window_id': 0,
        'timestamp_us': 1500000,
        'error_code': 0,
        'detail': 'telemetry',
        'status': <String, dynamic>{
          'state': 'client_connected',
          'active_test_windows': 1,
          'uptime_us': 1500000,
          'open_window_ids': <int>[1],
        },
        'windows': <Map<String, dynamic>>[
          <String, dynamic>{
            'window_id': 1,
            'fps': 60.0,
            'avg_interval_ms': 16.667,
            'jitter_stddev_ms': 0.12,
            'max_interval_ms': 17.01,
            'frame_count': 120,
            'width': 1280,
            'height': 720,
          },
        ],
      });

      expect(ev.event, equals('telemetry_tick'));
      expect(ev.status?.openWindowIds, equals(<int>[1]));
      expect(ev.windows, hasLength(1));
      expect(ev.windows.first.jitterStddevMs, closeTo(0.12, 1e-6));
    });
  });
}
