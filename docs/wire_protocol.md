# PaneShift Wire Protocol Specification (v1)

> **Status**: Phase 0 (A2) Local Control IPC Frozen · Phase 1+ Cross-Machine Wire Format Draft  
> **Tenets**: T1 (zero `dart:ffi`), T2 (UI/Engine decoupled), T4 (platform-independent `core/`)

---

## 1. Phase 0 Local Control IPC (`paneshift_app` ↔ `paneshift_engine`)

On Windows, the Flutter control shell (`paneshift.exe`) and the native C++20 engine (`paneshift_engine.exe`) run as separate processes and communicate over loopback TCP (`127.0.0.1`).

### 1.1 Bootstrap & Secret Token Handoff

1. **Process Launch**:
   - The client spawns `paneshift_engine.exe` with non-secret arguments only (for example `--parent-pid <pid>`).
   - **Prohibited**: Passing any auth token via `--token`, environment variable inheritance, or command-line arguments.
2. **256-bit Token via `stdin`**:
   - Client generates 32 cryptographically random bytes (`Random.secure()`), encoded as 64 hexadecimal characters (`[0-9a-f]{64}`).
   - Client writes `<64-hex-token>\n` to the engine's anonymous `stdin` pipe, flushes, and immediately closes `stdin` write end.
   - Engine reads the token, validates exact 64-hex format, wipes temporary buffers, and immediately closes its `STD_INPUT_HANDLE`.
3. **Port Discovery via `stdout`**:
   - Engine binds `127.0.0.1:0` with `SO_EXCLUSIVEADDRUSE`.
   - Engine writes a single newline-delimited JSON object to `stdout` and flushes:
     ```json
     {"ready":true,"port":54321}
     ```
   - All engine diagnostic logs go to `stderr` or log files, never `stdout`.

---

### 1.2 Binary Framing

Every message over the loopback TCP socket uses a 4-byte big-endian length prefix followed by UTF-8 JSON:

```text
+-----------------------------------+-----------------------------------+
| payload_len (uint32_be, 4 bytes)  | UTF-8 JSON payload (N bytes)      |
+-----------------------------------+-----------------------------------+
```

- Minimum `payload_len`: `1` byte.
- Maximum `payload_len`: `4,194,304` bytes (`4 MiB`).
- Any frame with `payload_len == 0` or `payload_len > 4 MiB`, or invalid UTF-8 / malformed JSON, causes immediate socket closure.

---

### 1.3 Connection Authentication (Frame #1)

The **very first frame** sent on every accepted TCP connection **must** be `auth` within the engine auth timeout (5 seconds):

**Client → Engine (`auth`)**
```json
{
  "op": "auth",
  "request_id": 1,
  "token": "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
}
```

- Engine compares the normalized 64-hex token in **constant time**.
- **Failure** (missing `auth`, wrong token, non-`auth` first frame, timeout): engine **immediately disconnects** the TCP socket without modifying active authenticated sessions.
- **Success**:
  ```json
  {
    "type": "response",
    "op": "auth",
    "request_id": 1,
    "ok": true,
    "error_code": 0,
    "message": "authenticated"
  }
  ```

---

### 1.4 Request / Response Contract

#### Common Status Object (`status`)
```json
{
  "state": "idle",
  "active_test_windows": 0,
  "uptime_us": 1250400,
  "open_window_ids": []
}
```
- `state`: `"idle"` | `"host_running"` | `"client_connected"` | `"shutting_down"`

#### `get_status`
- **Request**:
  ```json
  { "op": "get_status", "request_id": 2 }
  ```
- **Response**:
  ```json
  {
    "type": "response",
    "op": "get_status",
    "request_id": 2,
    "ok": true,
    "error_code": 0,
    "message": "ok",
    "window_id": 0,
    "status": {
      "state": "idle",
      "active_test_windows": 0,
      "uptime_us": 1250400,
      "open_window_ids": []
    }
  }
  ```

