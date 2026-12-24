<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# PROTOCOL — the desktopd wire protocol

Reference for the control API between a host-side client and the in-container
`desktopd` daemon. Everything here is read off the code, not assumed:
`src/desktop/protocol.cpp`, `include/desktop/protocol.hpp`,
`src/desktop/server.cpp`, `src/desktop/tool_schema.cpp`,
`src/desktop/tool_handler.cpp`, `src/desktop/core.cpp`,
`include/desktop/errors.hpp`. PLAN.md §9 (protocol) and §10 (verification)
are the contract; where the implementation and the plan's example tool list
diverge, the implementation wins and the divergence is noted.

## 1. Transport

- **AF_UNIX / SOCK_STREAM only.** No TCP listener exists for the control API
  (`server.cpp` binds `AF_UNIX` exclusively).
- Default path: `/run/ariadne/desktop.sock` inside the container
  (`ServerConfig::socket_path`, overridable with `DESKTOPD_SOCKET`). The
  runtime dir is bind-mounted, so the host reaches it at
  `~/.local/share/ariadne-desktop/run/desktop.sock`.
- The socket is `chmod 0600` — operator UID only. Stale socket files are
  unlinked before bind.
- **One request per connection.** The daemon accepts one client at a time
  (a second concurrent connection is accepted and immediately closed),
  serves exactly one request, writes the response frame, and closes the
  connection. `DesktopClient::call()` therefore reconnects per call.
- A per-request deadline applies: `ServerConfig::request_timeout_ms = 10000`.
  On expiry the daemon closes the connection (client-side this surfaces as
  `Disconnected` / `Timeout`).
- Reads are bounded and resumable: `FrameReader` never assumes one `read()`
  delivers one frame; the server reads in 16 KiB chunks.

## 2. Framing

Every frame on the wire — request or response, either direction:

```text
uint32 metadata_length   (little-endian)
uint32 binary_length     (little-endian)
metadata bytes           (metadata_length; a JSON envelope, UTF-8)
binary bytes             (binary_length; optional attachment, may be 0)
```

- Both length fields are `uint32`, **little-endian**, fixed (`putU32LE` /
  `getU32LE` in `protocol.cpp`). There is no endianness negotiation.
- Lengths are validated **before any allocation** (`FrameReader::nextFrame`).
- The buffer cap is `8 + kMaxMetadataBytes + kMaxBinaryBytes`; anything that
  would exceed it is a sticky protocol violation → error frame + connection
  drop.
- A frame with `binary_length == 0` is the normal case. The binary channel is
  used only for screenshot PNGs (§5).

### Byte-level example

A `desktop_status` request whose metadata JSON is 127 bytes:

```text
7F 00 00 00   00 00 00 00   {metadata JSON, 127 bytes}   (no binary)
└ meta_len ┘  └ bin_len ┘
   = 127 LE       = 0
```

The header is always exactly 8 bytes; metadata follows immediately, then the
binary payload.

## 3. Envelopes

`protocol_version` is **1** (`kProtocolVersion`). Requests carrying any other
version are rejected (`parseRequest`: "unsupported protocol_version N").

### Request

```json
{
  "protocol_version": 1,
  "request_id": "unique-id",
  "method": "desktop_snapshot",
  "params": {}
}
```

- `protocol_version` (number, must be 1), `request_id` (string), `method`
  (string) are required. `params` is optional — absent or non-object params
  are treated as `{}`.

### Response

```json
{
  "protocol_version": 1,
  "request_id": "unique-id",
  "ok": true,
  "revision": 184,
  "data": {},
  "error": null
}
```

- `revision` is a uint64. The server copies it from `data.revision` when the
  handler's data carries one (`server.cpp::processFrame`), else 0.
- `data` is always a JSON object (a non-object result is coerced to `{}`).
- `error` is `null` on success, otherwise an object `{code, message}` (§6).
- `ok: false` always accompanies a non-null `error`.

### Error response

Built by `buildErrorFrame()`:

```json
{
  "protocol_version": 1,
  "request_id": "unique-id",
  "ok": false,
  "revision": 0,
  "data": {},
  "error": { "code": "stale_session", "message": "click/scroll capture_id does not match ..." }
}
```

Framing-level errors (bad length, oversized frame, unparsable request) are
answered with an empty `request_id` — the request itself could not be read.

## 4. Size limits

Enforced constants (verified in code):

