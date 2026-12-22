# screencapture

Captures a window or a monitor of Windows into a picture of a chosen size, frame by frame, so a
program can show it: as a material on a surface (`render`'s `addGpuTexture`) or, later, as an
overlay's picture. Windows only (`os = ["windows"]`), Windows 10 version 1903 or later.

It uses Windows Graphics Capture (`Windows.Graphics.Capture`), which captures one window as well as a
monitor, and works on a window that other windows cover or that lies off the screen. The capturing is
by handle: the package never shows the system's window picker.

```
src/screencapture.cone  the public names (Target, TargetKind, listWindows, listMonitors, findWindow, Capture) and the guide
src/winrt.cone          the Windows and COM calls, private: one alias per method used, vtable slots read from the SDK headers
src/scale.cone          scalePixels: the frame to the chosen size on the CPU (box average when shrinking, bilinear when enlarging)
examples/capture.cone   capture <window title | desktop> <w> <h> <out.bmp> [seconds]: saves a frame, prints the path and ms a frame
tests/scale.cone        the scaling, with no display
tests/desktop.cone      the monitors, a desktop capture's size and content, a refused handle (skips with no monitor)
```

## Use

```cone
import screencapture use *;

match findWindow("Notepad") {
  case let Some(target) {
    match Capture.start(&target, 1600u32, 1000u32) {
      case var Ok(cap) {
        while running {
          if cap.poll() {                       // a new frame was delivered: cap.pixels() holds it
            cap.uploadTo(&uni device, &texture); // a gpu texture made by cap.createTexture(&uni device)
          }
        }
      }
      case let Err(why) { /* the step the system refused, and its HRESULT */ }
    }
  }
  case is None {}
}
```

Public names (all in `screencapture`):

* `Target` (`kind`, `handle`, `title`, `x`, `y`, `width`, `height`) and `TargetKind.Window`, `TargetKind.Monitor`.
* `listWindows() List[Target]`, `listMonitors() List[Target]` (the primary monitor first), `findWindow(part: &str) Option[Target]`.
* `Capture.start(&Target, width, height) Result[Capture, String]`, then `poll() bool`, `waitFrame(timeoutMs) bool`,
  `pixels() &Array[u8]` (BGRA, top row first), `createTexture(&uni Device) Texture` (`BGRA8_UNORM_SRGB`),
  `uploadTo(&uni Device, &Texture)`, `stop()`; fields `width`, `height`, `frames`, `sourceWidth`, `sourceHeight`.
  A `Capture` ends when it goes away.
* `scalePixels(src, srcStride, srcW, srcH, dst, dstW, dstH)`: the scaling, for any 4-byte-pixel picture.

## Design

**The path of a frame: a CPU copy.** The system delivers each frame as a Direct3D 11 texture. The package copies it
into a staging texture (`CopyResource`), maps that (`Map`, read), scales it into the program's `width x height` buffer, and
`uploadTo` writes the buffer into a `gpu` texture (`Queue.writeTexture`). The brief preferred sharing the Direct3D texture
with Vulkan with no trip through the CPU; that needs `VK_KHR_external_memory_win32` enabled when `gpu` makes its device
and a shared-handle texture on the Direct3D side. `gpu` is outside this package, so that is left, and the cost of the CPU
path was measured instead (below). Revisit it if the cost matters: the public names would not change.

**Cost, measured** (1310 x 877 window, changing every 25 ms, release build, other work using 50-70% of the laptop's
CPU): a frame took 6.4 ms to copy, read back and scale to 800 x 500 (a box average), and 12.3 ms to 1600 x 1000 (bilinear).
The first frame is slower (the pool and the staging texture are made by it): 40-160 ms. Scaling is most of the cost
above 1000 x 600 pixels; a GPU scale (a video processor, or sampling the shared texture) would remove it.

**Polling, not events.** Windows Graphics Capture offers a `FrameArrived` event, which needs a COM delegate: a C function
the system calls. Cone cannot define one, so the package makes the frame pool free-threaded and a program calls `poll()`
(or `waitFrame`) each of its own frames. Windows does not deliver a frame while the source is unchanged, so
`pixels()` keeps its last picture.

**The scale is the package's, not the GPU's**, because the picture's size is the program's choice and a frame has the
source's size. A shrink averages (so small text stays legible), an enlarge blends the four nearest pixels.

**No `EnumWindows`.** Also a C callback. Windows are listed by walking `GetTopWindow` / `GetWindow(GW_HWNDNEXT)`
(visible, titled, not minimised, not hidden by the system, no tool windows or owned windows). Monitors are listed with
`EnumDisplayDevicesW` and `EnumDisplaySettingsW`, each found as an `HMONITOR` by its corner.

**Reaching WinRT with no bindings.** `RoInitialize`, `RoGetActivationFactory`, `WindowsCreateString` and
`D3D11CreateDevice` are `extern` calls; every COM method is called by reading its slot in the object's vtable and casting
it to a `&fn @c` alias (`winrt.cone`), as `vulkan` does for Vulkan. The slots and GUIDs were read from the Windows SDK
10.0.22621 headers (`windows.graphics.capture.h`, `windows.graphics.capture.interop.h`, `d3d11.h`).

## Limits

* The system may draw a **yellow border** on the screen around a window being captured (it is not in the frames; Windows 11 lets
  a program that holds the borderless-capture consent turn it off, an asynchronous request not made here).
* The mouse pointer is part of the picture.
* A **minimised** window gives no frames. A window resized gives frames of its new size (the pool is recreated), scaled to
  the chosen size all the same.
* Windows placed **off the screen** are captured, but not left of x = -2048: the system leaves that part of the window
  black. Put such a window at x > -2048.
* The program is **not DPI-aware**: with a display scaled above 100% a `Target`'s size is in the scaled units, a frame
  in real pixels (`sourceWidth`, `sourceHeight`).
* The capture joins the thread's multithreaded apartment; a thread already single-threaded keeps its mode, and the
  free-threaded pool still works.
* Protected content (DRM video) is captured black by the system.
