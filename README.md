# Discord OpenH264 → System FFmpeg Shim (Manjaro Linux)

Routes Discord's incoming H.264 video decoding from Cisco's OpenH264 library to the system's FFmpeg H.264 decoder without breaking Discord's on-disk integrity checks.

---

## Why This Exists

On Linux, Discord's bundled FFmpeg is stripped of H.264 decoding support. When an incoming H.264 stream arrives:
1. Discord checks its cached `libopenh264-*.so` file on disk against an expected hash (both at startup and before joining a call).
2. If the file on disk is modified, Discord rejects it and passes `libopenh264=0, libopenh264_path=` to `discord_voice.node`.
3. `discord_voice` then falls back to its stripped bundled FFmpeg, fails with `avcodec_open2 error: -1313558101`, and shows a failed video/camera error (`Error: 2012`) on the remote user's tile.

**Solution:** Leave Cisco's original `libopenh264` library untouched on disk so Discord's integrity checks always pass, and intercept `dlopen()` at runtime via `LD_PRELOAD` to load a custom shim instead.

---

## Architecture

```text
~/.local/bin/discord (sets LD_PRELOAD)
  └── Discord process
        ├── Integrity check reads ~/.config/discord/discord_asset_cache/openh264/libopenh264-*.so
        │     └── Untouched Cisco binary → hash check PASSES → libopenh264=1
        └── discord_voice calls dlopen(".../discord_asset_cache/openh264/libopenh264-*.so")
              └── Intercepted by libopenh264-redirect.so
                    └── Redirects to libopenh264-shim.so
                          └── Loads system FFmpeg H.264 decoder in an isolated linker namespace (dlmopen)
```

* **`libopenh264-redirect.so`:** Minimal C library loaded via `LD_PRELOAD`. Wraps `dlopen()` using `dlsym(RTLD_NEXT, "dlopen")`. Only paths containing `discord_asset_cache/openh264/libopenh264` are redirected to `libopenh264-shim.so`; all other `dlopen()` calls pass through normally.
* **`libopenh264-shim.so`:** Implements the 7 public OpenH264 C API entry points (`WelsCreateDecoder`, `WelsDestroyDecoder`, `WelsCreateSVCEncoder`, `WelsDestroySVCEncoder`, `WelsGetCodecVersion`, `WelsGetCodecVersionEx`, `WelsGetDecoderCapability`). Loads system `libavcodec` in an isolated namespace (`dlmopen(LM_ID_NEWLM, ...)`) to prevent symbol collisions with Discord's bundled FFmpeg.

---

## File Layout

| Path | Purpose |
|---|---|
| `~/.local/share/discord-openh264-shim/dlopen_redirect.c` | Source for the `LD_PRELOAD` `dlopen()` redirector |
| `~/.local/share/discord-openh264-shim/libopenh264-redirect.so` | Compiled redirector injected into Discord |
| `~/.local/share/discord-openh264-shim/shim.cpp` | Source for the OpenH264 → system FFmpeg decoder shim |
| `~/.local/share/discord-openh264-shim/libopenh264-shim.so` | Compiled shim loaded by `discord_voice` |
| `~/.local/share/discord-openh264-shim/libopenh264-2.7.0-linux64.8.so.orig` | Backup copy of Cisco's original library |
| `~/.config/discord/discord_asset_cache/openh264/libopenh264-*.so` | Untouched Cisco library (must stay unmodified for hash checks) |
| `~/.local/bin/discord` | User launch wrapper that exports `LD_PRELOAD` |
| `/tmp/discord-openh264-shim.log` | Runtime debug log (if debug logging is enabled in `shim.cpp`) |

---

## Launch Wrapper (`~/.local/bin/discord`)

The wrapper script prepends `libopenh264-redirect.so` to `LD_PRELOAD` right before launching Discord:

```bash
SHIM_REDIRECT="$HOME/.local/share/discord-openh264-shim/libopenh264-redirect.so"
if [ -f "$SHIM_REDIRECT" ]; then
    export LD_PRELOAD="${SHIM_REDIRECT}${LD_PRELOAD:+:$LD_PRELOAD}"
fi
```