| Limit | Value | Enforced where |
|---|---|---|
| Control/metadata JSON | 1 MiB = `1 << 20` = 1 048 576 B | `kMaxMetadataBytes`, `protocol.hpp`; checked in `FrameReader::nextFrame` (`metadata_length exceeds limit`) |
| Binary payload | 8 MiB = `8 << 20` = 8 388 608 B | `kMaxBinaryBytes`, `protocol.hpp`; checked in `FrameReader::nextFrame` (`binary_length exceeds limit`) |
| Largest whole frame | 8 + 1 MiB + 8 MiB = 9 445 384 B | `FrameReader::feed` cap; `server.cpp::kMaxFrameBytes` |
| Screenshot PNG | default 8 MiB (`8 << 20`) | `CaptureSettings::max_png_bytes` (`config.hpp`), enforced in `core.cpp::captureNow` → `protocol_error` "PNG exceeds configured max_png_bytes"; config accepts 1 B … 1 GiB |

The daemon never silently truncates: oversized output fails with
`protocol_error` instead of being cut.

## 5. Methods

Routing (`server.cpp::processFrame`): methods beginning `desktop_` go to the
installed tool handler; `health` is served directly; anything else →
`invalid_request` ("unknown method: X"). If the desktop core never opened
(session not READY), every `desktop_` method → `not_ready` before the
handler is even consulted.

### `health`

No params. Response `data`:

```json
{ "health": "READY", "display": 0, "restarts": 0 }
```

`health` ∈ `STARTING | READY | FAILED` (`HealthState`, `session.hpp`).

### `desktop_*` tools — the implemented surface

`tool_schema.cpp` is the single source of truth. Validation is strict:
`params` must be an object, every `required` key must be present with the
declared type, integer bounds are checked, and **unknown keys are rejected**
(`invalid_request`). Window-addressed tools accept exactly one of
`window_id` / `title` (the either-or is enforced in `tool_handler.cpp`,
not the schema): `window_id` is an integer 1…0x7FFFFFFF, `title` is a
unique-substring match.

| Method | Kind | Required params | Optional params |
|---|---|---|---|
| `desktop_status` | read | — | — |
| `desktop_snapshot` | read | — | — |
| `desktop_launch` | launch | `app_id` (string) | — |
| `desktop_focus` | focus | target pair | — |
| `desktop_click` | click | `dx`, `dy` (int, ±100000), `capture_id` (int ≥1), `revision` (int ≥0) | target pair, `right` (bool), `double_click` (bool) |
| `desktop_type` | type | `text` (string) | `secret` (bool) |
| `desktop_key` | key | `keys` (array of strings, non-empty) | — |
| `desktop_scroll` | scroll | `clicks` (int, −100…100; >0 down), `capture_id`, `revision` | target pair, `dx`, `dy` |
| `desktop_wait` | wait | `title` (string) | `gone` (bool), `timeout_ms` (1…30000, default 5000) |
| `desktop_close` | close | target pair | — |
| `desktop_clipboard_set` | — | `text` (string) | — |

> PLAN.md §11's MVP table lists `desktop_screenshot` and `desktop_windows`;
> the implemented surface merges both into `desktop_snapshot` (full window
> tree + PNG in one roundtrip) and adds `desktop_clipboard_set`. Document
> here = what the binary actually serves.

Action kinds (`ActionKind`, `action.hpp`): `launch, focus, click, type, key,
scroll, close, wait, capture, observe`. Mutating: everything except
`wait/capture/observe`.

### Read-only results

`desktop_status` → `data`:

```json
{
  "revision": 184,
  "window_count": 3,
  "i3_connected": true,
  "capture_backend": "shm",
  "focused_window": "xterm",
  "focused_workspace": "1: web",
  "catalog": "...",
  "config": "..."
}
```

(`capture_backend` ∈ `shm | xgetimage | none`, `capture.cpp`.)

`desktop_snapshot` → `data` **plus the PNG as the frame's binary payload**
(the only method that uses the binary channel):

```json
{
  "revision": 184,
  "capture_id": 43,
  "timestamp_ms": 1797683200000,
  "windows": [
    { "id": 12582914, "title": "xterm", "workspace": "1: web",
      "x": 0, "y": 0, "width": 800, "height": 600,
      "focused": true, "floating": false, "visible": true }
  ],
  "focused_window_title": "xterm",
  "focused_workspace": "1: web"
}
```

`desktop_wait` → on success `data`: `{ "title": ..., "gone": ...,
"condition_met": true }`; on timeout → `error.code = "timeout"` (or
`not_ready` if a state refresh failed while polling).

`desktop_clipboard_set` → `data`: `{ "set": true, "bytes": <len> }`.

## 6. The action model at the protocol level

Every mutating tool call becomes one `DesktopAction` with an `action_id` and
runs the fixed pipeline (`core.cpp::dispatch`): pump → refresh i3 tree →
serialize (§9.2: one mutating action at a time; a loser gets `busy`
"another action is in flight") → resolve target → grounding gate → policy
gate → execute → settle → verify.

A successful mutating response carries the action result in `data`:

```json
{
  "action_id": 7,
  "state": "VERIFIED",
  "ok": true,
  "detail": "window 12582914 focused in tree after focus command",
  "revision": 185,
  "capture_id": 44
}
```