#### `open_test_window`
- **Request** (`window_id` optional/`0` for auto-assignment; `width`/`height` default `1280`×`720`; `title` optional):
  ```json
  {
    "op": "open_test_window",
    "request_id": 3,
    "window_id": 0,
    "width": 1280,
    "height": 720,
    "title": "PaneShift D3D11 Test Window"
  }
  ```
- **Response**:
  ```json
  {
    "type": "response",
    "op": "open_test_window",
    "request_id": 3,
    "ok": true,
    "error_code": 0,
    "message": "ok",
    "window_id": 1,
    "status": {
      "state": "client_connected",
      "active_test_windows": 1,
      "uptime_us": 1350000,
      "open_window_ids": [1]
    }
  }
  ```

#### `close_test_window`
- **Request** (`window_id` required, non-zero):
  ```json
  {
    "op": "close_test_window",
    "request_id": 4,
    "window_id": 1
  }
  ```
- **Response**:
  ```json
  {
    "type": "response",
    "op": "close_test_window",
    "request_id": 4,
    "ok": true,
    "error_code": 0,
    "message": "ok",
    "window_id": 1,
    "status": {
      "state": "idle",
      "active_test_windows": 0,
      "uptime_us": 2000000,
      "open_window_ids": []
    }
  }
  ```

#### `shutdown`
- **Request**:
  ```json
  { "op": "shutdown", "request_id": 5 }
  ```
- **Response**:
  ```json
  {
    "type": "response",
    "op": "shutdown",
    "request_id": 5,
    "ok": true,
    "error_code": 0,
    "message": "shutting_down",
    "window_id": 0,
    "status": {
      "state": "shutting_down",
      "active_test_windows": 0,
      "uptime_us": 2500000,
      "open_window_ids": []
    }
  }
  ```

---

### 1.5 Unsolicited Engine Events (`type = "event"`)

Event names (`event`):
- `state_changed`
- `test_window_opened`
- `test_window_closed`
- `window_closed_by_user` (emitted when user closes a native test window via `WM_CLOSE` / taskbar / `Alt+F4`)
- `telemetry_tick` (emitted periodically every **500 ms**)
- `error`

**Standard Event Example (`window_closed_by_user`)**
```json
{
  "type": "event",
  "event": "window_closed_by_user",
  "state": "idle",
  "window_id": 1,
  "timestamp_us": 3100000,
  "error_code": 0,
  "detail": "Test window closed by user"
}
```

**Periodic Telemetry Event (`telemetry_tick`, 500 ms)**
```json
{
  "type": "event",
  "event": "telemetry_tick",
  "state": "client_connected",
  "window_id": 0,
  "timestamp_us": 3500000,
  "error_code": 0,
  "detail": "telemetry",
  "status": {
    "state": "client_connected",
    "active_test_windows": 1,
    "uptime_us": 3500000,
    "open_window_ids": [1]
  },
  "windows": [
    {
      "window_id": 1,
      "fps": 60.0,
      "avg_interval_ms": 16.667,
      "jitter_stddev_ms": 0.142,
      "max_interval_ms": 17.05,
      "frame_count": 210,
      "width": 1280,
      "height": 720
    }
  ]
}
```

---

## 2. Media Binary Header (32-Byte Big-Endian, Frozen in Phase 0 A1)

Implemented in `engine/core/include/paneshift/core/types.hpp` and `engine/core/src/media_header.cpp`:

```text
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|         Magic(0x5053)         |Ver(4b)|Typ(4b)|   Codec/Fmt   |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                           WindowId                            |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|          StreamEpoch          |         Flags (uint16)        |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       SliceIdx (uint16)       |     TotalSlices (uint16)      |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                        FrameSeq (uint32)                      |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    PtsUs High (uint32)                        |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                    PtsUs Low  (uint32)                        |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|       ContentW (uint16)       |       ContentH (uint16)       |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

---

## 3. Cross-Machine CBOR Control Protocol (Reserved for Phase 1 B2+)

Cross-machine control messages (`Hello`, `HelloAck`, `ListWindows`, `StartWindow`, `StopWindow`, `RequestKeyframe`, `Ping`, `Pong`, input/IME events) will be specified in Phase 1 (B2/B3) using Length-Prefixed CBOR over `ITransport`.
