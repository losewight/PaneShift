import 'dart:async';

// Compatibility across Flutter 3.47 (local) and 3.50+ (CI deprecates flutter/material.dart in favor of material_ui).
// ignore: deprecated_member_use
import 'package:flutter/material.dart';
import 'package:paneshift/ipc/engine_launcher.dart';
import 'package:paneshift/ipc/ipc_client.dart';
import 'package:paneshift/ipc/ipc_models.dart';

class HomePage extends StatefulWidget {
  const HomePage({super.key, this.autoStart = false});

  final bool autoStart;

  @override
  State<HomePage> createState() => _HomePageState();
}

class _HomePageState extends State<HomePage> {
  final TextEditingController _exePathController = TextEditingController();
  final List<String> _logs = <String>[];

  LaunchedEngine? _engine;
  IpcClient? _client;
  StreamSubscription<EngineEvent>? _eventsSub;
  StreamSubscription<String>? _stderrSub;
  StreamSubscription<void>? _disconnectSub;

  bool _busy = false;
  EngineStatus? _status;
  List<WindowTelemetry> _telemetryWindows = const <WindowTelemetry>[];
  String _lastBlockSummary = '尚未执行';

  int _selectedWidth = 1280;
  int _selectedHeight = 720;

  @override
  void initState() {
    super.initState();
    final detected = resolveEngineExecutable();
    if (detected != null) {
      _exePathController.text = detected;
    }
    if (widget.autoStart) {
      unawaited(_startAndConnect());
    }
  }

  @override
  void dispose() {
    _exePathController.dispose();
    unawaited(_cleanupResources(shutdownEngine: true));
    super.dispose();
  }

  void _appendLog(String line) {
    if (!mounted) {
      return;
    }
    final now = DateTime.now().toIso8601String().substring(11, 23);
    setState(() {
      _logs.insert(0, '[$now] $line');
      if (_logs.length > 150) {
        _logs.removeRange(150, _logs.length);
      }
    });
  }

  Future<void> _cleanupResources({required bool shutdownEngine}) async {
    await _eventsSub?.cancel();
    _eventsSub = null;
    await _stderrSub?.cancel();
    _stderrSub = null;
    await _disconnectSub?.cancel();
    _disconnectSub = null;

    final client = _client;
    _client = null;
    if (client != null) {
      if (shutdownEngine) {
        try {
          await client.shutdown();
        } catch (_) {
          // Best-effort graceful shutdown.
        }
      }
      await client.close();
    }

    final engine = _engine;
    _engine = null;
    if (engine != null && shutdownEngine) {
      await engine.terminateIfAlive();
    }
  }

  Future<void> _startAndConnect() async {
    if (_busy || _client != null) {
      return;
    }
    setState(() => _busy = true);
    try {
      final overridePath = _exePathController.text.trim();
      _appendLog('正在通过 stdin 传递 256-bit Token 并拉起 paneshift_engine.exe...');
      final launched = await EngineLauncher.launch(
        enginePathOverride: overridePath.isEmpty ? null : overridePath,
      );
      _engine = launched;
      _exePathController.text = launched.executablePath;
      _appendLog(
        '引擎已就绪: PID=${launched.enginePid}, 127.0.0.1:${launched.port}',
      );

      _stderrSub = launched.stderrLines.listen((line) {
        _appendLog('[engine stderr] $line');
      });

      final client = await IpcClient.connectAndAuth(
        port: launched.port,
        tokenHex: launched.authTokenHex,
      );
      _client = client;
      _appendLog('已完成首帧 256-bit Token 鉴权并建立本地 JSON IPC');

      _eventsSub = client.events.listen(_handleEngineEvent);
      _disconnectSub = client.onDisconnected.listen((_) {
        _appendLog('本地 IPC 连接已断开');
        if (mounted) {
          setState(() {
            _client = null;
            _engine = null;
            _status = null;
            _telemetryWindows = const <WindowTelemetry>[];
          });
        }
      });

      final statusResp = await client.getStatus();
      if (mounted && statusResp.ok) {
        setState(() {
          _status = statusResp.status;
        });
      }
    } catch (e) {
      _appendLog('启动/连接失败: $e');
      await _cleanupResources(shutdownEngine: true);
    } finally {
      if (mounted) {
        setState(() => _busy = false);
      }
    }
  }

