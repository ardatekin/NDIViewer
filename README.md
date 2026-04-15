# NDIViewer

A Qt6-based multi-channel NDI stream viewer. Receives up to 2 simultaneous NDI video+audio streams from the network and displays them in separate frames using dedicated threads per channel.

---

## Architecture

### High-Level Overview

```
┌─────────────────────────────────────────────────────────────┐
│                 NDIMainWindow  (Main / UI Thread)            │
│                                                              │
│  ┌──────────┐  ┌──────────┐   NDI Finder (persistent)       │
│  │ labelCH1 │  │ labelCH2 │   sourceToChannelMap            │
│  └──────────┘  └──────────┘   ndiReceiverCH1 / CH2         │
│                                                              │
│  onFrameReadyCH1() ◄──────────────────┐                     │
│  onFrameReadyCH2() ◄──────────────────┼──── Qt::Queued      │
│  InitializeAudio() ◄──invokeMethod────┘                     │
└────────┬──────────────────────────────────────────────────-─┘
         │
         │  QMetaObject::invokeMethod (Qt::QueuedConnection)
         │
┌────────▼────────────────┐
│    discoveryThread       │
│  SourceDiscoveryWorker   │
│  QTimer (every 5s)  ────────► invokeMethod → DiscoverNDISources()
└─────────────────────────┘       (runs on main thread, safe for UI)

         DiscoverNDISources()
               │
               ├─ NDIlib_find_wait_for_sources()   (finder kept alive)
               ├─ NDIlib_find_get_current_sources()
               │
               ├─ New source found ──► CreateNDIReceiver()
               │                            │
               │                     ┌──────▼───────────────┐
               │                     │  videoThreadCH1 / CH2 │
               │                     │  VideoFrameWorker     │
               │                     │  NDI capture loop     │
               │                     │  UYVY/BGRA→QImage     │
               │                     │  per-worker audio sink │
               │                     └──────────────────────┘
               │
               └─ Source lost ──► cleanup label text
```

### Thread Summary

| Thread            | Class                  | Responsibility                                      |
|-------------------|------------------------|-----------------------------------------------------|
| Main thread       | `NDIMainWindow`        | UI, NDI init, receiver creation, audio sink init    |
| `discoveryThread` | `SourceDiscoveryWorker`| Periodic NDI source discovery (QTimer, every 5s)    |
| `videoThreadCH1`  | `VideoFrameWorker`     | CH1 NDI capture, pixel-format conversion, audio I/O |
| `videoThreadCH2`  | `VideoFrameWorker`     | CH2 NDI capture, pixel-format conversion, audio I/O |

### Source Discovery Flow

```
SourceDiscoveryWorker  (discoveryThread, QTimer 5s)
        │
        │  QMetaObject::invokeMethod(mainWindow,
        │      "DiscoverNDISources", Qt::QueuedConnection)
        ▼
NDIMainWindow::DiscoverNDISources()  ← runs on MAIN thread
        │
        ├─ NDIlib_find_wait_for_sources(finder, 1000ms)
        ├─ NDIlib_find_get_current_sources()
        │
        ├─ New source?
        │     └─ CreateNDIReceiver(i, ...)
        │           ├─ Copy NDIlib_source_t locally (avoids dangling ptr)
        │           ├─ NDIlib_recv_connect(receiver, &sourceCopy)
        │           └─ Start VideoFrameWorker on new QThread
        │
        └─ Lost source?
              └─ Update UI label text → "No Source"
```

### Video Frame Flow

```
NDIlib_recv_capture_v3()  ← blocks up to 1000ms, worker thread
        │
        ├─ NDIlib_FourCC_type_UYVY ──► convertUYVYToRGB32()
        └─ NDIlib_FourCC_video_type_BGRA ──► convertBGRAToRGB32()
                │
                └─ (non-null) emit frameReady(QImage)
                                    │
                                    ▼  Qt::QueuedConnection
                        NDIMainWindow::onFrameReadyCH1/2()
                                    │
                                    └─ QLabel::setPixmap(scaled 640×360)
```

### Audio Flow

```
NDIlib_recv_capture_v3() → NDIlib_frame_type_audio  (worker thread)
        │
        ├─ First frame on this worker:
        │     QMetaObject::invokeMethod(mainWindow,
        │         InitializeAudio(sr, ch, workerSink, workerDevice),
        │         Qt::BlockingQueuedConnection)  ← waits for main thread
        │
        └─ Subsequent frames:
              worker->audioDevice->write(p_data)  ← each channel independent
```

> Each `VideoFrameWorker` owns its own `QAudioSink` and `QIODevice`.  
> CH1 and CH2 audio are fully independent with no shared state.

---

## Key Design Decisions

- **NDI finder is created once** and lives for the application lifetime. It is never destroyed mid-session to avoid invalidating `ndiSources` pointers.
- **Source structs are copied** before passing to `NDIlib_recv_connect`, so receiver connections remain valid even across discovery refresh cycles.
- **UI is only touched from the main thread**: the discovery timer marshals calls back via `QMetaObject::invokeMethod` with `Qt::QueuedConnection`.
- **Per-worker audio sinks** prevent CH1/CH2 audio from sharing a single `QIODevice`.

---

## Supported Pixel Formats

| NDI FourCC               | Conversion              |
|--------------------------|-------------------------|
| `NDIlib_FourCC_type_UYVY`| `convertUYVYToRGB32()`  |
| `NDIlib_FourCC_video_type_BGRA` | `convertBGRAToRGB32()` |

---

## Dependencies

- Qt 6 (Widgets, Multimedia)
- NDI SDK 6 (`libndi`, headers in `NDI/include/`, libs in `NDI/lib/`)

