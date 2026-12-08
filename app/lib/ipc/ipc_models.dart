class EngineStatus {
  const EngineStatus({
    required this.state,
    required this.activeTestWindows,
    required this.uptimeUs,
    required this.openWindowIds,
  });

  final String state;
  final int activeTestWindows;
  final int uptimeUs;
  final List<int> openWindowIds;

  factory EngineStatus.fromJson(Map<String, dynamic> json) {
    final rawIds = json['open_window_ids'];
    final ids = <int>[];
    if (rawIds is List) {
      for (final item in rawIds) {
        if (item is int) {
          ids.add(item);
        } else if (item is num) {
          ids.add(item.toInt());
        }
      }
    }
    return EngineStatus(
      state: (json['state'] as String?) ?? 'unknown',
      activeTestWindows: (json['active_test_windows'] as num?)?.toInt() ?? 0,
      uptimeUs: (json['uptime_us'] as num?)?.toInt() ?? 0,
      openWindowIds: ids,
    );
  }
}

class WindowTelemetry {
  const WindowTelemetry({
    required this.windowId,
    required this.fps,
    required this.avgIntervalMs,
    required this.jitterStddevMs,
    required this.maxIntervalMs,
    required this.frameCount,
    required this.width,
    required this.height,
  });

  final int windowId;
  final double fps;
  final double avgIntervalMs;
  final double jitterStddevMs;
  final double maxIntervalMs;
  final int frameCount;
  final int width;
  final int height;

  factory WindowTelemetry.fromJson(Map<String, dynamic> json) {
    return WindowTelemetry(
      windowId: (json['window_id'] as num?)?.toInt() ?? 0,
      fps: (json['fps'] as num?)?.toDouble() ?? 0.0,
      avgIntervalMs: (json['avg_interval_ms'] as num?)?.toDouble() ?? 0.0,
      jitterStddevMs: (json['jitter_stddev_ms'] as num?)?.toDouble() ?? 0.0,
      maxIntervalMs: (json['max_interval_ms'] as num?)?.toDouble() ?? 0.0,
      frameCount: (json['frame_count'] as num?)?.toInt() ?? 0,
      width: (json['width'] as num?)?.toInt() ?? 0,
      height: (json['height'] as num?)?.toInt() ?? 0,
    );
  }
}

class IpcResponse {
  const IpcResponse({
    required this.op,
    required this.requestId,
    required this.ok,
    required this.errorCode,
    required this.message,
    required this.windowId,
    this.status,
  });

  final String op;
  final int requestId;
  final bool ok;
  final int errorCode;
  final String message;
  final int windowId;
  final EngineStatus? status;

  factory IpcResponse.fromJson(Map<String, dynamic> json) {
    final rawStatus = json['status'];
    return IpcResponse(
      op: (json['op'] as String?) ?? '',
      requestId: (json['request_id'] as num?)?.toInt() ?? 0,
      ok: (json['ok'] as bool?) ?? false,
      errorCode: (json['error_code'] as num?)?.toInt() ?? 0,
      message: (json['message'] as String?) ?? '',
      windowId: (json['window_id'] as num?)?.toInt() ?? 0,
      status: rawStatus is Map<String, dynamic>
          ? EngineStatus.fromJson(rawStatus)
          : null,
    );
  }
}

class EngineEvent {
  const EngineEvent({
    required this.event,
    required this.state,
    required this.windowId,
    required this.timestampUs,
    required this.errorCode,
    required this.detail,
    this.status,
    this.windows = const <WindowTelemetry>[],
  });

  final String event;
  final String state;
  final int windowId;
  final int timestampUs;
  final int errorCode;
  final String detail;
  final EngineStatus? status;
  final List<WindowTelemetry> windows;

  factory EngineEvent.fromJson(Map<String, dynamic> json) {
    final rawStatus = json['status'];
    final rawWindows = json['windows'];
    final parsedWindows = <WindowTelemetry>[];
    if (rawWindows is List) {
      for (final item in rawWindows) {
        if (item is Map<String, dynamic>) {
          parsedWindows.add(WindowTelemetry.fromJson(item));
        }
      }
    }
    return EngineEvent(
      event: (json['event'] as String?) ?? '',
      state: (json['state'] as String?) ?? 'unknown',
      windowId: (json['window_id'] as num?)?.toInt() ?? 0,
      timestampUs: (json['timestamp_us'] as num?)?.toInt() ?? 0,
      errorCode: (json['error_code'] as num?)?.toInt() ?? 0,
      detail: (json['detail'] as String?) ?? '',
      status: rawStatus is Map<String, dynamic>
          ? EngineStatus.fromJson(rawStatus)
          : null,
      windows: parsedWindows,
    );
  }
}
