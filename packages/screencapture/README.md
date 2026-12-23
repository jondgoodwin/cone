# screencapture

Captures a window or a monitor of Windows into a picture of a chosen size, frame by frame, so a
program can show it: as a material on a surface (`render`'s `addGpuTexture`) or, later, as an
overlay's picture. It captures on Windows 10 version 1903 or later. On macOS it builds but cannot
capture: the lists are empty and a start is refused, so a program that uses it still runs there.

It uses Windows Graphics Capture (`Windows.Graphics.Capture`), which captures one window as well as a
monitor, and works on a window that other windows cover or that lies off the screen. The capturing is
by handle: the package never shows the system's window picker.

```
src/screencapture.cone  the public names (Target, TargetKind, listWindows, listMonitors, findWindow, Capture) and the guide
src/winrt.cone          the Windows and COM calls, private: one alias per method used, vtable slots read from the SDK headers
src/scale.cone          scalePixels: the frame to the chosen size on the CPU (box average when shrinking, bilinear when enlarging)
examples/capture.cone   capture <window title | desktop> <w> <h> <out.bmp> [seconds] [shared]: saves a frame, prints the path and ms a frame
tests/shared.cone       a desktop frame through shared GPU memory against the CPU path's (skips with no monitor or no sharing)
tests/scale.cone        the scaling, with no display
tests/elsewhere.cone    off Windows: nothing listed, a start refused with the reason (skips on Windows)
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
* `Capture.startShared(&uni Device, &Target, width, height) Result[Capture, String]` (the same `Capture`; the CPU path when
  sharing is not possible), `isShared() bool`, `blitTo(&uni Device, &uni CommandEncoder, &Texture) bool` (true when a frame was
  recorded; once per drawn frame, from the device's thread; the texture is `createTexture`'s, now also `COPY_SRC`).
  `gpu` gained `Device.win32Sharing`, `Device.adapterLuid` and `Device.importWin32Texture`.
* `scalePixels(src, srcStride, srcW, srcH, dst, dstW, dstH)`: the scaling, for any 4-byte-pixel picture.

## Design

**Two paths for a frame.** The system delivers each frame as a Direct3D 11 texture.

*Shared GPU memory* (`Capture.startShared(&uni device, &target, w, h)`; the one to use). The package makes two textures on
its Direct3D device with a shared NT handle, and the program's Vulkan device imports them (`Device.importWin32Texture`,
`VK_KHR_external_memory_win32`, a dedicated allocation). Each frame is copied (`CopyResource`) into one of the two by turns,
Direct3D is flushed and waited for with an event query (no keyed mutex), and `blitTo(&uni device, &uni encoder, &texture)`
records the scaling of it into the program's texture, a linearly filtered blit on the GPU: nothing crosses the CPU. The
Direct3D device must be on the Vulkan device's adapter (a hybrid laptop has two): `gpu` gives `Device.adapterLuid` and the
package makes its Direct3D device on that adapter (`CreateDXGIFactory1`, `EnumAdapterByLuid`). `startShared` first makes,
shares and imports a texture of 16 x 16; if anything on the way is refused (no `Device.win32Sharing`, an old driver, no
adapter) it **falls back to the CPU path**, and `isShared()` says which one it is. In shared mode `pixels()` is empty. The
blit is recorded in the program's own command encoder and runs when the program submits it; stop the capture before the
device goes.

*CPU copy* (`Capture.start`). The package copies the frame into a staging texture (`CopyResource`), maps that (`Map`, read),
scales it into the program's `width x height` buffer, and `uploadTo` writes the buffer into a `gpu` texture
(`Queue.writeTexture`). It needs nothing of the device, and `pixels()` holds the picture for a program that wants it on the CPU.

**Cost, measured** (`examples/capture.cone`, release build, RTX 4060 with an Intel GPU, other work using about 30% of the
CPU; the per-frame figure of the shared path runs from the poll to the GPU's finishing the blit, and not the readback of the
picture). An Obsidian window of 1024 x 800 enlarged to 1600 x 1000: the first frame (the pool and the textures are made by
it) took 5.4 ms shared and 35.9 ms by the CPU path; the next frame 2.3 ms shared and 12.6 ms by the CPU path. (An earlier
measure of the CPU path, a 1310 x 877 window changing every 25 ms: 6.4 ms to 800 x 500 and 12.3 ms to 1600 x 1000.) Windows
delivers a frame only when the source changes, so each "next frame" is the one frame (the second) that a still window gave
in 40 seconds: indicative, not an average (a repeat gave 7.6 and 2.5 ms shared, and 42.6 ms for the CPU path's first frame
with no second one). The CPU path's cost grows with the picture's size (most of it is the scaling and
the copy back); the shared path's is a copy and a blit on the GPU.

**The shared path's scale is the GPU's**: one linear blit in linear light, so a shrink to less than half the frame skips
pixels rather than averaging them all, and the averaging that there is happens in linear light, not in gamma space as the CPU
path's does. Small text shrunk a great deal is a little less clean than by the CPU path.

**Polling, not events.** Windows Graphics Capture offers a `FrameArrived` event, which needs a COM delegate: a C function
the system calls. Cone cannot define one, so the package makes the frame pool free-threaded and a program calls `poll()`
(or `waitFrame`) each of its own frames. Windows does not deliver a frame while the source is unchanged, so
`pixels()` keeps its last picture.

**The CPU path's scale is the package's**, because the picture's size is the program's choice and a frame has the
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