---

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

## Run

```bash
./build/ndiViewer
```

---

## Testing with VLC

1. Open VLC → **Media → Stream**
2. Select a source (file, capture, etc.) → **Next**
3. Add destination: **NDI** (requires VLC NDI plugin or use `File → Stream → NDI output`)
4. Alternatively: `vlc --sout '#ndi{name=MyStream}' <input>`
5. NDIViewer will auto-discover the stream within ~5 seconds and display it in CH1 (or CH2 if CH1 is taken)

---

## Performance Notes

| Optimization | Detail |
|---|---|
| NDI color format | Receiver requests `BGRX_BGRA` so the SDK converts UYVY→BGRA internally with SIMD instead of the scalar C++ fallback |
| Zero-copy frame wrap | Video buffer is wrapped as `QImage` without copying; only the scaled-down 640×360 image crosses the thread boundary |
| Worker-side scaling | Downscaling happens in the worker thread with `FastTransformation` (bilinear) instead of the UI thread with `SmoothTransformation` (bicubic) |
| No sleep in video loop | Removed `msleep(10)` — `NDIlib_recv_capture_v3` already blocks up to 1000ms waiting for the next frame; extra sleep caused visible lag especially on WiFi |
| Bandwidth setting | Configured `NDIlib_recv_bandwidth_highest` for full-resolution reception |
| Progressive frames | `allow_video_fields = false` requests de-interlaced progressive frames |

---

## Deployment (DEB Package)

The project ships as a self-contained `.deb` for Ubuntu 22.04 amd64. All Qt6 and NDI shared libraries are bundled — no system Qt installation required.

### Package Structure

```
ndi-viewer_<version>_amd64.deb
└── DEBIAN/
│   ├── control       — Package metadata and runtime dependencies
│   ├── postinst      — Registers /usr/lib/ndi-viewer with ldconfig,
│   │                   sets QT_QPA_PLATFORM=xcb and plugin path via
│   │                   /etc/profile.d/ndi-viewer.sh
│   ├── prerm         — Pre-remove hook
│   └── postrm        — Cleans up ldconfig entry on uninstall
└── usr/
    ├── bin/
    │   └── ndiViewer                       ← application binary
    ├── lib/ndi-viewer/
    │   ├── libQt6{Core,Gui,Widgets,...}.so.6  ← bundled Qt 6.8.2
    │   ├── libicu*.so.73                      ← ICU (required by Qt)
    │   ├── libndi.so.6                        ← NDI SDK runtime
    │   └── platforms/
    │       └── libqxcb.so                     ← XCB platform plugin
    └── share/applications/
        └── ndi-viewer.desktop               ← GNOME/KDE launcher
```

### Bundled Libraries (from `build-deb.sh`)

```bash
# Qt6 modules
libQt6Core.so.6  libQt6Gui.so.6  libQt6Widgets.so.6
libQt6Multimedia.so.6  libQt6Network.so.6
libQt6DBus.so.6  libQt6XcbQpa.so.6

# ICU (Unicode — required by Qt)
libicu*.so.73

# NDI SDK runtime (with symlinks preserved)
libndi.so.6

# Qt platform plugin (xcb only; Wayland plugins removed)
platforms/libqxcb.so
```

### Package Metadata

| Field | Value |
|---|---|
| Package | `ndi-viewer` |
| Version | `1.0-9` (format: `<feature>.<packaging>`) |
| Architecture | `amd64` |
| Maintainer | Arda Tekin \<ardatekin78@gmail.com\> |
| Target OS | Ubuntu 22.04 |
| Runtime deps | `libc6`, `libstdc++6`, `libpulse0`, `libavahi-client3`, `libx11-6`, `libxcb1`, `libxkbcommon0` + XCB stack |

### Build the Package

```bash
cd /home/arda/PROJECTS/NDIViewer

# 1. Build the binary
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)

# 2. Copy binary into the package tree
cp build/ndiViewer deployment/ndi-viewer/usr/bin/

# 3. Bundle libraries (Qt + NDI + ICU)
#    Handled automatically by build-deb.sh — reads version from DEBIAN/control
cd deployment
./build-deb.sh
# Output: ndi-viewer_<version>_amd64.deb
```

> `build-deb.sh` reads `Package`, `Version`, and `Architecture` directly from `DEBIAN/control` and names the output file accordingly (e.g. `ndi-viewer_1.0-9_amd64.deb`). It also preserves NDI symlinks via `cp -d` and strips Wayland platform plugins.

### Install / Upgrade / Remove

```bash
# Install
sudo apt install ./ndi-viewer_1.0-9_amd64.deb

# Upgrade (bump version in DEBIAN/control first)
sudo apt install ./ndi-viewer_1.1-1_amd64.deb

# Check installed version
dpkg -l | grep ndi-viewer

# Uninstall (removes package and lifecycle scripts)
sudo apt purge ndi-viewer
```

### Post-install Behaviour

`postinst` automatically:
- Sets execute bit on `/usr/bin/ndiViewer`
- Registers `/usr/lib/ndi-viewer` with the dynamic linker via `/etc/ld.so.conf.d/ndi-viewer.conf` + `ldconfig`
- Creates `/etc/profile.d/ndi-viewer.sh` which sets:
  ```bash
  export QT_QPA_PLATFORM=xcb                              # Force X11 (Wayland often fails)
  export QT_QPA_PLATFORM_PLUGIN_PATH=/usr/lib/ndi-viewer/platforms
  ```
  > Re-login or `source /etc/profile.d/ndi-viewer.sh` to apply without reboot.
