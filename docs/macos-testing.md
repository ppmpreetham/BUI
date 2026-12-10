# Testing BUI on macOS

Thanks for testing BUI on a Mac. The macOS window host is new. CI checks it, and three people
have tried it by hand on Macs (below): two Apple Silicon, one Intel. Their reports found real bugs
and a build trap, now fixed or documented. More Macs find more, especially older macOS versions and
the section 5 checklist on an Intel Mac, because a person clicking around finds what CI can't.

| Tester | Mac | Commit | Result | What it led to |
| --- | --- | --- | --- | --- |
| [Krish Kalaria](https://github.com/krishkalaria12) | MacBook Air (M5), simulated input | `53263f8` | 16/17 ctest; Cocoa window, Retina, input all work | Issue #3, fixed by pull request #4: tkinter variables, Quit, `geometry()` and fit-to-content sizing |
| [DanNoby](https://github.com/DanNoby) | Apple Silicon, trackpad and mouse, Python 3.12 | `adf5632`, later `main` | 17/17 ctest, the whole section 5 checklist works; on `main` the Objective-C class check passes and the duplicate-class warning is gone | Issue #6: the toolchain trap in section 1, and the duplicate Objective-C classes in section 7 |
| [piaoboo](https://github.com/piaoboo) | MacBook Pro 16,1: Intel Core i9, Radeon Pro 5500M, macOS 26.7.1, Python 3.12 from uv | the 0.4.1 wheel, then `bca7b8d` | Wheel: window, rendering (0.7 ms a frame), Retina 2x, clipboard with CJK text all work. Source build: 25/25 ctest. Section 5 not done by hand yet | Issue #17: notes on the Python kit classes (attributes and methods mixed), and that the section 1 toolchain trap does not appear with a current Xcode |
This guide takes about 30–60 minutes: build from source, run the tests, try a
few apps, and report back.

What runs on macOS:

- **Native windows** through AppKit (`kit/intern/kit_window_cocoa.m`, ported
  from Blender's GHOST Cocoa backend): Retina scaling, trackpad scrolling,
  cursor warping for drag-to-scrub, the clipboard, cursors, full screen.
- **Drawing on the CPU** by default: frames are drawn by the software rasterizer
  and shown with CoreGraphics. **`BUI_GPU=1` draws through Metal**
  (`gpu/intern/gpu_metal.m`, after Blender's Metal backend) into a `CAMetalLayer`,
  matching the CPU's pixels in the parity test. It is new: section 5 has its own checklist. Metal doesn't
  run app effects yet (they draw their fallback).
- The C kit, Python (`blenderui` / `bui`, the tkinter layer, Dear ImGui), Rust
  (`blenderui`, `blenderui-imgui`) and C/C++ (Dear ImGui on BUI).

## 1. Prerequisites

You need macOS 11 (Big Sur) or newer, on Apple Silicon or Intel.

| Tool | How to get it | Check |
| --- | --- | --- |
| Xcode Command Line Tools (clang, git) | `xcode-select --install` | `clang --version` |
| CMake 3.20+ | `brew install cmake` (or cmake.org) | `cmake --version` |
| Python 3.11+ **with tkinter** | python.org installer, or `brew install python@3.12 python-tk@3.12` | `python3.12 -c "import tkinter; print(tkinter.TkVersion)"` |
| Rust (stable) | `curl https://sh.rustup.rs -sSf \| sh` | `cargo --version` |

The `python3` that comes with the Command Line Tools is 3.9, which is too old.
Use the full name of a newer one (`python3.12` below) everywhere.

**If CMake fails at its compiler test with `ld: tapi error: malformed file` or
`error: unknown architecture arm64e.x1-macos`:** the Command Line Tools on your Mac are older
than its macOS SDK (seen with AppleClang 17 against `MacOSX27.0.sdk`), so the linker can't read
the SDK's text stubs. This is a toolchain mismatch, not a BUI bug. Select the full Xcode
toolchain, delete the build directory (CMake caches the failed compiler test) and configure again:

```sh
sudo xcode-select --switch /Applications/Xcode.app/Contents/Developer
rm -rf build
```

Reported and confirmed by [DanNoby](https://github.com/DanNoby) (issue #6): after that the build succeeded and all tests
passed with no source changes. Updating the Command Line Tools in System Settings > Software
Update does the same for most people. The trap depends on the tools being older than the SDK, not on
the macOS version: [piaoboo](https://github.com/piaoboo) (issue #17, an Intel Mac with Xcode 21 and SDK 26.5) configured and
built with no `xcode-select` change. Python from `uv` (`cpython-3.12`) worked with no extra flags.

## 2. Get the code

```sh
git clone https://github.com/ppmpreetham/BUI.git
cd BUI
git rev-parse --short HEAD   # note this for your report
```

## 3. Build the C/C++ project and run the tests

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUI_BUILD_EXAMPLES=ON \
      -DPython3_EXECUTABLE="$(which python3.12)"
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Configuring should print `BUI: building buipy Python bindings for Python 3.12…`.
If it says the Python development files were not found, the
`-DPython3_EXECUTABLE` path is wrong.

All tests should pass. What they cover:

| Test | What it checks |
| --- | --- |
| `bui_window_smoke` | Opens a real Cocoa window with a node editor, renders, runs timers, sends input and quits on its own. A window appears for about a second. Exit 77 (shown as skipped) means no GUI session, for example over plain `ssh`. |
| `bui_theme_test` | Blender's Dark and Light themes |
| `core`, `gpu_parity` | the C core, and the rasterizer: every primitive drawn by the CPU and by Metal (offscreen) must give the same pixels. `BUI_PARITY_PPM=dir` writes both frames and their difference |
| `gpu_effect`, `gpu_choice`, `raster_alpha` | Metal draws no app effects yet (the fallback shows and the log says why), `BUI_GPU_API=metal` picks Metal, transparent frames |
| `bui_gpu_start_test` | the Metal device starts on a worker thread, and a window switches to it with `BK_window_set_gpu` while idle |
| `imgui_backend`, `imgui_c_api` | Dear ImGui on BUI, headless, from C++ and C |
| `buipy*` | the Python bindings: kit, Qt and tkinter syntax, components, nodes, themes, the file browser, ImGui |

Run the window smoke test on its own to see what it printed:

```sh
./build/bui_window_smoke
# frames 7 ticks 5 size 960x640 gpu 0   (size is in pixels: twice the points on Retina)
BUI_GPU=1 BUI_GPU_DEBUG=1 ./build/bui_window_smoke
# bui gpu: Metal on Apple M1
# frames 6 ticks 5 size 960x640 gpu 1
```

`BUI_GPU=1 ctest --test-dir build` runs every window test on Metal.

## 4. Try the apps

Run these from the repository root, in Terminal, one at a time. Close each
window with its close button or Cmd+W. Cmd+Q asks every window to close.

**C: a slider and a button**

```sh
./build/examples/bui_kit_hello
```

Drag the slider and click the button: the terminal prints the values.

**Python: every Blender component**

```sh
python3.12 examples/components_demo.py
```

This is the main test app. It finds the Python extension in `build/` by itself.

**Python: an unchanged tkinter app**

```sh
PYTHONPATH=bindings/python python3.12 -m bui.tksyntax examples/tk_unchanged_app.py
```

Compare with the real Tk: `python3.12 examples/tk_unchanged_app.py`. Also open
the app's file dialog: it is Blender's File Browser in a BUI window. Check that
the Volumes list on the left shows your disks (from `/Volumes`) and that the
Home, Desktop, Documents, Downloads, Movies, Pictures and Music folders are listed.

**Rust**

```sh
cd bindings/rust
cargo test -p blenderui
cargo run --release -p blenderui --example hello
cargo run --release -p blenderui --example showcase
cargo run --release -p blenderui-imgui --example demo
cd ../..
```

The first build compiles the C kit through CMake, so it takes a few minutes.

**Dear ImGui (C++)**

```sh
./build/bindings/imgui/bui_imgui_demo
```

**Light theme.** Run any of the above with `BUI_THEME=light`:

```sh
BUI_THEME=light python3.12 examples/components_demo.py
```

## 5. What to check

Use `components_demo.py` for most of these. On macOS, **Command works as
Blender's Ctrl** (Cmd+C, Cmd+V, Cmd+Z, Cmd+wheel) and **Option is Alt**.

- [ ] **Window opens** in front, with a Dock icon and a menu bar (the app menu
      and a Window menu). Text and icons are sharp, not blurry.
- [ ] **Retina:** widgets are the same size in points as on a 1x screen, with
      crisp edges. `BUI_UI_SCALE=1.5 python3.12 examples/components_demo.py`
      should make the whole UI 1.5 times larger in pixels.
- [ ] **Resize:** drag a window edge. The contents redraw *while* you drag, with
      no stretched or black frames. Try the green button (full screen), then
      leave full screen. Try Window > Zoom and Cmd+M (minimize), then restore it.
- [ ] **Multiple monitors:** drag the window between a Retina and a non-Retina
      display. The UI should re-render sharp at the new scale when it lands.
- [ ] **Trackpad scrolling:** two-finger scroll in lists and scroll views. It
      should feel smooth and not too fast. Horizontal swipes scroll horizontally
      (BUI treats them as Shift+wheel). After a flick, press a key: the leftover
      momentum must not keep scrolling or turn into Cmd+scroll.
- [ ] **Mouse wheel** (if you have a mouse): one step per notch.
- [ ] **Drag to scrub:** press and drag a number field or slider sideways. The
      pointer hides and the value changes smoothly. Keep dragging far past the
      edge of the window: BUI moves the hidden pointer back inside (a warp), so
      the value keeps changing and never gets stuck. Release: the pointer
      reappears where the drag started (on a slider, at the new value). Watch
      for jumps in the value right after each warp.
- [ ] **Typing:** click a number field and type `2*pi`, Return. Type in text
      fields, including Shift, Option characters (Option+e then e should give
      `é` if the layout allows it; report what happens) and emoji from the
      Character Viewer (Ctrl+Cmd+Space). Arrow keys, Home/End (Fn+arrows),
      Backspace and Forward Delete (Fn+Backspace).
- [ ] **Clipboard:** Cmd+C on a value, Cmd+V into another; copy text from BUI
      and paste it into TextEdit, and the other way round.
- [ ] **Tooltips:** hover a button for about half a second; the tooltip appears
      and goes away when the pointer moves.
- [ ] **Menus:** the File and Edit menus in the demo: hover to switch, type to
      search, submenus. Right-click (two-finger click on a trackpad) a value for
      its context menu. Press **Q** for the pie menu.
- [ ] **Cursors:** the pointer turns into an I-beam over text fields and into
      resize arrows over splitters and panel edges.
- [ ] **Color picker:** click a color swatch; drag in the wheel; try the eyedropper.
- [ ] **Focus:** click another app and back; keys go to the BUI window again.
      If an app has two windows (the tkinter app's dialogs), closing one makes
      the other one take the keyboard.
- [ ] **Quit:** Cmd+Q closes the app cleanly (no crash report).

**The Metal renderer.** Run the same apps with `BUI_GPU=1 BUI_GPU_DEBUG=1` (the
terminal should print `bui gpu: Metal on ...`) and compare with `BUI_GPU=0`:

- [ ] **Same picture:** no visible difference between the two, on a Retina and on
      a 1x screen, and after dragging the window from one to the other.
- [ ] **Live resize:** the contents redraw while you drag an edge, never
      stretched, with no black frames.
- [ ] **Transparent windows** (`BK_window_wm(win, "transparent", 1, 0)`, Tk's
      `-transparent`): the desktop shows through where nothing is drawn.
- [ ] **Text:** `BUI_SLUG=1` (glyph outlines) and `BUI_SLUG=0` (glyph atlas)
      both look like the CPU's text.
- [ ] **Images and video** (`python3.12 examples/video_audio_demo.py`).
- [ ] **Minimize and hide** (Cmd+M, Cmd+H, another Space): no beach ball, and the
      window is complete when it comes back.
- [ ] **Device loss:** `BUI_GPU=1 BUI_GPU_LOSE_DEVICE=1` makes the first present
      report a lost device: the window must keep drawing, on the CPU. So must it
      with `BUI_GPU_LOSE_DEVICE=2` (the GPU fails after that present).
- [ ] **Intel Macs with two GPUs:** `BUI_GPU_ADAPTER=high-performance` should
      print the discrete GPU's name.

## 6. Collect logs and screenshots

- **Terminal output:** run the app with its output saved:
  `python3.12 examples/components_demo.py 2>&1 | tee bui-log.txt`.
- **Screenshots:** Cmd+Shift+4, then Space, then click the window. For a
  problem with motion (scrolling, scrubbing, resizing), a screen recording
  helps the most: Cmd+Shift+5.
- **Off-screen renders** to compare with Windows and Linux pixel for pixel:
  `./build/bindings/imgui/bui_imgui_demo --screenshot demo.png` (also with
  `BUI_THEME=light` or `BUI_UI_SCALE=2` in front).
- **Frame timings (Rust apps):** `BUI_PROFILE=1 cargo run --release -p blenderui --example showcase`
  prints averaged per-phase frame times to the terminal. (In the C window host
  `BUI_PROFILE` is only implemented on Windows; `BUI_GPU_DEBUG` reports on the GPU
  renderer, with `BUI_GPU=1`.)
- **Crashes:** macOS writes a report to `~/Library/Logs/DiagnosticReports/`
  (a `.ips` file named after the program, for example `python3.12-…ips` or
  `bui_kit_hello-…ips`). Attach it.
- **Failing tests:** attach the whole output of
  `ctest --test-dir build --output-on-failure`.

## 7. Known limitations

- **The Metal renderer is opt-in** (`BUI_GPU=1`, `BK_window_set_gpu`,
  `buipy.set_gpu`): the CPU stays the default until more Macs have tried it. It
  runs no app effects or render targets yet (`BUI_effect_error` says "effects are
  not supported on Metal yet"): an effect item draws its fallback image, a pass into a
  render target draws nothing.
- **Node.js and React** (`@blender-ui/native`, `@blender-ui/react`) run headless on
  macOS: BUI runs on its own thread under Node, and AppKit only allows windows on
  the main thread. The QuickJS runtime (`bui-runtime`, apps made with `bui build`)
  has the same limitation.
- **Windows only from the main thread**, and only in a GUI session: over `ssh`,
  BUI runs headless (`bui_window_smoke` is skipped).
- **No input method (IME) support yet:** composed input such as Japanese or
  Chinese, and possibly dead-key accents, is not expected to work.
- Fonts are Blender's (Inter, drawn with FreeType like Blender), not the system font.
- **Fixed in 0.4.1: Python printed `objc: Class BUIKitView is implemented in both buipy... and _buiimgui...`**
  (also `BUIKitNSWindow`, `BUIKitWindowDelegate`, `BUIKitAppDelegate`) when both extensions were
  loaded, for example in the Dear ImGui test. Each of the two Python extensions embedded the
  whole kit, including the Cocoa host, so its Objective-C classes existed twice (the tests passed,
  17/17 on [DanNoby](https://github.com/DanNoby)'s Mac, but the Objective-C runtime warned it "may
  cause spurious casting failures and mysterious crashes"). Dear ImGui is now compiled into
  `buipy` (`buipy.imgui_module()` is behind `blenderui.imgui`), so a process holds one kit and
  there is no `_buiimgui` binary. `buipy_imgui` checks, on a Mac, that the four classes come from
  `buipy` and that nothing is registered twice. Confirmed on [DanNoby](https://github.com/DanNoby)'s
  Mac from `main` (issue #6, log of 2026-11-07): all 21 tests in `buipy_imgui` pass, including
  `test_cocoa_classes_come_from_buipy`, and the log has no `objc:` warning. Still expected in that log:
  `gpu_parity: no GPU device, skipped` (there was no Metal renderer then) and
  `[imgui-error] Missing End()` (a test of error reporting).
- Python: when tkinter is importable, BUI starts a hidden Tk first (Tk insists on
  creating the application object). `BUI_MAC_TK=0` skips that; `BUI_HOST=tk`
  draws BUI inside a Tk window instead of a native one, for comparison.

## 8. Report your results

Open an issue at <https://github.com/ppmpreetham/BUI/issues> titled
**"macOS test report: <your Mac>"** (or one issue per bug) with:

```text
Commit:            (git rev-parse --short HEAD)
macOS version:     (Apple menu > About This Mac, e.g. 15.1)
Mac:               (e.g. MacBook Air M2 / iMac 2019 Intel)
Displays:          (built-in Retina; external monitors and their scaling)
Input:             (trackpad / Magic Mouse / wheel mouse)
Keyboard layout:   (e.g. U.S., German)
Tools:             clang --version | cmake --version | python3.12 --version | cargo --version

Build:             OK / failed (attach the error)
ctest:             N/N passed (attach the output if not all passed)

Checklist (section 5): what worked, what didn't
For each problem:  what you did, what you expected, what happened,
                   screenshot or recording, terminal log, crash report
```

Even "everything worked" is a useful report. Thank you!