  void _handleEngineEvent(EngineEvent ev) {
    if (!mounted) {
      return;
    }
    if (ev.event == 'telemetry_tick') {
      setState(() {
        if (ev.status != null) {
          _status = ev.status;
        }
        _telemetryWindows = ev.windows;
      });
      return;
    }

    _appendLog(
      '事件 ${ev.event}: window=${ev.windowId}, state=${ev.state}, detail=${ev.detail}',
    );
    unawaited(_refreshStatusSilently());
  }

  Future<void> _refreshStatusSilently() async {
    final client = _client;
    if (client == null) {
      return;
    }
    try {
      final resp = await client.getStatus();
      if (mounted && resp.ok) {
        setState(() {
          _status = resp.status;
        });
      }
    } catch (_) {
      // Ignore transient errors during shutdown.
    }
  }

  Future<void> _shutdownEngine() async {
    if (_busy || _client == null) {
      return;
    }
    setState(() => _busy = true);
    try {
      _appendLog('发送 shutdown 指令...');
      await _cleanupResources(shutdownEngine: true);
      if (mounted) {
        setState(() {
          _status = null;
          _telemetryWindows = const <WindowTelemetry>[];
        });
      }
      _appendLog('引擎已优雅退出');
    } finally {
      if (mounted) {
        setState(() => _busy = false);
      }
    }
  }

  Future<void> _openTestWindow() async {
    final client = _client;
    if (client == null || _busy) {
      return;
    }
    setState(() => _busy = true);
    try {
      final resp = await client.openTestWindow(
        width: _selectedWidth,
        height: _selectedHeight,
        title: 'PaneShift D3D11 (${_selectedWidth}x$_selectedHeight)',
      );
      if (mounted && resp.status != null) {
        setState(() => _status = resp.status);
      }
      _appendLog(
        resp.ok
            ? '已打开 D3D11 测试窗: window_id=${resp.windowId} (${_selectedWidth}x$_selectedHeight)'
            : '打开测试窗失败: ${resp.message}',
      );
    } catch (e) {
      _appendLog('open_test_window 异常: $e');
    } finally {
      if (mounted) {
        setState(() => _busy = false);
      }
    }
  }

  Future<void> _closeTestWindow(int windowId) async {
    final client = _client;
    if (client == null || _busy) {
      return;
    }
    setState(() => _busy = true);
    try {
      final resp = await client.closeTestWindow(windowId);
      if (mounted && resp.status != null) {
        setState(() {
          _status = resp.status;
          _telemetryWindows = _telemetryWindows
              .where((w) => w.windowId != windowId)
              .toList(growable: false);
        });
      }
      _appendLog(
        resp.ok ? '已关闭测试窗 window_id=$windowId' : '关闭测试窗失败: ${resp.message}',
      );
    } catch (e) {
      _appendLog('close_test_window 异常: $e');
    } finally {
      if (mounted) {
        setState(() => _busy = false);
      }
    }
  }

  void _blockDartMainThread500Ms() {
    // Deliberate synchronous block on Dart main isolate to validate Tenets T1 & T3:
    // native C++ D3D11 SwapChain rendering must stay at 60fps with zero frame drops.
    final sw = Stopwatch()..start();
    while (sw.elapsedMilliseconds < 500) {
      // Intentional busy-wait on UI isolate.
    }
    sw.stop();
    final elapsedMs = sw.elapsedMilliseconds;
    setState(() {
      _lastBlockSummary = '主线程已同步阻塞 ${elapsedMs}ms（请观察原生 D3D11 窗是否保持零卡顿）';
    });
    _appendLog('完成 Dart 主线程阻塞压测: ${elapsedMs}ms');
  }

