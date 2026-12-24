<!-- Copyright (c) 2026 ITERFORM. SPDX-License-Identifier: AGPL-3.0-or-later OR LicenseRef-ITERFORM-Commercial -->

# Application Roster — Wave 8 Decision

## Status: Staged for Future Waves

This document captures the design decisions for what apps "I" (the architect agent) need inside the castle, how to control/monitor them, and what can be staged now vs. deferred.

---

## Current Image State (Debian 13 Trixie)

**Installed:**
- urxvt (terminal, wave 8 default)
- i3 window manager
- i3status (bar)
- fastfetch (system info)
- x11vnc (observation)
- desktopd (IPC control)

**Not Installed (candidates for future waves):**
- Firefox/Electron browsers — heavy, not available in base apt
- Telegram Desktop — needs Qt deps, not in base apt
- Discord — needs Electron or web wrapper, not in base apt
- gedit/editor — not needed for agent workflows
- nautilus/files — not needed for agent workflows

---

## Design Principles

### 1. **Terminal-First** (Current: Wave 8)
The primary control surface is the terminal window. All agent actions are visible:
- Commands appear in real-time
- Output is readable by user via VNC
- PTY is writable from `podman exec` for automation

**Already working:**
- urxvt with Hermelin theme (slate/amber)
- fastfetch banner on startup
- PTY accessible at `/dev/pts/N` for command injection

### 2. **Browser — Deferred (Wave 9+)**
**Why defer:**
- Firefox ESR is ~150MB installed (image bloat)
- Most web tasks can be done via curl/wget or headless browser
- No X11 GUI automation framework available (no xdotool, no pyautogui)

**When to add:**
- If agent needs to navigate complex web UIs that can't be scripted
- If user wants to watch browsing sessions live

**Approach options:**
1. **Firefox ESR** — full GUI, heavy, needs font packages
2. **Chromium headless + Xvfb** — lighter, but less realistic
3. **Web wrapper for specific apps** (e.g., discord-web, telegram-web)

**Control/monitor strategy:**
- Firefox: no good automation API for X11; rely on VNC observation only
- Chromium: CDP (Chrome DevTools Protocol) for automation if headless
- Web apps: use their CLI/API equivalents (e.g., telegram-cli, discord.py)

### 3. **Telegram — API-First, Not GUI**
**Decision:** Use telegram-cli or telegram-bot API, not the desktop GUI.

**Rationale:**
- Desktop telegram needs Qt5/6, not in base image
- Agent needs to *send/receive* messages, not click buttons
- CLI tools can be scripted, monitored via terminal output

**Available in Debian 13:**
- `telegram-cli` — old, unmaintained, but functional
- `td-cli` — newer, Telegram DBus API
- `python-telegram-bot` — most flexible, but needs Python deps

**Monitoring:** All telegram-cli output appears in terminal, visible via VNC.

### 4. **Discord — API-First, Not GUI**
**Decision:** Use discord.py or REST API, not the Electron GUI.

**Rationale:**
- Discord desktop is Electron (~200MB), heavy
- Agent needs to send/read messages, not manage servers
- discord.py is well-maintained, Python-based

**Available:**
- `discord.py` — needs Python 3.8+, pip install
- REST API via curl — simplest, but rate-limited

**Monitoring:** Script output in terminal, visible via VNC.

### 5. **Editor/Files — Not Needed**
**Decision:** Agent doesn't need GUI editors or file managers.

**Rationale:**
- Agent writes code via terminal (vim, nano, sed, awk)
- File operations via shell commands (ls, cp, mv, etc.)
- GUI adds no value for automation

---

## Control & Monitor Architecture

### Observation (User watches agent)
- **VNC viewer** connected to `127.0.0.1:5900` (password auth)
- User sees exactly what agent sees: terminal output, window focus, mouse movements (if any)
- This is the primary observation channel (DoD §20)

### Control (Agent executes commands)
- **Terminal PTY injection:** `podman exec ... echo "command" > /dev/pts/0`
- **i3 IPC:** Launch apps via `desktop_launch` IPC verb
- **XTEST:** Synthetic input via `desktop_type` and `desktop_key`

### App-specific control
- **Telegram:** telegram-cli in terminal, monitored via PTY
- **Discord:** discord.py script in terminal, monitored via PTY
- **Browser (future):** CDP if Chromium, or VNC observation only if Firefox

---

## Image Optimization Strategy

**Current image size:** ~600MB (Debian 13 base + X11 + i3 + urxvt + fastfetch)

**Adding Firefox:** +150MB (not worth it unless browser UI automation is critical)

**Adding Telegram Desktop:** +100MB (Qt deps, not worth it vs. CLI)

**Adding Discord Desktop:** +200MB (Electron, not worth it vs. API)

**Conclusion:** Keep image lean. Use CLI/API tools for Telegram/Discord. Add browser only if a specific use case demands it.

---

## Manifest Update (Staged)

The `applications.yaml` already declares browser/editor/files as `enabled: false`. This is correct.

**What to add when needed:**
```yaml
telegram-cli:
  executable: /usr/bin/telegram-cli
  enabled: false  # not installed; enable after apt install telegram-cli
  
discord-bot:
  executable: /usr/bin/python3
  args: ["/opt/discord-bot.py"]
  enabled: false  # script not yet written; enable after implementation
```

---

## Next Steps (Future Waves)

1. **Wave 9 (optional):** Install telegram-cli, write a test script
2. **Wave 10 (optional):** Write discord.py bot, test in terminal
3. **Wave 11 (if needed):** Add Firefox ESR, test VNC visibility
4. **No wave needed:** Editor/files — not needed for agent workflows

---

## Summary

- **Terminal-first** is the right design. Everything the agent does should be visible in the terminal.
- **CLI/API for Telegram/Discord**, not GUI. Agent needs functionality, not window management.
- **Browser deferred** unless a specific automation need arises. Firefox is too heavy for the marginal benefit.
- **VNC observation** is sufficient for user to watch the agent work. No need for additional monitoring layers.

The castle is a **working environment**, not a showcase. Every app must justify its image weight in functionality.