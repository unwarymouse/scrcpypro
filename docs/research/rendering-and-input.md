# Rendering, decoding, input mapping and threading for a Qt 6 scrcpy client

Research for `scrcpy_pro` (Qt 6 Widgets reimplementation of the scrcpy client). Written 2026-10-03.
Target stack (from `docs/research/toolchain.md`): Windows 10, MSVC, **Qt 6.10.3** (`C:\Qt\6.10.3\msvc2022_64`, with qtmultimedia), **FFmpeg n8.1.3** (avcodec-62), scrcpy **server v3.3.4**.
Sibling doc for wire layouts: `docs/research/scrcpy-protocol-3.3.4.md` (this doc does not repeat byte layouts that it already covers; its section G.3-G.5 covers the same mouse/coordinate rules from the protocol side).

## 0. How to read this

Evidence tags: **[SRC]** = read in source (file:line given), **[DOC]** = stated in official documentation (URL given), **[INFERENCE]** = my reasoning from the above, **[UNVERIFIED]** = needs a prototype or device test (collected again in section 7).

Citation shorthand (all line numbers are from files fetched on 2026-10-03):

| Tag | Base URL |
|---|---|
| `SC` | https://github.com/Genymobile/scrcpy/blob/v3.3.4/ (client `app/src/...`, server `server/src/main/java/com/genymobile/scrcpy/...`, abbreviated `J/...`) |
| `SC41` | https://github.com/Genymobile/scrcpy/blob/v4.1/ (upstream latest release, tag date 2026-07-12) |
| `QS` | https://github.com/barry-ran/QtScrcpy/blob/dev/ (GUI: `QtScrcpy/render/qyuvopenglwidget.cpp`, `QtScrcpy/ui/videoform.cpp`) |
| `QSC` | https://github.com/barry-ran/QtScrcpyCore/blob/main/ (core library, a git submodule of QtScrcpy; `src/device/...`) |
| `QTMM` | https://github.com/qt/qtmultimedia/blob/6.8/ (Qt Multimedia source; I also diffed the `dev` branch where noted) |
| `FF` | https://github.com/FFmpeg/FFmpeg/blob/n7.1/ |

### Headline findings (read these first)

