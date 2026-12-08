import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:math';

String generateAuthTokenHex({Random? random}) {
  final rng = random ?? Random.secure();
  final buffer = StringBuffer();
  for (var i = 0; i < 32; i++) {
    final byteVal = rng.nextInt(256);
    buffer.write(byteVal.toRadixString(16).padLeft(2, '0'));
  }
  return buffer.toString();
}

String? resolveEngineExecutable({String? overridePath}) {
  final candidates = <String>[];
  if (overridePath != null && overridePath.trim().isNotEmpty) {
    candidates.add(overridePath.trim());
  }

  const definePath = String.fromEnvironment('PANESHIFT_ENGINE_EXE');
  if (definePath.isNotEmpty) {
    candidates.add(definePath);
  }

  final envPath = Platform.environment['PANESHIFT_ENGINE_EXE'];
  if (envPath != null && envPath.trim().isNotEmpty) {
    candidates.add(envPath.trim());
  }

  final sep = Platform.pathSeparator;
  final exeDir = File(Platform.resolvedExecutable).parent.path;
  candidates.add('$exeDir${sep}paneshift_engine.exe');

  var current = Directory.current;
  for (var depth = 0; depth < 6; depth++) {
    final base = current.path;
    candidates.add(
      '$base${sep}build_win${sep}engine${sep}apps${sep}paneshift_engine${sep}paneshift_engine.exe',
    );
    candidates.add(
      '$base${sep}build_win${sep}RelWithDebInfo${sep}engine${sep}apps${sep}paneshift_engine${sep}paneshift_engine.exe',
    );
    candidates.add(
      '$base${sep}build_win${sep}Debug${sep}engine${sep}apps${sep}paneshift_engine${sep}paneshift_engine.exe',
    );
    final parent = current.parent;
    if (parent.path == current.path) {
      break;
    }
    current = parent;
  }

  for (final candidate in candidates) {
    if (File(candidate).existsSync()) {
      return File(candidate).absolute.path;
    }
  }
  return null;
}

class LaunchedEngine {
  LaunchedEngine({
    required this.process,
    required this.executablePath,
    required this.port,
    required this.authTokenHex,
    required Stream<String> stderrLines,
  }) : _stderrLines = stderrLines;

  final Process process;
  final String executablePath;
  final int port;
  final String authTokenHex;
  final Stream<String> _stderrLines;

  int get enginePid => process.pid;
  Stream<String> get stderrLines => _stderrLines;
  Future<int> get exitCode => process.exitCode;

  Future<void> terminateIfAlive() async {
    process.kill();
  }
}

class EngineLauncher {
  static Future<LaunchedEngine> launch({
    String? enginePathOverride,
    Duration readyTimeout = const Duration(seconds: 10),
  }) async {
    final exePath = resolveEngineExecutable(overridePath: enginePathOverride);
    if (exePath == null) {
      throw FileSystemException(
        'Cannot find paneshift_engine.exe. Build engine first or set PANESHIFT_ENGINE_EXE.',
      );
    }

    final tokenHex = generateAuthTokenHex();
    // Tenet T2 / Security: Never pass auth token on CLI args; only pass --parent-pid.
    final process = await Process.start(exePath, <String>[
      '--parent-pid',
      '$pid',
    ], runInShell: false);

    final stderrController = StreamController<String>.broadcast();
    process.stderr
        .transform(utf8.decoder)
        .transform(const LineSplitter())
        .listen(
          (line) {
            if (!stderrController.isClosed) {
              stderrController.add(line);
            }
          },
          onDone: () {
            if (!stderrController.isClosed) {
              unawaited(stderrController.close());
            }
          },
        );

    final readyCompleter = Completer<int>();
    late final StreamSubscription<String> stdoutSub;
    stdoutSub = process.stdout
        .transform(utf8.decoder)
        .transform(const LineSplitter())
        .listen(
          (line) {
            if (readyCompleter.isCompleted || line.trim().isEmpty) {
              return;
            }
            try {
              final decoded = jsonDecode(line);
              if (decoded is Map<String, dynamic> && decoded['ready'] == true) {
                final port = (decoded['port'] as num?)?.toInt();
                if (port != null && port > 0 && port <= 65535) {
                  readyCompleter.complete(port);
                }
              }
            } catch (_) {
              // Ignore non-JSON preamble if any.
            }
          },
          onError: (Object error) {
            if (!readyCompleter.isCompleted) {
              readyCompleter.completeError(error);
            }
          },
          onDone: () {
            if (!readyCompleter.isCompleted) {
              readyCompleter.completeError(
                StateError(
                  'paneshift_engine exited before emitting ready port',
                ),
              );
            }
          },
        );

    try {
      process.stdin.writeln(tokenHex);
      await process.stdin.flush();
      await process.stdin.close();

      final port = await readyCompleter.future.timeout(readyTimeout);
      await stdoutSub.cancel();
      return LaunchedEngine(
        process: process,
        executablePath: exePath,
        port: port,
        authTokenHex: tokenHex,
        stderrLines: stderrController.stream,
      );
    } catch (_) {
      await stdoutSub.cancel();
      process.kill();
      rethrow;
    }
  }
}
