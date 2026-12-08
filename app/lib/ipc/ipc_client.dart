import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:typed_data';

import 'package:paneshift/ipc/ipc_models.dart';

class IpcFrameCodec {
  static const int headerBytes = 4;
  static const int maxFrameBytes = 4 * 1024 * 1024;

  static Uint8List encodeJson(Map<String, dynamic> payload) {
    final encoded = utf8.encode(jsonEncode(payload));
    if (encoded.isEmpty || encoded.length > maxFrameBytes) {
      throw RangeError.range(encoded.length, 1, maxFrameBytes, 'payloadBytes');
    }
    final frame = Uint8List(headerBytes + encoded.length);
    final header = ByteData.sublistView(frame, 0, headerBytes);
    header.setUint32(0, encoded.length, Endian.big);
    frame.setRange(headerBytes, frame.length, encoded);
    return frame;
  }
}

class IpcFrameDecoder {
  final BytesBuilder _buffer = BytesBuilder(copy: false);

  List<Map<String, dynamic>> addChunk(List<int> chunk) {
    if (chunk.isNotEmpty) {
      _buffer.add(chunk);
    }

    final frames = <Map<String, dynamic>>[];
    var bytes = _buffer.toBytes();
    var offset = 0;

    while (bytes.length - offset >= IpcFrameCodec.headerBytes) {
      final headerView = ByteData.sublistView(
        bytes,
        offset,
        offset + IpcFrameCodec.headerBytes,
      );
      final payloadLen = headerView.getUint32(0, Endian.big);
      if (payloadLen == 0 || payloadLen > IpcFrameCodec.maxFrameBytes) {
        throw FormatException('Invalid IPC frame length: $payloadLen');
      }

      final totalLen = IpcFrameCodec.headerBytes + payloadLen;
      if (bytes.length - offset < totalLen) {
        break;
      }

      final payloadBytes = Uint8List.sublistView(
        bytes,
        offset + IpcFrameCodec.headerBytes,
        offset + totalLen,
      );
      final decoded = jsonDecode(utf8.decode(payloadBytes));
      if (decoded is! Map<String, dynamic>) {
        throw const FormatException('IPC payload must decode to a JSON object');
      }
      frames.add(decoded);
      offset += totalLen;
    }

    if (offset > 0) {
      _buffer.clear();
      if (offset < bytes.length) {
        _buffer.add(Uint8List.sublistView(bytes, offset));
      }
    }
    return frames;
  }
}

class IpcClient {
  IpcClient._(this._socket) {
    _socketSub = _socket.listen(
      _onData,
      onError: (Object error, StackTrace stackTrace) {
        _failAllPending(error);
        _closeStreams();
      },
      onDone: () {
        _failAllPending(const SocketException('IPC socket closed'));
        _closeStreams();
      },
      cancelOnError: true,
    );
  }

  final Socket _socket;
  final IpcFrameDecoder _decoder = IpcFrameDecoder();
  final Map<int, Completer<IpcResponse>> _pending =
      <int, Completer<IpcResponse>>{};
  final StreamController<EngineEvent> _eventsController =
      StreamController<EngineEvent>.broadcast();
  final StreamController<void> _disconnectedController =
      StreamController<void>.broadcast();

  late final StreamSubscription<Uint8List> _socketSub;
  int _nextRequestId = 1;
  bool _closed = false;

  Stream<EngineEvent> get events => _eventsController.stream;
  Stream<void> get onDisconnected => _disconnectedController.stream;

  static Future<IpcClient> connectAndAuth({
    required int port,
    required String tokenHex,
    InternetAddress? host,
    Duration timeout = const Duration(seconds: 5),
  }) async {
    final socket = await Socket.connect(
      host ?? InternetAddress.loopbackIPv4,
      port,
      timeout: timeout,
    );
    socket.setOption(SocketOption.tcpNoDelay, true);
    final client = IpcClient._(socket);
    try {
      final authResp = await client._sendRequest('auth', <String, dynamic>{
        'token': tokenHex,
      }, timeout: timeout);
      if (!authResp.ok) {
        throw StateError('Engine auth failed: ${authResp.message}');
      }
      return client;
    } catch (_) {
      await client.close();
      rethrow;
    }
  }

  Future<IpcResponse> getStatus() {
    return _sendRequest('get_status', const <String, dynamic>{});
  }

  Future<IpcResponse> openTestWindow({
    int windowId = 0,
    int width = 1280,
    int height = 720,
    String title = 'PaneShift D3D11 Test Window',
  }) {
    return _sendRequest('open_test_window', <String, dynamic>{
      'window_id': windowId,
      'width': width,
      'height': height,
      'title': title,
    });
  }

  Future<IpcResponse> closeTestWindow(int windowId) {
    return _sendRequest('close_test_window', <String, dynamic>{
      'window_id': windowId,
    });
  }

  Future<IpcResponse> shutdown() {
    return _sendRequest('shutdown', const <String, dynamic>{});
  }

  Future<void> close() async {
    if (_closed) {
      return;
    }
    _closed = true;
    await _socketSub.cancel();
    await _socket.close();
    _failAllPending(const SocketException('IPC client closed'));
    _closeStreams();
  }

  Future<IpcResponse> _sendRequest(
    String op,
    Map<String, dynamic> extraFields, {
    Duration timeout = const Duration(seconds: 5),
  }) async {
    if (_closed) {
      throw StateError('IPC client is closed');
    }
    final requestId = _nextRequestId++;
    final payload = <String, dynamic>{
      'op': op,
      'request_id': requestId,
      ...extraFields,
    };
    final completer = Completer<IpcResponse>();
    _pending[requestId] = completer;
    try {
      _socket.add(IpcFrameCodec.encodeJson(payload));
      await _socket.flush();
      return await completer.future.timeout(timeout);
    } finally {
      _pending.remove(requestId);
    }
  }

  void _onData(Uint8List chunk) {
    try {
      final messages = _decoder.addChunk(chunk);
      for (final msg in messages) {
        final type = msg['type'] as String?;
        if (type == 'response') {
          final resp = IpcResponse.fromJson(msg);
          final completer = _pending.remove(resp.requestId);
          if (completer != null && !completer.isCompleted) {
            completer.complete(resp);
          }
        } else if (type == 'event') {
          if (!_eventsController.isClosed) {
            _eventsController.add(EngineEvent.fromJson(msg));
          }
        }
      }
    } catch (error) {
      _failAllPending(error);
      unawaited(close());
    }
  }

  void _failAllPending(Object error) {
    if (_pending.isEmpty) {
      return;
    }
    final copy = List<Completer<IpcResponse>>.from(_pending.values);
    _pending.clear();
    for (final completer in copy) {
      if (!completer.isCompleted) {
        completer.completeError(error);
      }
    }
  }

  void _closeStreams() {
    if (!_disconnectedController.isClosed) {
      _disconnectedController.add(null);
      unawaited(_disconnectedController.close());
    }
    if (!_eventsController.isClosed) {
      unawaited(_eventsController.close());
    }
  }
}