  @override
  Widget build(BuildContext context) {
    final connected = _client != null;
    final openIds = _status?.openWindowIds ?? const <int>[];
    final uptimeSec = (_status?.uptimeUs ?? 0) / 1000000.0;

    return Scaffold(
      appBar: AppBar(
        title: const Text('PaneShift Phase 0 Console (Zero FFI)'),
        actions: <Widget>[
          Padding(
            padding: const EdgeInsets.symmetric(horizontal: 16),
            child: Center(
              child: Chip(
                label: Text(
                  connected ? (_status?.state ?? 'connected') : 'disconnected',
                ),
                backgroundColor: connected
                    ? Colors.teal.withValues(alpha: 0.2)
                    : Colors.grey.withValues(alpha: 0.2),
              ),
            ),
          ),
        ],
      ),
      body: Padding(
        padding: const EdgeInsets.all(16),
        child: Row(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Expanded(
              flex: 5,
              child: SingleChildScrollView(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: <Widget>[
                    _buildEngineCard(connected, uptimeSec),
                    const SizedBox(height: 12),
                    _buildWindowControlCard(connected, openIds),
                    const SizedBox(height: 12),
                    _buildStressTestCard(),
                    const SizedBox(height: 12),
                    _buildTelemetryCard(),
                  ],
                ),
              ),
            ),
            const SizedBox(width: 16),
            Expanded(flex: 4, child: _buildLogsCard()),
          ],
        ),
      ),
    );
  }

  Widget _buildEngineCard(bool connected, double uptimeSec) {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text(
              '引擎进程与安全本地 IPC',
              style: Theme.of(context).textTheme.titleMedium,
            ),
            const SizedBox(height: 8),
            TextField(
              controller: _exePathController,
              enabled: !connected && !_busy,
              decoration: const InputDecoration(
                labelText: 'paneshift_engine.exe 路径（留空则自动探测）',
                border: OutlineInputBorder(),
                isDense: true,
              ),
            ),
            const SizedBox(height: 12),
            Wrap(
              spacing: 12,
              runSpacing: 8,
              crossAxisAlignment: WrapCrossAlignment.center,
              children: <Widget>[
                FilledButton.icon(
                  onPressed: (!connected && !_busy) ? _startAndConnect : null,
                  icon: const Icon(Icons.play_arrow),
                  label: const Text('启动并鉴权连接'),
                ),
                OutlinedButton.icon(
                  onPressed: (connected && !_busy) ? _shutdownEngine : null,
                  icon: const Icon(Icons.power_settings_new),
                  label: const Text('关闭引擎'),
                ),
                if (_engine != null)
                  Text(
                    'PID ${_engine!.enginePid} · 127.0.0.1:${_engine!.port} · Uptime ${uptimeSec.toStringAsFixed(1)}s',
                  ),
              ],
            ),
          ],
        ),
      ),
    );
  }

  Widget _buildWindowControlCard(bool connected, List<int> openIds) {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text(
              '无边框 D3D11 测试窗控制',
              style: Theme.of(context).textTheme.titleMedium,
            ),
            const SizedBox(height: 10),
            Wrap(
              spacing: 8,
              runSpacing: 8,
              children: <Widget>[
                ChoiceChip(
                  label: const Text('1280×720'),
                  selected: _selectedWidth == 1280 && _selectedHeight == 720,
                  onSelected: (_) => setState(() {
                    _selectedWidth = 1280;
                    _selectedHeight = 720;
                  }),
                ),
                ChoiceChip(
                  label: const Text('1920×1080'),
                  selected: _selectedWidth == 1920 && _selectedHeight == 1080,
                  onSelected: (_) => setState(() {
                    _selectedWidth = 1920;
                    _selectedHeight = 1080;
                  }),
                ),
                ChoiceChip(
                  label: const Text('801×603 (奇数尺寸)'),
                  selected: _selectedWidth == 801 && _selectedHeight == 603,
                  onSelected: (_) => setState(() {
                    _selectedWidth = 801;
                    _selectedHeight = 603;
                  }),
                ),
                const SizedBox(width: 8),
                FilledButton.icon(
                  onPressed: (connected && !_busy) ? _openTestWindow : null,
                  icon: const Icon(Icons.open_in_new),
                  label: const Text('打开测试窗'),
                ),
              ],
            ),
            const SizedBox(height: 12),
            if (openIds.isEmpty)
              const Text('当前无已打开的测试窗')
            else
              Wrap(
                spacing: 8,
                runSpacing: 8,
                children: openIds
                    .map(
                      (id) => Chip(
                        label: Text('Window #$id'),
                        deleteIcon: const Icon(Icons.close, size: 18),
                        onDeleted: (connected && !_busy)
                            ? () => _closeTestWindow(id)
                            : null,
                      ),
                    )
                    .toList(growable: false),
              ),
          ],
        ),
      ),
    );
  }

  Widget _buildStressTestCard() {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text(
              'T1/T3 架构隔离压测',
              style: Theme.of(context).textTheme.titleMedium,
            ),
            const SizedBox(height: 8),
            const Text(
              '点击下方按钮会故意将 Dart 主 Isolate 同步卡死 500ms；原生 C++ D3D11 测试窗须保持 60fps 零抖动。',
            ),
            const SizedBox(height: 10),
            Row(
              children: <Widget>[
                FilledButton.tonalIcon(
                  onPressed: _blockDartMainThread500Ms,
                  icon: const Icon(Icons.bolt),
                  label: const Text('阻塞 Dart 主线程 500ms'),
                ),
                const SizedBox(width: 12),
                Expanded(child: Text(_lastBlockSummary)),
              ],
            ),
          ],
        ),
      ),
    );
  }

  Widget _buildTelemetryCard() {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: <Widget>[
            Text(
              'QPC 实时渲染遥测 (500ms 周期)',
              style: Theme.of(context).textTheme.titleMedium,
            ),
            const SizedBox(height: 8),
            if (_telemetryWindows.isEmpty)
              const Text('暂无活动窗口遥测数据')
            else
              Column(
                children: _telemetryWindows
                    .map((w) {
                      final jitterOk =
                          w.jitterStddevMs > 0.0 && w.jitterStddevMs < 0.5;
                      return ListTile(
                        dense: true,
                        contentPadding: EdgeInsets.zero,
                        title: Text(
                          'Window #${w.windowId} (${w.width}×${w.height}) · ${w.fps.toStringAsFixed(2)} FPS',
                        ),
                        subtitle: Text(
                          'Avg ${w.avgIntervalMs.toStringAsFixed(3)} ms · '
                          'StdDev ${w.jitterStddevMs.toStringAsFixed(3)} ms · '
                          'Max ${w.maxIntervalMs.toStringAsFixed(3)} ms · '
                          'Frames ${w.frameCount}',
                        ),
                        trailing: Icon(
                          jitterOk ? Icons.check_circle : Icons.speed,
                          color: jitterOk ? Colors.green : Colors.amber,
                        ),
                      );
                    })
                    .toList(growable: false),
              ),
          ],
        ),
      ),
    );
  }

  Widget _buildLogsCard() {
    return Card(
      child: Padding(
        padding: const EdgeInsets.all(16),
        child: Column(
          crossAxisAlignment: CrossAxisAlignment.stretch,
          children: <Widget>[
            Row(
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              children: <Widget>[
                Text(
                  'IPC 事件与引擎日志',
                  style: Theme.of(context).textTheme.titleMedium,
                ),
                TextButton(
                  onPressed: () => setState(_logs.clear),
                  child: const Text('清空'),
                ),
              ],
            ),
            const Divider(height: 12),
            Expanded(
              child: _logs.isEmpty
                  ? const Center(child: Text('暂无日志'))
                  : ListView.builder(
                      itemCount: _logs.length,
                      itemBuilder: (context, index) => Padding(
                        padding: const EdgeInsets.symmetric(vertical: 2),
                        child: SelectableText(
                          _logs[index],
                          style: const TextStyle(
                            fontFamily: 'Consolas',
                            fontSize: 12,
                          ),
                        ),
                      ),
                    ),
            ),
          ],
        ),
      ),
    );
  }
}