- `state` ∈ the §10 verification vocabulary: `REJECTED | DISPATCHED |
  EXECUTED | VERIFIED | FAILED | UNKNOWN` (`ActionState`). XTEST bytes going
  out is **never** reported as `VERIFIED`; `DISPATCHED` means injected,
  postcondition not checked.
- `ok` is true exactly for `VERIFIED / EXECUTED / DISPATCHED`. A
  `DISPATCHED` action still answers `ok: true` at the envelope level but the
  `state` string tells the caller whether the effect was verified.
- `detail` is the evidence: what was checked, how.
- `revision` is the post-action window-state revision; the envelope's
  top-level `revision` mirrors it.
- `capture_id` appears only when the action produced a capture (launch
  verification captures a fresh frame as evidence).
- On failure the same fields are collapsed into an error frame with code
  `res.error` and message `"<state>=<STATE>: <detail>"`.

### Grounding: capture IDs and revisions

Coordinate actions (`desktop_click`, `desktop_scroll`) are grounded on the
observation the model acted on: `capture_id` and `revision` must match the
daemon's latest capture and current revision. The check runs **before**
policy; stale grounding is the dedicated error `stale_session`
("... re-observe required"), not a generic rejection. Every snapshot mints a
new `capture_id` and the window-state revision increments on tree change —
so a click grounded on an old snapshot fails with `stale_session` and the
caller must re-snapshot.

### Example: full roundtrip (click, grounded)

Request frame:

```json
{ "protocol_version": 1, "request_id": "c1", "method": "desktop_click",
  "params": { "window_id": 12582914, "dx": 450, "dy": 220,
              "capture_id": 43, "revision": 184 } }
```

Response frame (`data` = action result):

```json
{ "protocol_version": 1, "request_id": "c1", "ok": true, "revision": 185,
  "data": { "action_id": 8, "state": "DISPATCHED", "ok": true,
            "detail": "click dispatched; no verifiable postcondition supplied",
            "revision": 185 },
  "error": null }
```

`binary_length` is 0 — PNGs never ride along except on `desktop_snapshot`.

## 7. Error codes

Wire codes are the snake_case names in `errors.hpp`
(`errorCodeToString` / `parseErrorCodeString` — the same strings both ways).
Complete enumeration:

| Wire code | Meaning | When it surfaces |
|---|---|---|
| `unavailable` | runtime not installed / binary missing | default failure code; socket bind/spawn failures; post-action refresh failure on verify |
| `not_ready` | session stack not READY | any `desktop_` method before core open; i3 reconnect failure; wait polling with refresh failure |
| `protocol_error` | framing/envelope malformed or oversized | bad length fields, oversized frame, unparsable request, PNG over `max_png_bytes` |
| `invalid_request` | well-formed but unknown/invalid method or params | unknown method, missing/extra/wrong-typed params, empty `keys`, bad target pair |
| `not_found` | target window / workspace not found | target resolution miss; app not in catalog or disabled; window vanished pre-dispatch |
| `stale_session` | revision/capture stale, re-observe required | grounding gate on click/scroll (§6) |
| `disconnected` | transport connection lost mid-flight | client-side: EOF/poll error during a call (also used internally toward i3) |
| `rejected` | policy rejected the action | policy Deny or NeedApproval (MVP has no approval channel — fails closed) |
| `timeout` | deadline expired | `desktop_wait` condition not met within `timeout_ms`; client-side roundtrip deadline |
| `verification_failed` | action dispatched, postcondition not met | verify outcome `FAILED`/`UNKNOWN` without a more specific code |
| `requested` | action accepted, still in flight (non-final) | defined; not emitted by the current build |
| `restarted` | session restarted; caller must re-observe | defined; not emitted by the current build |
| `shutdown` | daemon stopping | defined; not emitted by the current build |
| `busy` | another action owns the desktop | second mutating action while one is in flight (§9.2) |
| `command_failed` | remote command answered success=false (i3) | i3 IPC reply with `success=false` |

Client-side mapping (`client.cpp`): wire `error.code` is parsed back into
the enum; transport loss → `Disconnected`, deadline → `Timeout`, framing
violation → `ProtocolError`, malformed body → `InvalidRequest`.

## 8. Invariants worth memorising

1. Framing is 8-byte LE length header + metadata + optional binary; limits
   are checked before allocation, always.
2. One request per connection; the daemon closes after every response.
3. `protocol_version` must be exactly 1 in both directions.
4. PNGs ride the binary channel — never base64-in-JSON.
5. Mutating actions answer with a §10 state; `DISPATCHED` ≠ `VERIFIED`, and
   the wire tells you which you got.
6. Click/scroll without fresh `capture_id` + `revision` → `stale_session`.