1. **Three different "scrcpy" wire protocols are in play.** Upstream `v3.3.4` (the pinned server) sends the video size once in a 12-byte codec meta and never again (`SC app/src/demuxer.c:66-78,190-200`, `SC J/video/SurfaceEncoder.java:80-83`). Upstream `v4.0`/`v4.1` (tags exist; `v4.1` is the latest release) replaced that with an in-stream **session packet** (`SC41 app/src/demuxer.c:72-138,229-255,308-315`) and moved the flag bits (CONFIG=bit62, KEY=bit61, SESSION=bit63; `SC41 app/src/demuxer.c:14-17`, versus CONFIG=bit63, KEY=bit62 in 3.3.4 at `SC app/src/demuxer.c:14-17`). QtScrcpyCore already speaks the 4.x layout (`QSC src/device/demuxer/demuxer.cpp:10-14,233-247`). Everything in this document is for **3.3.4**; the 4.x delta is noted wherever it matters. Do not copy QtScrcpy's demuxer unchanged.
2. **The client never needs a "device size" message.** The authoritative size is `AVFrame::width/height` of the decoded frame; the codec-meta width/height is only the *initial* size (used to prime the decoder context). The stock client re-reads the frame size per frame (`SC app/src/screen.c:644-652,622-642`). Rotation = encoder restart = new CONFIG packet (new SPS) + new keyframe (`SC J/video/SurfaceEncoder.java:76-142`).
3. **The server silently drops any positional event whose attached `screen_size` differs from its current video size** (`SC J/control/PositionMapper.java:34-47`, used at `SC J/control/Controller.java:378-406`). This is why every touch/scroll message carries the frame size, and it is the rule that makes mapping robust across rotation (section 3.2). The server also does the video-to-device pixel scaling itself for the main display (`SC J/video/ScreenCapture.java:146-159`), so the client only maps widget coordinates to **video-frame** coordinates.
4. **`QVideoSink::setVideoFrame()` is documented thread-safe** ([DOC](https://doc.qt.io/qt-6/qvideosink.html): "This function is thread-safe."), **but** `QVideoWidget` is implemented as a *native child window* (`QWidget::createWindowContainer`) in 6.8 and unchanged in `dev` (`QTMM src/multimediawidgets/qvideowidget.cpp:61-73`), which brings the stacking/focus/reparenting limitations listed in section 1.1.
5. **Qt Multimedia needs its backend plugin even if you only use `QVideoSink`**: the sink's constructor calls `QPlatformMediaIntegration::instance()->createVideoSink()` and warns and becomes a no-op if that fails (`QTMM src/multimedia/video/qvideosink.cpp:17-31,145-149`). On this machine Qt 6.10.3 ships its **own** FFmpeg (`bin/avcodec-61.dll`, `avformat-61`, `avutil-59`, `swscale-8`, `swresample-5`, plugins `ffmpegmediaplugin.dll` + deprecated `windowsmediaplugin.dll`; I listed the directory) while the project FFmpeg is n8.1.3 (`avcodec-62.dll`). Different DLL names, so they coexist; but the shipped app carries both unless you avoid Qt Multimedia (see option c).
6. **FFmpeg n7.1's H.264 decoder does not read `AV_CODEC_FLAG_LOW_DELAY` at all** (zero references in the 12 `libavcodec/h264*.c` decoder files I grepped, i.e. everything except `h264_loopfilter.c` and `h264_parser.c`). Decode latency is governed by `has_b_frames` and by threading (section 2.3). scrcpy sets the flag anyway (`SC app/src/demuxer.c:188`); harmless, but do not count on it.

---

## 1. Rendering options

### 1.0 Comparison

| Criterion | (a) Qt Multimedia: `QVideoFrame` -> `QVideoSink` (`QVideoWidget`) | (b) custom `QOpenGLWidget` + YUV420P shader (QtScrcpy) | (c) `QRhiWidget` (Qt 6.7+) |
|---|---|---|---|
| Code you write | ~100 lines (copy planes, call `setVideoFrame`) | ~250 lines (GL init, 3 textures, shader, resize) | ~300 lines + shader + `qt_add_shaders` build step |
| YUV->RGB, colour matrix, aspect fit | Done by Qt (BT.709 assumed for >576 lines, limited range unless set; `QTMM .../qvideotexturehelper.cpp:473-503`; `Qt::KeepAspectRatio` default `qvideowindow_p.h:54`) | You write it (QtScrcpy: BT.709 limited constants `QS QtScrcpy/render/qyuvopenglwidget.cpp:65-81`) | You write it |
| Window system object | **Native child window** via `createWindowContainer` (opaque box on top of the widget tree) | Ordinary widget; rendered into an FBO and composited | Ordinary widget; rendered into a backing texture and composited |
| Overlays on top of video (toolbars, "disconnected" banner) | Not possible (container stacks on top; [DOC createWindowContainer limits](https://doc.qt.io/qt-6/qwidget.html#createWindowContainer)) | Works ([DOC QOpenGLWidget limitations](https://doc.qt.io/qt-6/qopenglwidget.html): widgets on top function as expected) | Works ([DOC](https://doc.qt.io/qt-6/qrhiwidget.html): rendering into a texture "allows properly compositing the content with the rest of the widget-based UI") |
| Graphics API | RHI chosen per OS: D3D11 on Windows, Metal on macOS, OpenGL on Linux, raster fallback (`QTMM .../qvideowindow.cpp:17-35,45-68`) | OpenGL only | RHI: D3D11 default on Windows, Metal on Apple, OpenGL elsewhere; `setApi()` overrides ([DOC](https://doc.qt.io/qt-6/qrhiwidget.html)) |
| Extra runtime deps | Qt6Multimedia + FFmpeg plugin + Qt's own FFmpeg DLLs (item 5 above) | None beyond QtGui/OpenGL | None beyond QtGui + `qsb` shaders; no Qt Multimedia |
| API stability | Public API only | Public (QOpenGLWidget is supported but GL-only) | `QRhi` classes carry "limited compatibility guarantees", changes only in minor releases; needs `Qt::GuiPrivate` ([DOC](https://doc.qt.io/qt-6/qrhiwidget.html)) |
| Detach / reparent the view | Native window recreated; risk | Context recreated, textures must be rebuilt (QtScrcpy does it via `m_needUpdate`, `QS .../qyuvopenglwidget.cpp:117-125,162-166`) | Must implement `releaseResources()`; the QRhi changes when the top-level changes ([DOC](https://doc.qt.io/qt-6/qrhiwidget.html)) |
| Letterbox rect known to you | Computed identically by formula (`QTMM .../qvideowindow.cpp:339-345`) | You decide | You decide |
| Per-frame CPU copies | 1 (AVFrame -> QVideoFrame) + driver staging | 1 (driver upload from AVFrame pointer; zero if uploaded directly) | 1 if you hand Qt a `QByteArray` copy; 0 if you reference the AVFrame |
| Proven for this exact job | Not verified | **Yes** (QtScrcpy ships it) | Not verified |

### 1.1 Option (a): `QVideoFrame` + `QVideoSink` (+ `QVideoWidget`)

**Building the frame.** Create `QVideoFrameFormat(size, Format_YUV420P)`, `QVideoFrame(format)`, `map(WriteOnly)`, copy plane by plane honouring both strides, `unmap()`.

```cpp
// Worker (decode) thread. src is the decoded AVFrame (pix_fmt YUV420P).
QVideoFrame toQVideoFrame(const AVFrame* src)
{
    QVideoFrameFormat fmt(QSize(src->width, src->height), QVideoFrameFormat::Format_YUV420P);
    fmt.setColorSpace(QVideoFrameFormat::ColorSpace_BT709);   // explicit; see colour note below
    fmt.setColorRange(QVideoFrameFormat::ColorRange_Video);
    QVideoFrame vf(fmt);
    if (!vf.map(QVideoFrame::WriteOnly)) return {};
    for (int p = 0; p < 3; ++p) {
        const int w = p ? (src->width  + 1) / 2 : src->width;     // bytes per row of payload
        const int h = p ? (src->height + 1) / 2 : src->height;
        uchar* dst = vf.bits(p);
        const int dstStride = vf.bytesPerLine(p);                 // NOT == width
        const uchar* s = src->data[p];
        for (int y = 0; y < h; ++y)
            memcpy(dst + y * dstStride, s + y * src->linesize[p], w);   // NOT == linesize
    }
    vf.unmap();
    return vf;
}
// then: sink->setVideoFrame(vf);   // any thread
```

Why the strides matter **[SRC]**:
* Qt allocates one buffer; Y stride = `(width + 15) & ~15` (`QTMM src/multimedia/video/qvideotexturehelper_p.h:56-57`), total bytes `stride * ((height*3/2 + 1) & ~1)` for YUV420P (`qvideotexturehelper.cpp:102-107`), constructor at `qvideoframe.cpp:114-128`.
* `QMemoryVideoBuffer::map` reports **one** plane; `QVideoFrame::map` then *derives* planes 1 and 2, computing the UV stride from the leftover byte count and using `height/2` for the chroma height (`qvideoframe.cpp:446-521`, esp. 509-521). That derivation is only right for **even** heights. scrcpy video sizes are always multiples of 8 (`SC J/device/Size.java:62-76`, applied at `SC J/video/ScreenCapture.java:100`), so it is fine; `assert(w % 2 == 0 && h % 2 == 0)` in the client to catch a future change.
* AVFrame `linesize` is padded for SIMD and may exceed width (and can be negative for flipped images; not the case for H.264 decode output, but copy with `linesize[p]` as the signed stride anyway).

**Colour.** MediaCodec output colour metadata is not set by the server (not verified; see section 7). With `ColorSpace_Undefined`, Qt picks BT.709 for frame height > 576, BT.601 below, and treats the range as limited unless `ColorRange_Full` (`qvideotexturehelper.cpp:473-503`). The matrix values (1.1644 / 1.7927 / -0.2132 / -0.5329 / 2.1124 after -0.0625 luma offset) are the same ones QtScrcpy hard-codes (`QS qyuvopenglwidget.cpp:65-81`). Set it explicitly as above; if `AVFrame::color_range == AVCOL_RANGE_JPEG` use `ColorRange_Full`.

**Threading rules for `setVideoFrame` [SRC+DOC].**
* Documented thread-safe ([DOC](https://doc.qt.io/qt-6/qvideosink.html)). Implementation: `QPlatformVideoSink::setVideoFrame` stores the frame under a mutex, then emits `videoFrameChanged(frame)` **outside** the mutex on the *calling* thread (`QTMM src/multimedia/platform/qplatformvideosink.cpp:30-54`).
* `QVideoWindow` (the widget's internal window) connects `videoFrameChanged` to its own `setVideoFrame` slot with the default connection type (`qvideowindow.cpp:70`) and lives in the GUI thread, so a call from a worker thread becomes a **queued** call carrying a `QVideoFrame` copy (implicitly shared; `QVideoFrame` is registered as a metatype at `qvideosink.cpp:82-87`).
* **Consequence (important): there is no built-in backpressure.** If the worker calls `setVideoFrame` faster than the GUI thread drains events, queued calls pile up, each pinning a ~4 MB frame (1080x2400 YUV420P = w*h*1.5). You must throttle on your side (section 4.3). Frame coalescing *after* the queue is free: `QVideoWindow::setVideoFrame` just replaces the current frame and calls `requestUpdate()` (`qvideowindow.cpp:521-528`), so renders happen at most once per vsync and always show the latest frame.
* `QVideoFrame::map()` takes a per-frame mutex (`qvideoframe.cpp:451`); creating and filling a frame on the worker thread before publishing it is safe because nobody else holds it yet.

**GPU upload via RHI [SRC].** On the GUI thread, `QVideoWindow::render()` calls `updateTextures` -> `QVideoTextureHelper::createTextures`. A system-memory frame goes through `createTexturesFromMemory`: it maps the frame read-only, creates **three `R8` textures** for YUV420P (Y full size, U and V at half size; `qvideotexturehelper.cpp:102-107`), and uploads each with `setDataStride(frame.bytesPerLine(plane))` pointing straight at the mapped memory (`QByteArray::fromRawData`, `qvideotexturehelper.cpp:716-749`). The frame is kept mapped until the upload completes (`:841-854`). Textures are reused across frames when the size is unchanged (`:836-840`). So the total CPU copies are exactly the one you do plus the driver's staging copy. NV12 is also supported (`R8` + `RG8`, `:132-135`) if you ever feed hardware-decoded frames (section 2.5).

**Which Qt Multimedia backend, and does YUV420P depend on it?**
* Default backend in Qt 6.8 and 6.12 docs: **FFmpeg on every platform except WebAssembly and embedded Linux/Boot2Qt** (GStreamer there). Native backends still exist: AVFoundation (macOS/iOS), Windows Media Foundation (**deprecated since Qt 6.10**), MediaCodec on Android (deprecated since 6.8); GStreamer "is only available on Linux, and is only recommended for embedded applications" ([DOC 6.8](https://doc.qt.io/qt-6.8/qtmultimedia-index.html), [DOC latest](https://doc.qt.io/qt-6/qtmultimedia-index.html), section "Target platform and backend notes"). So: Windows = FFmpeg backend, desktop Linux = FFmpeg backend.
* The YUV420P path above is in the core Multimedia library (texture helper + `QVideoWindow`), not in a backend plugin, so **YUV420P support does not vary by backend**; what varies is whether a plugin loads at all (item 5 in the headline list). The doc requires that an application which supplies its *own* FFmpeg build for Qt's plugin keeps the **same FFmpeg major version as Qt's** ([DOC](https://doc.qt.io/qt-6.8/qtmultimedia-index.html); 6.8 bundles FFmpeg 7.1 = libavcodec 61, `FF libavcodec/version_major.h:28`). That rule is about replacing Qt's DLLs; side-by-side with a different major (62 vs 61 here) is fine because DLL names differ **[INFERENCE]**.
* If no RHI-capable surface exists (no OpenGL, `Qt::AA_ForceRasterWidgets`, headless VMs) `QVideoWindow` falls back to a raster path that calls `QVideoFrame::paint()` -> CPU colour conversion (`qvideowindow.cpp:17-35,115-116,319-337`; `qvideoframe.cpp:893-`). It works but is slow.
* **Last-resort fallback that needs no backend or GPU**: `sws_scale` YUV420P -> BGRA into a `QImage`, painted with `QPainter` in an ordinary `QWidget`. Costs CPU (a few ms at 1080p) but works everywhere; also useful for screenshots.

**Known gotchas for (a)** (each should be turned into a prototype test; see 1.5):
1. **Native child window.** `QVideoWidget` = `QVideoWindow` + `QWidget::createWindowContainer(videoWindow, this, Qt::WindowTransparentForInput)` (`qvideowidget.cpp:61-73`; same in `dev`: https://github.com/qt/qtmultimedia/blob/dev/src/multimediawidgets/qvideowidget.cpp, which only adds an `eglfs` special case). The container docs list the limits ([DOC](https://doc.qt.io/qt-6/qwidget.html#createWindowContainer)): the window "will stack on top of the widget hierarchy as an opaque box"; it "does not interoperate with `QGraphicsProxyWidget`, `QWidget::render()`"; focus delegation via `QWindow::requestActivate()` is "platform dependent"; many containers "can greatly hurt the overall performance". Overlay-over-video problems are a long-standing Qt report (QTBUG-12607, found via search; https://bugreports.qt-project.org/browse/QTBUG-12607) and native-child resize cost is QTBUG-34138 (https://bugreports.qt-project.org/browse/QTBUG-34138).
2. **Tab hidden/shown going black.** I found no bug report that matches, and the source suggests it should recover: `QVideoWindow` renders only while exposed (`qvideowindow.cpp:314`), tears the swapchain down on `SurfaceAboutToBeDestroyed` (`:492-497`), still **stores** frames while hidden (`:521-526`), and renders `currentFrame()` on the next `Expose` (`:499-503`). **[UNVERIFIED]**: test on D3D11 with rapid tab switching and detach. Cheap mitigation regardless: in `showEvent`/`QTabWidget::currentChanged`, call `sink->setVideoFrame(lastFrame)` again. (scrcpy's server also re-sends the last frame after ~100 ms of idle, per `scrcpy-protocol-3.3.4.md` section D, so a black flash would self-heal.)
3. **Mouse/keyboard delivery.** Both the inner window and the container are created with `WindowTransparentForInput`, so pointer input should fall through to the `QVideoWidget` (events propagate up from the container widget because the default handlers ignore them) **[INFERENCE, UNVERIFIED]**. Hover (`mouseMoveEvent` without buttons) additionally needs `setMouseTracking(true)` on the widget that receives it. Verify before committing to (a).
4. **HiDPI.** Fine: Qt draws the video through a normalised quad scaled by `videoRect/rect` (`qvideowindow.cpp:387-389`) and resizes the swapchain to the surface pixel size (`:347-348`). For input, use logical coordinates only (section 3.2).
5. **Aspect ratio mode.** `QVideoWidget::setAspectRatioMode()`; default `Qt::KeepAspectRatio`, black bars (clear colour black, `qvideowindow.cpp:423`). Displayed rect = `frameSize.scaled(widgetSize, mode)` centred (`:339-345`). Use the same maths in the input mapper.
6. **Rotation metadata.** `QVideoFrame`/format carry rotation/mirroring, applied in the shader (`qvideowindow.cpp:339-340,387-405`). Not needed for scrcpy because the server re-encodes at the new orientation.
7. **`QGraphicsVideoItem` is not an alternative.** It paints with `QVideoFrame::paint()` (QPainter, CPU conversion; `QTMM src/multimediawidgets/qgraphicsvideoitem.cpp:213-220`).

### 1.2 Option (b): custom `QOpenGLWidget` with a YUV420P fragment shader (what QtScrcpy does)

Shape of QtScrcpy's `QYUVOpenGLWidget` **[SRC]** (`QS QtScrcpy/render/qyuvopenglwidget.cpp`):
* `initializeGL`: VBO with a 4-vertex triangle strip + texture coordinates (`:10-40,142-156`), link a trivial vertex shader and a fragment shader sampling `textureY/U/V` (`:43-85,190-219`).
* Three textures, `GL_LUMINANCE`, `GL_LINEAR`, `CLAMP_TO_EDGE`; Y at frame size, U/V at `frameSize/2` (`:221-253`). Recreated in `paintGL` when `setFrameSize` changed the size (`:117-125,158-166`).
* Per frame: `makeCurrent(); glBindTexture; glPixelStorei(GL_UNPACK_ROW_LENGTH, linesize); glTexSubImage2D(...); doneCurrent();` once per plane, then `update()` (`:132-140,265-277`). `GL_UNPACK_ROW_LENGTH = linesize` works because a luminance texel is one byte, so stride in texels equals stride in bytes.
* Feeding: the decoder emits a queued signal when the frame buffer is not already pending (`QSC src/device/decoder/decoder.cpp:13,138-169` and `videobuffer.cpp:73-93`, the same swap-and-skip pattern as scrcpy), the GUI thread then calls `updateTextures`. All GL calls happen on the GUI thread, which is the only thread that may touch the widget's context (the QOpenGLWidget docs' threading section describes sharing contexts if you want worker uploads: https://doc.qt.io/qt-6/qopenglwidget.html).
* QtScrcpy dodges letterboxing entirely: its `KeepRatioWidget` forces the video widget to the frame aspect, and input conversion is `pos * frameSize / showSize` (`QS QtScrcpy/uibase/keepratiowidget.cpp`; `QSC src/device/controller/inputconvert/inputconvertnormal.cpp:43-45`). In a `QTabWidget` page you will usually have letterboxing, so you need the mapper in 3.2.

Modernisation notes **[INFERENCE]** if you write your own: use `GL_RED`/`R8` instead of `GL_LUMINANCE` (not available in core profiles), `GL_UNPACK_ALIGNMENT = 1`, `(w+1)/2` for chroma sizes (QtScrcpy's `frameSize / 2` truncates odd sizes), and set the viewport to the letterbox rect rather than resizing the widget.

Why choose (b) over (a): no Qt Multimedia plugin or second FFmpeg set to ship; no native child window (overlays, tab hide/show, reparenting behave like any widget); you own colour handling, crop, letterbox rect and statistics; it is battle-tested by QtScrcpy. Costs: you own GL driver quirks, it is GL-only (Qt on Windows needs desktop GL; `opengl32sw.dll` software fallback ships in Qt's `bin`), and Qt's own direction is RHI.

### 1.3 Option (c): `QRhiWidget` (Qt 6.7+)

Facts **[DOC]** (https://doc.qt.io/qt-6/qrhiwidget.html, since Qt 6.7): portable replacement for `QOpenGLWidget` across D3D11/D3D12/Vulkan/Metal/OpenGL; subclass and override `initialize()` / `render()`; always renders into a backing texture that the widget system composites; default API D3D11 on Windows, Metal on Apple, OpenGL elsewhere (`setApi()` overrides); "a single widget window can only use one QRhi backend" (a `QOpenGLWidget`/`QQuickWidget` sibling in the same top-level that wants a different API breaks one of them); override `releaseResources()` because reparenting to another top-level changes the QRhi; shaders must be pre-processed `.qsb` (use `qt_add_shaders`), and you must link `Qt::GuiPrivate` and include `<rhi/qrhi.h>`.

Upload API **[DOC]** (https://doc.qt.io/qt-6/qrhitexturesubresourceuploaddescription.html): `setData(QByteArray)` + `setDataStride(quint32)`; "there is no row start alignment requirement"; the stride must be a multiple of the pixel size (1 for `R8`, so `linesize` is fine).

Sketch (not compiled):

```cpp
class YuvRhiWidget : public QRhiWidget {
    void initialize(QRhiCommandBuffer* cb) override {
        if (m_rhi != rhi()) { m_pipeline.reset(); m_tex[0].reset(); /*...*/ m_rhi = rhi(); }
        // create 3 QRhiTexture (R8), 1 sampler, uniform buffer (colour matrix + quad scale),
        // QRhiShaderResourceBindings, QRhiGraphicsPipeline (triangle strip, no blending),
        // stages from :/shaders/yuv.vert.qsb and :/shaders/yuv.frag.qsb
    }
    void render(QRhiCommandBuffer* cb) override {
        auto* u = m_rhi->nextResourceUpdateBatch();
        if (auto f = m_mailbox.takeLatest()) {                    // QByteArray planes + strides + size
            ensureTextures(f->size);                              // recreate on size change
            for (int p = 0; p < 3; ++p) {
                QRhiTextureSubresourceUploadDescription sd;
                sd.setData(f->plane[p]);                          // copy or fromRawData (see below)
                sd.setDataStride(f->stride[p]);
                u->uploadTexture(m_tex[p].get(), QRhiTextureUploadDescription({{0, 0, sd}}));
            }
            m_frameSize = f->size;
        }
        const QSize out = renderTarget()->pixelSize();
        const QRect vr = letterbox(m_frameSize, out);             // integer rect in colour-buffer pixels
        cb->beginPass(renderTarget(), Qt::black, {1.0f, 0}, u);
        cb->setGraphicsPipeline(m_pipeline.get());
        cb->setViewport({float(vr.x()), float(vr.y()), float(vr.width()), float(vr.height())});
        cb->setShaderResources();
        /* setVertexInput + draw(4) */
        cb->endPass();
        // no update() here: call update() from the GUI-thread "new frame" slot instead
    }
};
```

Fragment shader (Vulkan GLSL, run through `qsb`), same constants as QtScrcpy/Qt:

```glsl
#version 440
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 fragColor;
layout(binding = 1) uniform sampler2D texY;
layout(binding = 2) uniform sampler2D texU;
layout(binding = 3) uniform sampler2D texV;
void main() {
    float y = texture(texY, uv).r - 0.0625;
    float u = texture(texU, uv).r - 0.5;
    float v = texture(texV, uv).r - 0.5;
    fragColor = vec4(1.1644*y + 1.7927*v,
                     1.1644*y - 0.2132*u - 0.5329*v,
                     1.1644*y + 2.1124*u, 1.0);
}
```

If you reference AVFrame planes with `QByteArray::fromRawData` instead of copying, keep the `AVFrame` alive until the batch is submitted (Qt does exactly this and holds the mapped frame, `QTMM qvideotexturehelper.cpp:741,849-854`). With ~4 MB/frame a plain copy is simpler and costs ~1 ms.

### 1.4 Recommendation for v1

**Use (a) `QVideoSink` + `QVideoWidget` for v1, behind a small `IVideoSurface` interface; switch to (c) `QRhiWidget` if any acceptance test in 1.5 fails. Keep (b) only as the "need proven code" or "Qt < 6.7" fallback.**

Reasons:
* Least code to a correct picture: Qt does colour conversion, aspect fit, HiDPI, rotation metadata and picks D3D11/Metal/GL for you; thread-safe entry point.
* Your toolchain already installs qtmultimedia (`toolchain.md`), so no new dependency for v1.
* The interface (`setFrameSize`, `present(frame)`, `displayedVideoRect()`, `lastFramePixelSize()`) is tiny, and the session owns decode + mailbox + geometry (section 4), so replacing the view later does not touch decoding or input.
* It isolates all risk in one place: native-window behaviour. If tab switching, detaching, input delivery or cursor handling misbehave, the swap to (c) is a view-class change, and (c) removes the Qt Multimedia + second FFmpeg deployment cost too.

Counter-argument to weigh: (c) has the better architectural fit for "video inside a tabbed widget app" (no native window at all) and drops the Qt Multimedia dependency, at the price of ~200 more lines, shader build plumbing and private-API upgrade care. If you would rather spend two days up front than risk a mid-project swap, start with (c).

**Fallback if the Qt Multimedia path is unavailable on some machine** (plugin fails to load, no RHI): (c) first (it needs only QtGui), then the `sws_scale` + `QPainter` widget.

### 1.5 Acceptance tests for the (a) spike (one afternoon)

1. Present frames from a worker thread; verify no GUI stall and that dropping to "latest only" (section 4.3) bounds memory.
2. Two sessions in two tabs; switch tabs rapidly 100 times: no black frame, no crash, no leaked native windows.
3. Detach a tab to a top-level window and re-dock it (and fullscreen it): video continues, input still arrives.
4. Mouse press/move/release, wheel and key events arrive at the widget **with** `mouseTracking`; hover works; right-click and middle-click are delivered to your handler.
5. Cursor: `setCursor(Qt::BlankCursor)` / custom cursor takes effect over the video area.
6. 150% DPI and a monitor move: picture sharp, input lands on the right pixel.
7. Rotate the device during streaming: no crash, widget aspect and mapping update on the first new-size frame.

---

## 2. Decoding

### 2.1 What the stream looks like (3.3.4)

* After the codec id, the video socket carries **12 bytes of codec meta once**: `codec_id u32`, initial `width u32`, `height u32` (`SC app/src/demuxer.c:54-78,190-200`; server `SC J/device/Streamer.java:47-56`). Codec ids are ASCII tags `"h264"`, `"h265"`, `"av1"` (`demuxer.c:19-52`); `0` = stream disabled, `1` = configuration error (`demuxer.c:152-164`).
* Then packets, each with a 12-byte header: `u64` PTS with **bit63 = CONFIG, bit62 = KEY_FRAME** (PTS in the low 62 bits), `u32` length (`demuxer.c:12-17,80-135`; `Streamer.java:92-109`).
* A CONFIG packet is the Annex-B parameter set (SPS+PPS for H.264; VPS+SPS+PPS for H.265) from `BUFFER_FLAG_CODEC_CONFIG`; the client sets `pts = AV_NOPTS_VALUE` for it (`demuxer.c:123-127`).
* **On rotation/resize** the server resets capture, reconfigures the encoder with the new size and **does not rewrite the codec meta** (`headerWritten` guard, `SC J/video/SurfaceEncoder.java:76-92,142`); the new SPS arrives as a fresh CONFIG packet followed by a keyframe. Sizes are multiples of 8 (`Size.java:62-76`).
* v4.x delta **[SRC]**: the first 12 bytes after the codec id are a *session packet* (MSB set; width at byte 4, height at byte 8, `client_resized` flag in byte 3 bit 0) instead of a plain width/height; later session packets announce size changes ahead of the new SPS (`SC41 app/src/demuxer.c:72-138,229-255,308-315`). Even in 4.1 the decoder and screen still derive the true frame size from the decoded `AVFrame` (`SC41 app/src/decoder.c:75-98`, `screen.c:923-941`).

### 2.2 Config handling: merge, do not parse

scrcpy's own approach is a **packet merger** (`SC app/src/packet_merger.c:19-52`, applied for H.264/H.265 only, `demuxer.c:226-258`): a CONFIG packet is copied aside; the **next** non-config packet gets the stored config bytes prepended (via `av_grow_packet` + `memmove`), then the combined packet goes to the decoder. A newer config replaces an unconsumed one (`packet_merger.c:23-33`). The decoder ignores packets whose `pts == AV_NOPTS_VALUE` (`SC app/src/decoder.c:36-42`), so config packets are never sent to libavcodec on their own (they are still pushed to *other* sinks such as the recorder at `demuxer.c:260`; your decoder path can simply not forward them).

Why this is the right choice here:
* MediaCodec output buffers are already complete access units, so an `AVCodecParserContext` has nothing to split. QtScrcpyCore creates a parser with `PARSER_FLAG_COMPLETE_FRAMES` but still does its own pending-config concatenation and only uses the parser to learn `key_frame` (`QSC src/device/demuxer/demuxer.cpp:142-150,277-364`), which is redundant because the server already flags key frames.
* The in-band SPS prepended to each post-rotation IDR makes libavcodec re-initialise for the new size **without reopening the codec context**; a plain `extradata` approach (SPS/PPS set once in `AVCodecContext::extradata`) would need a close/open on every size change.

```cpp
// Demux thread. 'cfg' is the last unconsumed CONFIG payload.
struct PacketMerger {
    std::vector<uint8_t> cfg;
    // returns true if 'pkt' should be forwarded to the decoder
    bool merge(AVPacket* pkt) {
        const bool isConfig = (pkt->pts == AV_NOPTS_VALUE);
        if (isConfig) { cfg.assign(pkt->data, pkt->data + pkt->size); return false; }
        if (!cfg.empty()) {
            const int media = pkt->size;
            if (av_grow_packet(pkt, int(cfg.size())) < 0) throw std::bad_alloc{};
            memmove(pkt->data + cfg.size(), pkt->data, media);
            memcpy(pkt->data, cfg.data(), cfg.size());
            cfg.clear();
        }
        return true;
    }
};
// Packet construction mirrors demuxer.c:112-133:
//   av_new_packet(pkt, len); recv_all(pkt->data, len);
//   pkt->pts = (flags & CONFIG) ? AV_NOPTS_VALUE : (flags & PTS_MASK);
//   if (flags & KEY) pkt->flags |= AV_PKT_FLAG_KEY;  pkt->dts = pkt->pts;
```

### 2.3 Decoder open options and the send/receive loop

```cpp
const AVCodec* codec = avcodec_find_decoder(codecId == H264 ? AV_CODEC_ID_H264 : AV_CODEC_ID_HEVC);
AVCodecContext* ctx = avcodec_alloc_context3(codec);
ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;      // scrcpy does this (demuxer.c:188)
ctx->width = metaW; ctx->height = metaH;    // initial size only (demuxer.c:198-199)
ctx->pix_fmt = AV_PIX_FMT_YUV420P;          // scrcpy sets it (demuxer.c:200); decoder overrides from the SPS
// ctx->thread_count stays 1 (default): options_table.h:218. Do not set frame threading.
if (avcodec_open2(ctx, codec, nullptr) < 0) { /* fail the session */ }
```

Latency facts **[SRC]**:
* `thread_count` defaults to **1** and `thread_type` to `SLICE|FRAME` (`FF libavcodec/options_table.h:218,363`), so by default there is no threading delay. If you raise `thread_count` for 4K/high-fps, note `FF_THREAD_FRAME` "will increase decoding delay by one frame per thread, so clients which cannot provide future frames should not use it" (`FF libavcodec/avcodec.h:1593-1603`; delay set at `FF libavcodec/pthread_frame.c:960`). Use `ctx->thread_type = FF_THREAD_SLICE` if you must use threads.
* `AV_CODEC_FLAG_LOW_DELAY` ("Force low delay", `avcodec.h:331-334`) is **not consulted by the H.264 decoder** in n7.1 (no match in `h264dec.c`, `h264_slice.c`, `h264_ps.c`, `h264_refs.c`, `h264_picture.c`, `h264_sei.c`, `h264_parse.c`, `h264_mb.c`, `h264_mb_template.c`, `h264_cabac.c`, `h264_cavlc.c`, `h264_direct.c`; `h264_loopfilter.c` and `h264_parser.c` not checked). Output delay there comes from `has_b_frames`: it starts at 0, is raised from the SPS only if `bitstream_restriction_flag` is set (`h264_slice.c:1293-1296`) or when out-of-order POCs are observed (`:1317-1320`), and frames are held back by that many pictures (`:1348-1353`). An I/P-only MediaCodec stream therefore decodes with no reorder delay **[INFERENCE]**. I did not check the HEVC decoder.
* `AV_CODEC_FLAG2_FAST` ("allow non spec compliant speedup tricks", `avcodec.h:354-357`) is exposed as an AVOption for video **encoders** only (`options_table.h:81`, flags `V|E`), but the H.264 decoder reads the bit directly: with more than one slice context it skips deblocking across slices (`h264_slice.c:1955-1960`). Setting `ctx->flags2 |= AV_CODEC_FLAG2_FAST` is therefore harmless but nearly irrelevant for a single-threaded decoder. Not worth setting for v1.
* `AV_CODEC_FLAG_OUTPUT_CORRUPT` / `AV_CODEC_FLAG2_SHOW_ALL` make the decoder emit frames before it is "recovered" (`h264dec.c:942-945`). Not needed: every scrcpy stream starts with config + IDR, so frames are recovered immediately.

Send/receive loop, same shape as `SC app/src/decoder.c:36-74`:

```cpp
bool Decoder::push(const AVPacket* pkt) {
    int r = avcodec_send_packet(ctx, pkt);
    if (r < 0 && r != AVERROR(EAGAIN)) return onDecodeError(r);   // scrcpy aborts the session here
    for (;;) {
        r = avcodec_receive_frame(ctx, frame);
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
        if (r < 0) return onDecodeError(r);
        publish(frame);                    // copy to QVideoFrame / mailbox; reads frame->width/height
        av_frame_unref(frame);
    }
    return true;
}
```

Notes:
* `frame->width/height` can change at any frame after a rotation; **always** read them from the frame (screen.c does at `SC app/src/screen.c:650-652`).
* scrcpy treats any decode error as fatal (`decoder.c:44-49` returns false, the demuxer loop breaks, `demuxer.c:260-266`). For a long-lived tabbed GUI prefer: log, `avcodec_flush_buffers(ctx)` (QtScrcpyCore does that on session change, `QSC src/device/decoder/decoder.cpp:60-66`), drop packets until the next key frame, and send the `RESET_VIDEO` control message to request one (type 17, `SC app/src/control_msg.h:27-46`; the server restarts the encoder and emits config + keyframe, see `scrcpy-protocol-3.3.4.md` E.18). **[DESIGN]**, not stock behaviour.
* Packets cannot be dropped individually before decode (P-frames reference earlier ones); scrcpy never drops packets, it only skips *presentation* (section 4.3).
* Presentation timing: scrcpy renders each frame as soon as it is decoded; `video_buffer` (delay buffer) defaults to 0 (`SC app/src/options.c:65`).
* `AV_CODEC_ID_HEVC` works the same way with VPS/SPS/PPS in the config packet (`demuxer.c:228-229`).
* Ship an LGPL FFmpeg build: the project's n8.1.3 build has the native `h264` decoder and d3d11va/dxva2 enabled (`toolchain.md` section 2).

### 2.4 Qt-side pixel format

`avcodec_receive_frame` yields `AV_PIX_FMT_YUV420P` (or `YUVJ420P`/other if the SPS says so). Check `frame->format` and fall back to `sws_scale` to YUV420P if it is anything else; scrcpy asserts `pix_fmt == YUV420P` at open (`SC app/src/screen.c:254-257`).

### 2.5 Optional hardware decoding (v2)

How, following FFmpeg's `hw_decode.c` example (https://github.com/FFmpeg/FFmpeg/blob/n7.1/doc/examples/hw_decode.c):

```cpp
// 1. Pick a device type: AV_HWDEVICE_TYPE_D3D11VA (Windows), AV_HWDEVICE_TYPE_VAAPI (Linux)
//    (FF libavutil/hwcontext.h:30-35).
// 2. Find the hw pixel format the decoder exposes for that device type:
for (int i = 0;; ++i) {
    const AVCodecHWConfig* c = avcodec_get_hw_config(codec, i);            // hw_decode.c:200-212
    if (!c) { /* no HW support: stay on software */ break; }
    if ((c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && c->device_type == type)
        { hwPixFmt = c->pix_fmt; break; }
}
// 3. Before avcodec_open2:
av_hwdevice_ctx_create(&hwDevCtx, type, nullptr, nullptr, 0);              // hw_decode.c:53
ctx->hw_device_ctx = av_buffer_ref(hwDevCtx);                              // hw_decode.c:58
ctx->get_format = [](AVCodecContext*, const AVPixelFormat* f) {            // hw_decode.c:63-75
    for (; *f != AV_PIX_FMT_NONE; ++f) if (*f == hwPixFmt) return *f;
    return AV_PIX_FMT_NONE;                                                // => software fallback / error
};
// 4. After avcodec_receive_frame: if (frame->format == hwPixFmt) {
//        sw->format = AV_PIX_FMT_NONE;                // let FFmpeg choose; or query av_hwframe_transfer_get_formats
//        av_hwframe_transfer_data(sw, frame, 0);      // GPU -> system memory (hw_decode.c:108-114; hwcontext.h:401)
//    }
```

* The transferred frame is normally NV12 for 8-bit content; `dst->format == AV_PIX_FMT_NONE` makes FFmpeg pick "the first acceptable format" (`FF libavutil/hwcontext.h:383-387`). Feed it to Qt as `QVideoFrameFormat::Format_NV12` (planes `R8` + `RG8`, `QTMM qvideotexturehelper.cpp:132-135`), which the same upload path supports.
* **Cost:** a synchronous GPU->CPU readback per frame, then a CPU->GPU upload by Qt: you save decode CPU, not memory traffic. At phone resolutions software H.264 decode on one core is cheap, so the real wins are 4K/120 fps streams, many simultaneous tabs and laptop battery. Zero-copy (keep the decoded surface on the GPU and hand Qt a texture) is not available through the public Qt API; it needs the private `QHwVideoBuffer` (`QTMM qvideotexturehelper.cpp:871-880`) or option (c) with native texture import **[INFERENCE]**.
* Operational notes: always keep the software decoder as fallback when `avcodec_open2`/`get_format` fails; after a rotation `get_format` is called again; expose a per-session setting and a global kill switch; device pools are per `AVHWDeviceContext`, share one per GPU, not per tab.

---

## 3. Input mapping

### 3.1 Learning the device size

| Source | When | Use |
|---|---|---|
| Codec meta `width`,`height` (12-byte header) | Before the first packet; **only the initial size** (3.3.4) | Pre-size the tab, set `AVCodecContext::width/height`, show a correctly-shaped placeholder. `SC app/src/demuxer.c:66-78,190-200`. |
| Decoded `AVFrame::width/height` | Every frame | **Authoritative.** Compare with the last presented size; on change update geometry (stock: `prepare_for_frame`, `SC app/src/screen.c:622-642`, called from `screen.c:644-652`). |
| 4.x session packet | In stream, ahead of the new SPS | Early notice + `client_resized` flag; do not rely on it for 3.3.4. `SC41 app/src/demuxer.c:126-138`. |

The video size is what the server encodes (multiple of 8, optionally limited by `max_size`); it may differ slightly in aspect from the physical screen. That is fine: the client sends coordinates in **video-frame pixels** together with the video size, and the server converts to device pixels (`SC J/video/ScreenCapture.java:146-159`, `PositionMapper.create` at `J/control/PositionMapper.java:18-28`).

### 3.2 Widget position -> frame coordinates

Rules (all from stock behaviour, adapted to Qt):

1. Keep one atomic "**presented frame size**" `F` (pixels), updated on the **GUI thread at the moment a frame is presented** (stock: `screen->frame_size`, updated in `prepare_for_frame`, `SC app/src/screen.c:622-642`).
2. Every positional message carries `screen_size = F` and a point in `[0,F)` computed from the same `F` (`SC app/src/input_manager.c:615-630`; written at `control_msg.c:67-73`). The server compares `F` with its current video size and drops mismatches (`J/control/PositionMapper.java:34-47`). So after a rotation, events built from stale `F` die harmlessly instead of hitting wrong coordinates.
3. Use **logical** (device-independent) coordinates on both sides: `QMouseEvent::position()` is relative to the receiving widget and Qt GUI coordinates are device-independent ([DOC position()](https://doc.qt.io/qt-6/qsinglepointevent.html), [DOC HiDPI](https://doc.qt.io/qt-6/highdpi.html)), so `widget->size()` (also logical) gives the correct ratio with **no** `devicePixelRatio` handling. (SDL needs explicit HiDPI rescaling: `SC app/src/screen.c:937-947`.)
4. Use the same letterbox formula the renderer uses (`QTMM qvideowindow.cpp:339-345`).

```cpp
struct FrameMapper {
    QSize frame;       // F, set on the GUI thread when a frame of this size is presented
    // returns std::nullopt if outside the video rectangle and !clampToEdge
    std::optional<QPoint> toFrame(QPointF p, QSizeF widget, bool clampToEdge) const {
        if (frame.isEmpty() || widget.isEmpty()) return std::nullopt;
        const double s  = std::min(widget.width() / frame.width(), widget.height() / frame.height());
        const double vw = frame.width() * s, vh = frame.height() * s;
        const double ox = (widget.width() - vw) / 2, oy = (widget.height() - vh) / 2;
        double x = (p.x() - ox) / s, y = (p.y() - oy) / s;          // frame pixels (float)
        const bool inside = x >= 0 && y >= 0 && x < frame.width() && y < frame.height();
        if (!inside && !clampToEdge) return std::nullopt;
        x = std::clamp(x, 0.0, frame.width()  - 1.0);
        y = std::clamp(y, 0.0, frame.height() - 1.0);
        return QPoint(int(x), int(y));
    }
};
```

Policy: **press** outside the video rectangle (black bars) is ignored; **move/release with a button held** is clamped to the edge, so a drag that leaves the picture still ends cleanly. scrcpy itself does no clamping (`SC app/src/screen.c:887-888` can yield negatives) and uses black-border double-click to resize the window (`input_manager.c:785-802`); whether the server clamps is unverified (section 7).

Rotation mid-session, step by step **[SRC+INFERENCE]**: device rotates -> encoder restarts -> new CONFIG+IDR -> decoder outputs a frame with new `width/height` -> GUI thread presents it and sets `F` (and the widget geometry/letterbox) -> subsequent events use the new `F`. Between the device rotating and that first new-size frame, events carry the old `F` and are dropped by the server. A touch that is *in flight* during the rotation (DOWN sent, UP built with new `F`) can leave the server's pointer state pressed; scrcpy has no handling for this. **[UNVERIFIED]**; v1 mitigation: on `F` change, if a button is held, send an UP with the old `F`/old position first (it will be dropped if the server already rotated), then ignore the gesture until release.

QtScrcpy for comparison: `pos * frameSize / showSize` with no letterbox and `QRect(pos, frameSize)` as position+size (`QSC src/device/controller/inputconvert/inputconvertnormal.cpp:43-58`); it relies on the widget being forced to the frame aspect.

### 3.3 Mouse -> scrcpy events (SDK mouse mode, scrcpy defaults)

Stock behaviour (`SC app/src/input_manager.c`, `mouse_sdk.c`, `control_msg.h`; defaults in `doc/mouse.md`):

| Qt event | scrcpy message | Details |
|---|---|---|
| Left press / move-with-button / release | `INJECT_TOUCH_EVENT` DOWN / MOVE / UP, pointer id `-1` (MOUSE), pressure 1.0 on down/move and 0.0 on up, `action_button=PRIMARY`, `buttons` = current mask | `mouse_sdk.c:58-105`, ids at `control_msg.h:21-25`. With only the primary button the server turns the MOUSE pointer into a **finger/touchscreen** event (`J/control/Controller.java:428-442`). |
| Move with no button | same message, `HOVER_MOVE` (when hover enabled; default on, `doc/mouse.md` "Mouse hover") | `mouse_sdk.c:63-72`. Throttle or skip in v1 (a 1 kHz mouse floods the queue). |
| Right button | **not injected**; `BACK_OR_SCREEN_ON` (key down/up actions), turns the screen on if it was off | `input_manager.c:108-122,755-759`; `control_msg.c:142-144`; `Controller.java:554-571` |
| Middle button | `INJECT_KEYCODE` HOME down/up | `input_manager.c:71-74,760-764` |
| 4th button (X1) | `INJECT_KEYCODE` APP_SWITCH | `input_manager.c:765-769` |
| 5th button (X2) | expand notification panel; double-click = settings panel | `input_manager.c:770-778` |
| Shift + secondary button | forwarded to the device as a real mouse button (`buttons` mask) | `input_manager.c:745-747`; `mouse_sdk.c:15-34` |
| Wheel | `INJECT_SCROLL_EVENT` with position, `hscroll`,`vscroll` floats | `input_manager.c:883-912`; serialised clamped to [-16,16] (`control_msg.c:128-141`) |
| Ctrl/Shift + left drag | virtual second finger (below) | `input_manager.c:813-880` |

Wheel scale: SDL's `preciseY` (used at `input_manager.c:899-901`) is in wheel-notch units (1.0 per detent for a normal wheel); Qt reports `angleDelta().y()` in eighths of a degree, 120 per 15-degree notch ([DOC](https://doc.qt.io/qt-6/qwheelevent.html#angleDelta)). Both are positive when the wheel moves away from the user, so `vscroll = angleDelta.y() / 120.0`, `hscroll = angleDelta.x() / 120.0`. On touchpads/macOS use `pixelDelta` when non-null (the doc shows the pattern). QtScrcpy divides by 64 instead (`QSC .../inputconvertnormal.cpp:69-70`), i.e. ~1.9 per notch; pick one and tune on a device.

Pointer id choice for v1: use `-1` (MOUSE) exactly like scrcpy, or `-2` (GENERIC_FINGER) like QtScrcpy (`QSC .../inputconvertnormal.cpp:48-59`); for a primary-button-only gesture the server produces the same finger touch (`Controller.java:428-442`). Using `-2` avoids having to model hover/buttons at all and is the smallest correct v1.

**Ctrl+click virtual finger** (pinch-to-zoom / rotate; Shift = vertical tilt, Ctrl+Shift = horizontal tilt) **[SRC]** `input_manager.c:333-367,813-880`:
* On left-DOWN with Ctrl or Shift held (and no vfinger yet): send the real finger as pointer `-2` and inject a second pointer id `-3` (VIRTUAL_FINGER) DOWN at the **mirrored point** about the frame centre: `invert_x = ctrl XOR shift`, `invert_y = ctrl`; mirrored point `x' = W - x` if `invert_x`, `y' = H - y` if `invert_y` (`:357-367,861-868`).
* While the vfinger is down, **every** move also emits a MOVE for pointer `-3` at the mirrored point; on left-UP emit UP for both (`:655-664,873-879`). Virtual finger messages use pressure 1.0 (0.0 on up), `action_button=0`, `buttons=0` (`:337-355`).
* The server supports multiple pointers: secondary pointers become `ACTION_POINTER_DOWN/UP` with the pointer index (`Controller.java:444-456`).

Controller queue behaviour to copy: scrcpy queues at most **60** droppable messages and drops beyond that, never dropping UHID create/destroy (`SC app/src/controller.c:8,100-115`; `control_msg.c:328-335`). In Qt, coalesce MOVE/scroll messages (keep only the newest MOVE per pointer) instead of dropping DOWN/UP.

### 3.4 Keyboard

**Qt key -> Android keycode table (SDK injection).** Union of scrcpy's tables (`SC app/src/keyboard_sdk.c:29-194`) and QtScrcpy's (`QSC .../inputconvertnormal.cpp:186-424`); AKEYCODE values from `SC app/src/android/keycodes.h`:

| Qt::Key | AKEYCODE (value) | Notes |
|---|---|---|
| Key_Return | ENTER (66) | |
| Key_Enter (keypad) | NUMPAD_ENTER (160) | |
| Key_Escape | ESCAPE (111) | |
| Key_Backspace | DEL (67) | |
| Key_Delete | FORWARD_DEL (112) | |
| Key_Tab | TAB (61) | |
| Key_Home / Key_End | MOVE_HOME (122) / MOVE_END (123) | |
| Key_PageUp / Key_PageDown | PAGE_UP (92) / PAGE_DOWN (93) | |
| Key_Left/Up/Right/Down | DPAD_LEFT 21 / UP 19 / RIGHT 22 / DOWN 20 | |
| Key_Shift / Control / Alt / Meta | SHIFT_LEFT 59 / CTRL_LEFT 113 / ALT_LEFT 57 / META_LEFT 117 | scrcpy distinguishes L/R (right: 60 / 114 / 58 / 118); Qt does not, needs `nativeVirtualKey`/`nativeScanCode` |
| Key_A..Key_Z | A (29) .. Z (54) | letters and space are always injected as raw key events in the default mode |
| Key_Space | SPACE (62) | |
| Key_0..Key_9 | 0 (7) .. 9 (16) | raw only in `--raw-key-events` mode |
| keypad 0-9 | NUMPAD_0 (144) .. NUMPAD_9 (153) | raw mode; with NumLock **off** and no Shift they map to nav keys instead (INSERT/END/DOWN/PGDN/LEFT/RIGHT/HOME/UP/PGUP/FORWARD_DEL, `keyboard_sdk.c:59-72,162-170`) |
| punctuation `, . - = [ ] \ ; ' / @ + #  *` and backquote | COMMA 55, PERIOD 56, MINUS 69, EQUALS 70, LEFT_BRACKET 71, RIGHT_BRACKET 72, BACKSLASH 73, SEMICOLON 74, APOSTROPHE 75, SLASH 76, AT 77, PLUS 81, POUND 18, STAR 17, GRAVE 68 | raw mode only (`keyboard_sdk.c:106-153`) |
| Android system keys (not on a PC keyboard) | HOME 3, BACK 4, MENU 82, POWER 26, VOLUME_UP 24, VOLUME_DOWN 25, APP_SWITCH 187 | sent from shortcuts/mouse buttons, not typed |

**Metastate** (`SC app/src/android/input.h:28-79`): SHIFT_ON 0x1, ALT_ON 0x2, SHIFT_LEFT 0x40, SHIFT_RIGHT 0x80, ALT_LEFT 0x10, ALT_RIGHT 0x20, CTRL_ON 0x1000, CTRL_LEFT 0x2000, CTRL_RIGHT 0x4000, META_ON 0x10000, META_LEFT 0x20000, META_RIGHT 0x40000, CAPS_LOCK 0x100000, NUM_LOCK 0x200000. scrcpy sets the specific L/R bits from SDL's modifier state and then ORs the generic bit (`keyboard_sdk.c:196-251`); QtScrcpy only sets the generic bits (`QSC .../inputconvertnormal.cpp:426-454`). v1: generic bits from `QKeyEvent::modifiers()` plus `AMETA_NUM_LOCK_ON/CAPS` only if you track lock state yourself (Qt has no lock-state modifier flags in `modifiers()`).

**Default mode is MIXED** (`SC app/src/options.c:84`) and the rule is: letters and space -> raw key events (down/up); numbers and "special characters" -> **text injection** (`INJECT_TEXT`); everything in the special table (Enter, arrows, ...) -> raw (`keyboard_sdk.c:172-191,298-328`; rationale in `doc/keyboard.md` "Text injection preference": letters stay raw so WASD works in games). The SDL implementation gets text from separate text events; with Qt, one `QKeyEvent` carries both, so:

```cpp
void DeviceView::keyPressEvent(QKeyEvent* e) {
    if (auto code = specialKey(e->key(), e->modifiers())) {            // table above (nav, Enter, modifiers, keypad nav)
        sendKey(AKEY_EVENT_ACTION_DOWN, *code, meta(e), e->isAutoRepeat() ? ++m_repeat : (m_repeat = 0));
        return;
    }
    const QString t = e->text();
    const bool ctrlLike = e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier);   // careful: AltGr (below)
    if (isAsciiLetterOrSpace(e->key()) && (t.size() == 1 || ctrlLike)) {
        sendKey(DOWN, letterOrSpaceCode(e->key()), meta(e), repeatCount(e)); // raw; keyReleaseEvent sends UP
    } else if (!ctrlLike && !t.isEmpty() && t.at(0).isPrint()) {
        sendText(t);                                                        // INJECT_TEXT, <= 300 bytes UTF-8
    }
}
```

* `INJECT_TEXT` max is **300 bytes**, truncated at a UTF-8 boundary (`SC app/src/control_msg.h:17`, `control_msg.c:113-117`). The SDK path is "limited to ASCII and some other characters" (`doc/keyboard.md`, "SDK keyboard"), so non-ASCII typing needs the clipboard route below or UHID.
* Key repeat: scrcpy forwards repeats with an incrementing counter unless `--no-key-repeat` (`keyboard_sdk.c:281-288`); a text key held down generates repeated text events in SDL, which Qt reproduces via auto-repeated `keyPressEvent`s carrying `text()`.
* **Windows caution [general knowledge, UNVERIFIED here]:** AltGr arrives as Ctrl+Alt; treat "Ctrl+Alt both set and `text()` non-empty" as a text key, not a shortcut. On macOS Qt swaps Ctrl/Meta unless `Qt::AA_MacDontSwapCtrlAndMeta` is set.
* scrcpy keeps its own shortcuts behind a **MOD** key (left Alt or left Super) and forwards all Ctrl+key to the device (`doc/shortcuts.md`; `input_manager.c:384-558`). In a tabbed Qt app, bind your equivalents with `QAction`/`QShortcut` using a reserved prefix that does not collide with device typing, and add a "capture input" mode (section 5.3).

**UHID keyboard (alternative; defer to v2).** `--keyboard=uhid` (`doc/keyboard.md`): send `UHID_CREATE` once with a HID report descriptor (`SC app/src/uhid/keyboard_uhid.c:122-161`, descriptor at `app/src/hid/hid_keyboard.c:54-`), then `UHID_INPUT` reports of 8 bytes `[modifier byte][reserved][6 key usages]` (`hid_keyboard.c:18-26`; modifier bits LCTRL..RGUI at `:8-16`). Key repeat is ignored because Android repeats (`keyboard_uhid.c:65-69`), no text events are sent (`:132-135`), the device sends LED state back (Caps/Num) via `UHID_OUTPUT` device messages (`SC app/src/receiver.c:109-152`; `keyboard_uhid.c:90-120`), and the Android side needs the physical-keyboard layout configured once (`doc/keyboard.md`). Why not v1: it needs scancode -> HID usage tables per platform (SDL scancodes already equal USB usage ids, Qt's `nativeScanCode` does not, **[INFERENCE]**), device-side layout setup, LED synchronisation and create/destroy lifecycle messages that must never be dropped (`control_msg.c:328-335`). It does handle all characters and IMEs, so it is the right v2 upgrade.

**Recommendation for v1:** SDK injection in MIXED mode as above (raw key events for letters, space and the special table; `INJECT_TEXT` for printable non-letters), plus the clipboard route for pasting arbitrary text.

### 3.5 Clipboard sync

* **Device -> computer: automatic.** With autosync (default `true`, `SC app/src/options.c:93`) the server listens to the Android primary-clip change and sends `DEVICE_MSG_TYPE_CLIPBOARD` (`SC J/control/Controller.java:117-136`; ids at `app/src/device_msg.h:14-18`, max 256 KiB-5 `:10-12`). The client posts it to the **main thread** and sets the local clipboard only if the text differs (`SC app/src/receiver.c:44-61,76-91`; the device-message read loop is a dedicated receiver thread on the control socket, `receiver.c:180-200`). In Qt: receive on the control reader thread, `QMetaObject::invokeMethod(qApp, ..., Qt::QueuedConnection)` and call `QGuiApplication::clipboard()->setText()` on the GUI thread, comparing with the current text first. Loop prevention on the server uses an `isSettingClipboard` flag (`Controller.java:123-125,593-596`); the client's equality check covers the other direction.
* **Computer -> device: on demand, not continuous.** On **Ctrl+V** (when autosync is on and not "legacy paste") the client first sends `SET_CLIPBOARD(text, paste=false, sequence)` and then forwards the Ctrl+V key events (`SC app/src/input_manager.c:564-591`; wire layout `control_msg.c:148-153`: type, `u64 sequence`, `u8 paste`, `u32 len`, UTF-8; limit `control_msg.h:19`). The two messages are serialised on the same control socket, so no acknowledgement is needed in SDK mode (`keyboard_sdk.c:347`: `async_paste=false`; `sequence` 0 means "no ack", `input_manager.c:48`). MOD+v sends `SET_CLIPBOARD(paste=true)`: the server then presses the Android PASTE key on Android >= 7 (`Controller.java:593-613`). MOD+Shift+v or `--legacy-paste` injects the clipboard as `INJECT_TEXT` (`input_manager.c:237-265,496-506`).
* **Copy/cut a device selection:** MOD+c / MOD+x send `GET_CLIPBOARD(copy_key=COPY|CUT)`; the server presses COPY/CUT (Android >= 7) and returns the text (`input_manager.c:160-174,486-495`; `control_msg.h:48-52`; `Controller.java:573-591`). If autosync is off the server replies to every `GET_CLIPBOARD`; if on, the change listener does it.
* Note the ack path (`DEVICE_MSG_TYPE_ACK_CLIPBOARD`) exists for UHID/AOA keyboards that must delay Ctrl+V until the device clipboard is set (`receiver.c:92-108`); you only need it for UHID in v2.

---

## 4. Threading model

### 4.1 Recommended layout (one session = one device = one tab)

```
 adb tunnel sockets            Session (QObject in GUI thread, owns everything below)
 ------------------
 video socket --recv--> [R] reader/demux thread --packets--> [D] decode thread --QVideoFrame--> FrameMailbox
                                                                                                  |
 control socket <-send- [C] controller thread <-- ControlMsg queue (cap 60) <-- GUI thread input   | 1 queued wake-up
 control socket --recv->[X] device-msg thread --clipboard--> GUI thread                           v
                                                                              GUI thread: present(latest) -> sink/QRhiWidget
```

* **R**: blocking `recv` loop, exactly the stock demuxer: read codec id/meta once, then header, payload, config merge (`SC app/src/demuxer.c:137-283`). Use blocking socket reads in the thread (stock uses `net_recv_all`, `demuxer.c:57,70,103,117`), not the Qt event loop.
* **D**: owns `AVCodecContext`, `AVFrame`, the `sws`/copy code, and produces `QVideoFrame`s (or plane copies). **Is the R/D split worth it?** Stock scrcpy runs recv and decode on one thread (the decoder is a packet sink called from the demuxer thread, `demuxer.c:260`, `decoder.c`). A single combined thread is a valid v1 simplification. The split pays off because (1) the socket is drained while a slow frame decodes (keeps adb/TCP buffers from backing up and adding latency), (2) hardware decode readbacks (section 2.5) block, (3) it enables a catch-up policy (4.3). Follow your requested model, but keep the packet queue between R and D explicit so the policy is in one place.
* **GUI**: only `present()` and input. Never decode, `recv`, or `memcpy` frame planes here if avoidable (the AVFrame -> QVideoFrame copy runs on D).
* **C**: serialise `ControlMsg` from a queue; stock has a controller thread with a 60-message droppable queue (`SC app/src/controller.c:8,100-115`). Writes to the tunnel can block, so do not write from the GUI thread.
* **X**: device-message receiver (`SC app/src/receiver.c:180-200`); clipboard goes to the GUI thread.

### 4.2 Packet queue R -> D: what may and may not be dropped

You cannot drop arbitrary packets before decoding (P-frame references; stock scrcpy never does). Therefore the R->D queue is either unbounded (simple, memory grows if D stalls) or bounded with **catch-up mode** **[DESIGN]**: if depth exceeds N packets (or the oldest queued PTS is older than ~300 ms), discard the queued packets, `avcodec_flush_buffers()`, send `RESET_VIDEO` (type 17, `control_msg.h:27-46`), and discard until the next packet with `AV_PKT_FLAG_KEY` (the server restarts the encoder and emits config + keyframe; the config merge must still run so the new SPS reaches the decoder, i.e. keep merging on R even while D discards). Log every catch-up; it should be rare.

### 4.3 Presentation backpressure (the scrcpy frame_buffer pattern)

The stock design is a **single pending slot plus a consumed flag**:
* `sc_frame_buffer_push` swaps the new frame into the pending slot under a mutex and reports whether the previous frame had been consumed (`SC app/src/frame_buffer.c:49-75`); `consume` moves it out and sets the flag (`:77-88`).
* The screen posts `SC_EVENT_NEW_FRAME` to the UI thread **only if the previous frame was already consumed**; if it was not, the already-posted event will pick up the newer frame, and the skipped frame is counted (`SC app/src/screen.c:299-323`; `previous_skipped`). QtScrcpy copies this almost line for line (`QSC src/device/decoder/videobuffer.cpp:73-93`, `decoder.cpp:146-169`).

Qt version:

```cpp
class FrameMailbox {                       // owned by Session, outlives the view
public:
    // decode thread; returns true if a GUI wake-up must be posted
    bool push(QVideoFrame f) {
        QMutexLocker l(&m_mutex);
        const bool previousSkipped = m_hasPending;      // pending but not yet consumed
        m_pending = std::move(f); m_hasPending = true;
        return !previousSkipped;                        // wake the GUI only when it is not already scheduled
    }
    // GUI thread
    std::optional<QVideoFrame> take() {
        QMutexLocker l(&m_mutex);
        if (!m_hasPending) return std::nullopt;
        m_hasPending = false; return std::exchange(m_pending, {});
    }
private: QMutex m_mutex; QVideoFrame m_pending; bool m_hasPending = false;
};
// decode thread:  if (mailbox.push(std::move(vf))) QMetaObject::invokeMethod(view, &View::onNewFrame, Qt::QueuedConnection);
// GUI thread:     void View::onNewFrame() { if (auto f = mailbox.take()) { m_mapper.frame = f->size(); sink->setVideoFrame(*f); } }
```

Result: at most one wake-up and one frame are ever in flight, the GUI thread always renders the newest frame, and bursts are absorbed without growth. This also fixes the unbounded queued-signal behaviour of calling `QVideoSink::setVideoFrame` directly from D (section 1.1). The GUI hop is also the right place to update the **presented frame size** `F` used by input mapping (3.2), keeping size changes and the picture in step.

Pause presenting for hidden tabs: keep **decoding** (references must stay valid) but let `onNewFrame` return early when the view is hidden, and present the latest frame in `showEvent`.

### 4.4 Shutdown ordering

Stock order (`SC app/src/scrcpy.c:958-1065`): stop the input path (`:984`, controller stop), `sc_server_stop` which **shuts down the sockets and kills the server** (`:997-998`), then "now that the sockets are shutdown, the demuxer and controller are interrupted, we can join them" (`:1008-1015,1043`), then destroy the screen/frame buffer (`:1038-1039`; the comment at `:952-956` says the window is closed immediately but `screen_destroy` waits until the video demuxer thread is joined, because the demuxer pushes into the screen), finally join the server process (`:1062`). Note "closing either the video socket or the control socket tears down the entire server session" (`scrcpy-protocol-3.3.4.md` section H.1).

For Qt:
1. GUI: disable input (`setEnabled(false)` on the view or a `m_closing` flag); stop sending.
2. `Session::stop()` is **asynchronous**: set atomic stop flags; close/shutdown the video, control sockets (this unblocks blocking `recv` in R and X, and `send` in C); stop the control queue.
3. R exits -> signals D (push a sentinel / set a flag and wake its condition variable) -> D exits. No decoder drain is needed on teardown; just `av_frame_free`, `avcodec_free_context`, `av_packet_free`.
4. Wait for **all worker threads** via their `finished()` signals (never `QThread::wait()` on the GUI thread while a worker might `BlockingQueuedConnection` into it).
5. Only then destroy the view/sink and the mailbox (the mailbox is owned by the Session precisely so a late `push` cannot touch a deleted widget; D holds `QPointer<View>` or posts through the Session, never through a raw view pointer).
6. Finally terminate the adb/server process and delete the tab.
Closing a tab while the session is `Starting` must follow the same path; make `stop()` idempotent.

---

## 5. Window and tab concerns

### 5.1 Pages with a live video widget

* `QTabWidget` hides the non-current page (a `QStackedWidget`), so the video widget gets hide/show events. With (a) that hides a native window (see 1.1 gotcha 2); with (b)/(c) it is an ordinary widget.
* Keep decoding while hidden, skip presenting (4.3), and call `present(lastFrame)` in `showEvent`/`currentChanged` to avoid a stale or black first paint ([DOC currentChanged](https://doc.qt.io/qt-6/qtabwidget.html#currentChanged)).
* Many simultaneous native child windows are expensive ([DOC createWindowContainer](https://doc.qt.io/qt-6/qwidget.html#createWindowContainer): "Using many window container instances ... can greatly hurt the overall performance"). If you expect more than a handful of live tabs, prefer (b)/(c) from the start; only the *visible* page needs a live surface in any case.

### 5.2 Detaching a tab, fullscreen

* **Make the view disposable.** The `Session` owns sockets, decoder, mailbox and the geometry state; the view is a thin attachable thing: `session->attachView(IVideoSurface*)`. Detach = create a new top-level window containing a new view, attach it, delete the old view. This avoids reparenting a live native window / GL context / `QRhi`, which Qt explicitly says changes the underlying QRhi for `QRhiWidget` ([DOC](https://doc.qt.io/qt-6/qrhiwidget.html): implement `releaseResources()`), and re-creates native windows for `QVideoWidget`.
* **Fullscreen of one tab:** detach to its own window, then `showFullScreen()`; restore by re-docking. `QVideoWidget::setFullScreen()` exists but works by toggling `Qt::Window` via `setWindowFlags` and then `showFullScreen()`/`showNormal()` (`QTMM qvideowidget.cpp:112-142`), which hides and recreates the native window; I would not use it inside a tab. scrcpy's equivalent is MOD+f (`SC app/src/input_manager.c:508-512`, `doc/shortcuts.md`). Remember to forward Escape to the device unless you reserve a fullscreen-exit chord (QtScrcpy exits fullscreen on Escape, `QS QtScrcpy/ui/videoform.cpp:865-867`, a trade-off against Escape being a device key).
* Re-attaching a view must re-present the last frame immediately.

### 5.3 Keyboard focus: keys go to the device, not the tab bar

* A widget only receives key events if it has a focus policy that allows it ([DOC focusPolicy](https://doc.qt.io/qt-6/qwidget.html): "You must enable keyboard focus for a widget if it processes keyboard events"). Give the video widget `Qt::StrongFocus`.
* Stop the tab bar from keeping or stealing focus: `tabWidget->tabBar()->setFocusPolicy(Qt::NoFocus)`; on `QTabWidget::currentChanged` call `currentWidget()->setFocus(Qt::OtherFocusReason)`; also `setFocus()` on mouse press in the view.
* Tab/Shift+Tab are consumed by focus traversal unless you override `QWidget::focusNextPrevChild(bool)` and return `false` (the docs describe overriding it to control traversal: [DOC focusNextPrevChild](https://doc.qt.io/qt-6/qwidget.html)).
* Application shortcuts (Ctrl+W, Ctrl+Tab, ...) would trigger before your `keyPressEvent`. When a shortcut is about to fire, Qt sends `QEvent::ShortcutOverride` to the focus widget; **accepting it delivers the key as a normal key press** ([DOC QEvent::ShortcutOverride](https://doc.qt.io/qt-6/qevent.html)). Implement an explicit **"capture keyboard" mode**: while the video widget has focus and capture is on, accept `ShortcutOverride` for everything except a reserved chord (e.g. Ctrl+Alt+Escape or a toolbar toggle). This mirrors scrcpy forwarding "All Ctrl+key shortcuts ... to the device" and reserving MOD for itself (`doc/shortcuts.md`). Show a visible capture indicator.
* Windows: a lone Alt press activates the menu bar; swallow Key_Alt/Key_Meta in capture mode and forward them as modifier events. Qt delivers separate press/release for modifier keys.
* With (a): the container delegates focus to its inner window through `requestActivate()` and "whether `QWindow::requestActivate()` actually gives the window focus, is platform dependent" ([DOC](https://doc.qt.io/qt-6/qwidget.html#createWindowContainer)). Because both windows are `WindowTransparentForInput` the keys should stay with the `QVideoWidget` **[UNVERIFIED]**; test 1.5 item 4.
* Right-click is BACK, so do **not** attach a context menu to the video widget (`Qt::NoContextMenu`); put device actions in a toolbar/menu instead.

### 5.4 Cursor

scrcpy in SDK mode does **not** hide the cursor; it only captures and hides it in relative mouse modes (uhid/aoa), `SC app/src/screen.c:160-162,675-678`. For Qt: `setCursor(Qt::BlankCursor)` (or a small crosshair `QCursor(QPixmap)`) on the video widget; with (a) also test that the cursor takes effect over the native child (if not, set it on the `QVideoWidget` and/or use `QGuiApplication::setOverrideCursor` between Enter/Leave events). Offer it as an option: a hidden cursor makes it hard to know where a hover would land.

---

## 6. Summary

* **Rendering v1:** `QVideoSink` + `QVideoWidget` fed with `QVideoFrame(Format_YUV420P)`, copied row by row using `QVideoFrame::bytesPerLine(plane)` and `AVFrame::linesize`. Thread-safe entry point, Qt uploads three `R8` planes with the right stride, does colour conversion and aspect fit. Put it behind an `IVideoSurface` interface and run the seven acceptance tests in 1.5; if native-window behaviour (tab switching, detach, input delivery, cursor) fails any, switch to `QRhiWidget` (also removes the Qt Multimedia/second-FFmpeg deployment). `QOpenGLWidget` (QtScrcpy's way) remains the proven fallback and the choice for Qt < 6.7.
* **Backends:** FFmpeg backend is the Qt Multimedia default on Windows and desktop Linux (6.8 and later); WMF is deprecated since 6.10; YUV420P upload does not depend on the backend, but the backend plugin must load for `QVideoSink` to exist. Qt 6.10.3 here ships FFmpeg 7.1-line DLLs (avcodec-61) next to the project's n8.1.3 (avcodec-62).
* **Decoding:** demux with the 12-byte header, stash CONFIG, prepend it to the next packet (scrcpy's merger), `avcodec_send_packet` / `avcodec_receive_frame` loop, single-threaded decoder, read the frame size from every `AVFrame`. `AV_CODEC_FLAG_LOW_DELAY` is irrelevant to the H.264 decoder in n7.1; do not use frame threading. HW decode (d3d11va/vaapi + `av_hwframe_transfer_data` -> NV12) is a v2 feature with a readback cost.
* **Input:** map widget -> frame coordinates with the same letterbox formula the renderer uses, in logical pixels, from a "presented frame size" updated on the GUI thread; send that size with every positional message so the server drops stale events after rotation. Left = finger touch, wheel = scroll (`angleDelta/120`), right = BACK_OR_SCREEN_ON, middle = HOME, X1 = APP_SWITCH, X2 = notification panel, Ctrl/Shift+drag = virtual finger at the mirrored point. Keyboard v1 = SDK keycodes (table in 3.4) with raw events for letters/space/special keys and `INJECT_TEXT` for printable non-letters; UHID is the v2 upgrade. Clipboard: device->PC automatic, PC->device on Ctrl+V via `SET_CLIPBOARD` then the key.
* **Threading:** R (socket + demux + config merge), D (decode + QVideoFrame copy), GUI (present + input), C (control writer), X (device-message reader). Single-slot mailbox with "wake the GUI only if not already scheduled" for backpressure; never drop packets individually (optional catch-up = flush + `RESET_VIDEO`). Shutdown: stop input, shut sockets (unblocks workers), wait for all `finished()`, then destroy view and mailbox.
* **Tabs:** keep decoding while hidden, present on show; disposable views for detach/fullscreen; `StrongFocus` + `NoFocus` tab bar + `focusNextPrevChild` override + `ShortcutOverride` handling for key capture; no context menu on the video widget.

---

## 7. Open questions (not resolved by this research)

1. **Server/protocol version for v1.** This doc and `scrcpy-protocol-3.3.4.md` assume the stock 3.3.4 server. Upstream v4.0/v4.1 and QtScrcpyCore use the incompatible session-packet layout (flag bits moved, size announced in-band). Decide and pin one; the demuxer is the only code that changes. (I read `SC41 app/src/demuxer.c` and `decoder.c`, not the 4.x server.)
2. **`QVideoWidget` behaviour inside `QTabWidget`** (black frame on show, detach/reparent, focus, cursor, hover, mouse tracking, whether the transparent-for-input windows really forward events to the widget on Windows D3D11) is derived from source reading only. Needs the 1.5 spike. Not checked at all: Linux/Wayland.
3. **Colour space/range of the stream.** The server does not appear to set colour metadata; Qt and QtScrcpy both assume BT.709 limited range. Verify with real frames (`AVFrame::colorspace`, `color_range`) on several SoCs/encoders (some encoders emit full-range or BT.601).
4. **Mid-gesture rotation:** a touch in flight when the device rotates may leave the server's pointer state pressed (events with stale size are dropped, including the UP). Stock scrcpy has no handling; the proposed mitigation is untested.
5. **Does the server clamp out-of-range touch coordinates?** (`AffineMatrix`/`Device.injectEvent` not read; also open in `scrcpy-protocol-3.3.4.md` K.2.) The client clamps defensively.
6. **Throughput on target hardware.** One AVFrame -> QVideoFrame copy per frame is ~3.9 MB at 1080x2400; per-frame allocation (`QByteArray`) vs a pool, and GUI-thread cost of `QVideoWindow::render()` with several visible sessions, are unmeasured.
7. **HEVC**: I verified H.264 only for `AV_CODEC_FLAG_LOW_DELAY` and reorder behaviour; HEVC decoder latency flags unchecked. AV1 and its missing config-merge are out of scope (see `scrcpy-protocol-3.3.4.md` K.1).
8. **Hardware decode** (v2): which pixel format each device type returns for H.264/HEVC on the target GPUs, behaviour of `get_format` re-invocation on SPS change with d3d11va, and the real readback cost.
9. **Left/right modifier distinction and non-US layouts** on Qt: needs `nativeVirtualKey`/`nativeScanCode` mapping per platform; AltGr and dead-key behaviour with `QKeyEvent::text()` untested; IME text is not covered by the SDK path.
10. **Whether Qt Multimedia can be avoided entirely** in the shipped build (option c) while still using `windeployqt` cleanly; and whether Qt 6.10.3's `ffmpegmediaplugin.dll` could ever resolve the project's `avcodec-62.dll` via PATH (names differ, so I expect not).
11. **QRhiWidget** specifics in 6.10 (tab hide/show, `releaseResources()` on detach, D3D11 vs D3D12) were taken from the class documentation only; no prototype.
12. **Audio** (not covered): playback path and A/V pacing; the stock decoder path for audio is separate (`SC app/src/demuxer.c:201-215`).

## Appendix A: Source index

Qt documentation: [QVideoSink](https://doc.qt.io/qt-6/qvideosink.html) (thread-safety note), [QVideoFrame](https://doc.qt.io/qt-6/qvideoframe.html), [QVideoFrameFormat](https://doc.qt.io/qt-6/qvideoframeformat.html), [QVideoWidget](https://doc.qt.io/qt-6/qvideowidget.html), [QWidget::createWindowContainer limits and focus properties](https://doc.qt.io/qt-6/qwidget.html), [QRhiWidget](https://doc.qt.io/qt-6/qrhiwidget.html), [QRhiTextureSubresourceUploadDescription](https://doc.qt.io/qt-6/qrhitexturesubresourceuploaddescription.html), [QOpenGLWidget](https://doc.qt.io/qt-6/qopenglwidget.html), [Qt Multimedia backends 6.8](https://doc.qt.io/qt-6.8/qtmultimedia-index.html) and [latest](https://doc.qt.io/qt-6/qtmultimedia-index.html), [High DPI](https://doc.qt.io/qt-6/highdpi.html), [QWheelEvent](https://doc.qt.io/qt-6/qwheelevent.html), [QSinglePointEvent](https://doc.qt.io/qt-6/qsinglepointevent.html), [QEvent](https://doc.qt.io/qt-6/qevent.html), [QTabWidget](https://doc.qt.io/qt-6/qtabwidget.html), [QKeyEvent](https://doc.qt.io/qt-6/qkeyevent.html).
Qt sources (6.8 unless noted): `src/multimediawidgets/qvideowidget.cpp`, `src/multimediawidgets/qgraphicsvideoitem.cpp`, `src/multimedia/video/{qvideosink,qvideowindow,qvideoframe,qvideotexturehelper,qmemoryvideobuffer}.cpp`, `src/multimedia/video/qvideotexturehelper_p.h`, `src/multimedia/video/qvideowindow_p.h`, `src/multimedia/platform/qplatformvideosink.cpp`; `dev` and `v6.10.3` tags spot-checked for `qvideowidget.cpp`, `qvideosink.cpp`, `qvideoframe.h`.
Forum/bugs (secondary, via search): https://forum.qt.io/topic/136415/how-to-create-qvideoframe-from-avframe-from-ffmpeg-in-qt6 (map + copy approach), QTBUG-12607, QTBUG-34138.
scrcpy: client `app/src/{demuxer,decoder,packet_merger,frame_buffer,screen,input_manager,keyboard_sdk,mouse_sdk,control_msg,receiver,controller,scrcpy,options}.c`, `app/src/{control_msg,device_msg}.h`, `app/src/uhid/keyboard_uhid.c`, `app/src/hid/hid_keyboard.c`, `app/src/android/{keycodes,input}.h`; server `J/device/{Streamer,Size}.java`, `J/video/{SurfaceEncoder,ScreenCapture}.java`, `J/control/{Controller,PositionMapper}.java`; docs `doc/{develop,keyboard,mouse,shortcuts}.md`; all at tag v3.3.4 unless `SC41`.
QtScrcpy: `QtScrcpy/render/qyuvopenglwidget.{h,cpp}`, `QtScrcpy/ui/videoform.cpp`; QtScrcpyCore `src/device/decoder/{decoder,videobuffer}.cpp`, `src/device/demuxer/demuxer.cpp`, `src/device/controller/inputconvert/inputconvertnormal.cpp`.
FFmpeg n7.1: `libavcodec/{avcodec.h,options_table.h,pthread_frame.c,h264dec.c,h264_slice.c}`, `libavutil/hwcontext.h`, `doc/examples/hw_decode.c`.