> **Note:** Make sure no stale background/tray `Discord` process is running when testing changes—Electron's single-instance lock hands off new launches to an existing process and ignores the new `LD_PRELOAD`. Run `pkill -x Discord` before relaunching.

---

## Rebuilding

### 1. Rebuild the `LD_PRELOAD` Redirector
```bash
gcc -O2 -shared -fPIC -Wall -Wextra \
    ~/.local/share/discord-openh264-shim/dlopen_redirect.c -ldl \
    -o ~/.local/share/discord-openh264-shim/libopenh264-redirect.so
```

### 2. Rebuild the OpenH264 Shim
> **Important:** Do **not** link `-lavcodec` directly into `libopenh264-shim.so`. It must load system FFmpeg dynamically at runtime via `dlmopen` so it stays isolated from Discord's bundled FFmpeg.

```bash
g++ -O2 -shared -fPIC -Wall -Wextra \
    $(pkg-config --cflags libavcodec libavutil) \
    ~/.local/share/discord-openh264-shim/shim.cpp -ldl \
    -o ~/.local/share/discord-openh264-shim/libopenh264-shim.so
```

### 3. Quick Linker Sanity Check (`RTLD_NOW`)
Verify the shim has no unresolved symbols before launching Discord:
```bash
python3 -c 'import ctypes, os; ctypes.CDLL(os.path.expanduser("~/.local/share/discord-openh264-shim/libopenh264-shim.so"), mode=os.RTLD_NOW); print("RTLD_NOW OK")'
```

---

## Verification & Troubleshooting

### Check that the redirector is loaded in Discord
Check `/proc/*/maps` rather than `/proc/*/environ` (Electron/Chromium sandboxing can hide or scrub `LD_PRELOAD` in `environ`):
```bash
grep -Hi "libopenh264-redirect.so" /proc/[0-9]*/maps 2>/dev/null | head -n 5
```

### Check that the shim initialized during a call
Join a voice channel with an incoming H.264 video stream and inspect the shim log:
```bash
cat /tmp/discord-openh264-shim.log
```
Expected output:
```text
CONSTRUCTOR: shim dlopen succeeded
CALL: WelsCreateDecoder
OK: system FFmpeg H.264 decoder loaded in isolated namespace
CALL: Initialize
OK: Initialize succeeded
```

### Check Discord's WebRTC log
```bash
grep -aiE "Setting OpenH264|libopenh264=|avcodec_open2" ~/.config/discord/logs/discord-webrtc_0 | tail -n 15
```
* **Healthy:** Shows `libopenh264=1` and `Setting OpenH264 library path to: .../libopenh264-*.so`.
* **Broken integrity check:** Shows `libopenh264=0, libopenh264_path=` followed by `avcodec_open2 error: -1313558101`. Confirm that:
  1. **OpenH264 Video Codec** is toggled **ON** in `Discord → Settings → Voice & Video`.
  2. The cached `.so` under `~/.config/discord/discord_asset_cache/openh264/` has not been overwritten with the shim.

---

## Maintenance

* **Discord updates:** Should survive automatically. The redirector matches the substring `discord_asset_cache/openh264/libopenh264`, so minor Cisco OpenH264 version bumps in the filename continue to match. If Discord ever changes the cache directory name, update the `strstr()` path in `dlopen_redirect.c` and recompile.
* **Manjaro / FFmpeg updates:** If a system update bumps FFmpeg's major `libavcodec` ABI/soname, recompile `libopenh264-shim.so` against the new system headers (and update the `libavcodec.so.XX` soname inside `shim.cpp` if hardcoded).
* **App menu launches:** If you launch Discord from a desktop launcher instead of a terminal, ensure your `.desktop` file calls `~/.local/bin/discord` (or sets `env LD_PRELOAD=...`) rather than `/usr/bin/discord` directly.

---

## Rollback / Uninstall

1. Remove the `SHIM_REDIRECT` / `LD_PRELOAD` block from `~/.local/bin/discord`.
2. Delete the shim directory and temporary log:
   ```bash
   rm -rf ~/.local/share/discord-openh264-shim /tmp/discord-openh264-shim.log
   ```
3. Restart Discord (`pkill -x Discord && discord &`). Because Cisco's cached library was kept untouched, Discord immediately returns to stock behavior.
