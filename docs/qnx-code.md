# QNX code: the patterns that actually compile

Companion to [qnx-guide.md](qnx-guide.md). The guide covers getting a target and operating it; this
document is about the code — the APIs, call orders, and porting idioms that QNX programs actually use.

Everything here is grounded in source I read, not in recollection. The two reference implementations:

| Source | Why it matters |
| --- | --- |
| [`qnx-ports/mediapipe`](https://github.com/qnx-ports/mediapipe) → `mediapipe/examples/qnx/qnx_defs.cc` (705 lines) | The canonical QNX camera → AI → Screen/EGL present pipeline, in real upstream code |
| [`qnx-ports/epoll`](https://github.com/qnx-ports/epoll) → `epoll-mgr.c` (1167), `epoll.c` (216) | A complete production resource manager: channels, pulses, timers, `_IO_NOTIFY`, client side |
| [`qnx-ports/aports`](https://github.com/qnx-ports/aports) → `extra/llama.cpp`, `extra/gtk4` | What a QNX patch and APKBUILD look like when a real port ships |
| [`qnx/qnx-agent-skills`](https://github.com/qnx/qnx-agent-skills) → `skills/qnx-platform-facts` | Distilled platform truths, each one confirmed by whoever hit the wall |

Quoted code below is from those repos, trimmed to the relevant lines. Where I am extrapolating rather
than quoting, it says so.

---

## 1. Three primitives, and the Linux thing each replaces

| QNX | Linux analogue | What it actually is |
| --- | --- | --- |
| `ChannelCreate` + `MsgReceive`/`MsgReply` | pipe/socket, but synchronous | A channel is a message port; a client blocks in `MsgSend` until the server replies |
| Pulse (`MsgSendPulse`, `SIGEV_PULSE`) | signal/eventfd | A fixed 8-bit code + 32-bit value, delivered as an ordinary message — no signal handler, no async-signal-safety rules |
| Resource manager (`resmgr_attach`) | a driver + `/dev` node | A user-space process that publishes a path and receives POSIX file operations as messages |

Two consequences that explain most QNX code you will read:

1. **An fd on QNX can be a connection ID (coid), not an index into a kernel table.** `ConnectAttach`
   returns an fd; that fd *is* the coid, usable with `MsgSend`. epoll exploits this: `epoll_create1`
   returns a coid-based fd so the epoll object is just another server you can message.
2. **Blocking is the concurrency model, so timeouts must be explicit.** There is no "signal interrupts
   the syscall" habit. You arm a pulse-timer and either reply later (`_RESMGR_NOREPLY`) or reply when
   the pulse arrives.

---

## 2. A resource manager, in call order

This is the skeleton from `epoll-mgr.c` with the epoll specifics stripped. The order is the part worth
memorising — it is the same for any custom `/dev` node you would write for a home-lab device.

```c
// 1. A channel to receive messages on. Flags choose the semantics you need.
chid = ChannelCreate(_NTO_CHF_UNBLOCK | _NTO_CHF_DISCONNECT
                     | (path ? 0 : _NTO_CHF_PRIVATE));

// 2. A dispatch handle bound to that channel. This is what routes messages
//    to your handlers; without it you are hand-decoding everything.
dpp = dispatch_create_channel(chid, 0);

// 3. The default attribute for the node you are publishing.
iofunc_attr_init(&resmgr->devnode_attr, S_IFNAM | 0666, NULL, NULL);
resmgr->devnode_attr.rdev = devno;

// 4. Sizing. nparts_max is the max number of reply iovecs, msg_max_size the
//    largest incoming message you will accept.
resmgr_attr.flags    |= (path ? 0 : RESMGR_FLAG_ATTACH_LOCAL);
resmgr_attr.nparts_max  = 1;
resmgr_attr.msg_max_size = 2048;

// 5. Start from the stock handlers, then override only what you implement.
iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                 _RESMGR_IO_NFUNCS,      &devnode_io_funcs);
connect_funcs.open = &my_open;              // connect functions: open/unlink/rename...

iofunc_func_init(0, NULL, _RESMGR_IO_NFUNCS, &io_funcs);
io_funcs.close_dup = &my_close_dup;         // io functions: read/write/close/notify/unblock...
io_funcs.close_ocb = &my_close_ocb;
io_funcs.msg       = &my_msg;               // your own _IO_* messages
io_funcs.notify    = &my_notify;
io_funcs.unblock   = &my_unblock;

// 6. Pulses are just message codes. Register one per logical event.
quit_code     = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, my_quit_handler,   resmgr);
ionotify_code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, my_notify_handler, resmgr);

// 7. Publish the path.
attach_id = resmgr_attach(dpp, &resmgr_attr, path, _FTYPE_ANY, 0,
                          &connect_funcs, &devnode_io_funcs, resmgr);

// 8. A coid *back to yourself*, as a side channel: this is how the process
//    sends itself pulses without polluting its fd table.
resmgr->coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);

// 9. Bind the pulse event and make it updatable, so the same sigevent can be
//    reused for every notification you arm.
SIGEV_PULSE_INT_INIT(&resmgr->notify_event, resmgr->coid,
                     SIGEV_PULSE_PRIO_INHERIT, ionotify_code, 0);
SIGEV_MAKE_UPDATEABLE(&resmgr->notify_event);
MsgRegisterEvent((struct sigevent *)&resmgr->notify_event, -1);

// 10. The loop. Nobody writes a select() here; dispatch_block sleeps in the
//     kernel until a message or pulse arrives.
ctx = dispatch_context_alloc(dpp);
for (;;) {
    if (dispatch_block(ctx))
        dispatch_handler(ctx);
}
```

Notes that matter in practice:

- **`SIGEV_PULSE_PRIO_INHERIT`** is not decoration. It makes the pulse run at the priority of whoever
  triggered it, so a high-priority client's notification is not queued behind low-priority work. For a
  watchdog or deadline service this is the whole point.
- **`_NTO_CHF_UNBLOCK` + an `unblock` handler** is how a server learns its client died or gave up
  while blocked. Without it, a waiter list leaks entries forever. `epoll` implements `_epoll_io_unblock`
  for exactly this.
- **`_RESMGR_NOREPLY`** is how you defer. You save `ctp->rcvid` and return
  `_RESMGR_NOREPLY`; later you reply with `MsgReply(rcvid, ...)` or, for a multi-part result,
  `MsgWrite` then `MsgError_r`/`MsgReply` — which is exactly what `_epoll_reply_to_waiter` does:

```c
struct _epoll_waitobj *waitobj = malloc(sizeof *waitobj);
*waitobj = (struct _epoll_waitobj){
    .rcvid = ctp->rcvid, .coid = ctp->info.coid, .scoid = ctp->info.scoid,
    .msg = *msg, .id = 0
};

if (msg->i.timeout > 0) {
    struct sigevent timeout_event;
    waitobj->id = ++attr->resmgr->waitobj_id;      // correlate the pulse
    SIGEV_PULSE_INT_INIT(&timeout_event, attr->resmgr->coid,
                         SIGEV_PULSE_PRIO_INHERIT, attr->timeout_code, waitobj->id);
    timer_create(CLOCK_MONOTONIC, &timeout_event, &waitobj->timerid);

    struct itimerspec timer = {
        .it_value    = { .tv_sec = msg->i.timeout / 1000,
                         .tv_nsec = (msg->i.timeout % 1000) * 1000000 },
        .it_interval = { 0, 0 },                    // one-shot, not repeating
    };
    timer_settime(waitobj->timerid, 0, &timer, NULL);
}
TAILQ_INSERT_TAIL(&attr->waiters, waitobj, epoll_waitobj_list_entry);
return _RESMGR_NOREPLY;
```

The pattern to steal for claw-nx: **one waiter object holding `rcvid` + a correlated pulse id + a
`CLOCK_MONOTONIC` timer.** The pulse carries `waitobj->id`, so the timeout handler finds the right
waiter even with many outstanding. That is a 15-second acknowledgment deadline with a clean cancel path,
in about thirty lines.

---

## 3. The client half

```c
fd = ConnectAttach(0, (pid_t)0, chid, _lowest_fd,
                   attach_flags | _NTO_COF_NOINHERIT);
// _lowest_fd            -> get the smallest free fd, like a normal file
// _NTO_COF_NOINHERIT    -> do not survive exec (older kernels return EINVAL; fall back)
// side channel fallback -> CoF flags are honoured only on newer images
```

The `epoll` client also hand-builds an `_IO_CONNECT` message with an `extra_*` payload
(`_EPOLL_IO_CONNECT_EXTRA`) to pass per-open data. That is expert-level and mostly unnecessary: for a
normal service, `MsgSend` a struct you defined, and let `resmgr_attach` do the path work.

Client-side rules:

- `MsgSend` blocks. If you cannot afford to block, use `MsgSendPulse` (fire-and-forget, no reply) or
  put the call on its own thread.
- A reply is optional. `MsgSend(..., 0, 0)` (null reply buffer, size 0) with a server that replies with
  zero bytes is a valid "acknowledge receipt" call.
- Failure to `ConnectAttach` is the normal "service not running" case. Design for it — it is how you
  detect a dead sensor daemon at startup instead of hanging.

---

## 4. Threads, priority, and why this is not pthreads-on-Linux

QNX is a priority-driven, preemptive RTOS with priority inheritance on message passing. Concretely, from
the code above:

- Servers run at the priority of their client for the duration of a message exchange
  (`SIGEV_PULSE_PRIO_INHERIT`, and message-passing inheritance by default). This is why a priority
  inversion in a QNX design usually means *you broke the message path*, not that you need a mutex
  protocol.
- A CPU-bound thread at priority 10 will starve priority 9 forever. There is no CFS fairness to save
  you. `on -p 20 dhcpcd` in a boot script is a scheduling decision, not decoration.
- Give network and logging work a **lower** priority than rule evaluation, and let message passing
  carry the results up. That is the architecture claw-nx already states; the mechanism is
  `pthread_setschedparam` / `SchedSet` plus putting the blocking call in the low-priority thread.

A pattern that matches the repo's requirements:

```c
// rule thread: high priority, never blocks on I/O
struct sched_param p = { .sched_priority = 21 };
pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);

// telemetry thread: low priority, does all the blocking network work
struct sched_param q = { .sched_priority = 10 };
```

`SCHED_FIFO` vs `SCHED_RR` vs `SCHED_OTHER` behaves as POSIX says; on QNX the interesting difference
from Linux is that unprivileged threads can still matter because the scheduler is priority-first. Measure
with `pidin` (`pidin ar`, and the thread view) rather than assuming.

---

## 5. Camera: the real libcamapi sequence

From `InitCameraSink` in `qnx_defs.cc`, including the parts documentation usually omits.

```c
// Enumerate, then validate the caller's request rather than trusting it.
camera_get_supported_cameras(0, &num_units, NULL);          // size query
camera_get_supported_cameras(num_units, &num_units, units); // fill

// A unit can be invalid, or a value the image doesn't have. Fall back explicitly.
cam_ret = camera_open(ci.unit,
                      CAMERA_MODE_RO | CAMERA_MODE_ROLL | CAMERA_MODE_PWRITE,
                      &ci.handle);
```

The three mode flags are `RO` (read/write configuration), `ROLL` (read the imaging datapath, i.e. the
frame stream) and `PWRITE` (access the camera roll). Opening does **not** start streaming.

```c
// Read the format the *image configuration* chose, and refuse what you cannot convert.
camera_get_vf_property(ci.handle, CAMERA_IMGPROP_FORMAT, &frametype);

// We present the frames ourselves; without this the camera creates its own window.
camera_set_vf_property(ci.handle, CAMERA_IMGPROP_CREATEWINDOW, false);

// Framerate/size are *suggestions*: a unit backed by a video file cannot honour them,
// so failures here are tolerated and the actual value is read back.
ci.framerate = 30.0;
if (camera_set_vf_property(ci.handle, CAMERA_IMGPROP_FRAMERATE, ci.framerate) != CAMERA_EOK)
    camera_get_vf_property(ci.handle, CAMERA_IMGPROP_FRAMERATE, &ci.framerate);
camera_set_vf_property(ci.handle, CAMERA_IMGPROP_WIDTH, 640);
camera_set_vf_property(ci.handle, CAMERA_IMGPROP_HEIGHT, 480);

camera_start_viewfinder(ci.handle, CameraViewfinderCallback, CameraStatusCallback, &ci);
```

The callback runs on the camera's thread. The conversion table below is the useful part — it is the
complete set the MediaPipe port handles, and each branch is four lines:

| `camera_frametype_t` | Buffer layout | Conversion |
| --- | --- | --- |
| `CAMERA_FRAMETYPE_NV12` | Y plane + interleaved UV at `uv_offset` | `cvtColorTwoPlane(y, uv, out, COLOR_YUV2RGB_NV12)` |
| `CAMERA_FRAMETYPE_YCBYCR` | packed YUY2 | `cvtColor(..., COLOR_YUV2RGB_YUY2)` |
| `CAMERA_FRAMETYPE_CBYCRY` | packed UYVY | `cvtColor(..., COLOR_YUV2RGB_UYVY)` |
| `CAMERA_FRAMETYPE_RGB888` | 3 bytes/px | wrap, no conversion |
| `CAMERA_FRAMETYPE_RGB8888` | ARGB | `mixChannels` reorder → `COLOR_RGBA2RGB` |
| `CAMERA_FRAMETYPE_BGR8888` | BGRA | `cvtColor(..., COLOR_BGRA2RGB)` |

The NV12 branch, which is what the Pi's IMX708 produces:

```c
cv::Mat y (fd.nv12.height,     fd.nv12.width,     CV_8UC1, framebuf,                   fd.nv12.stride);
cv::Mat uv(fd.nv12.height / 2, fd.nv12.width / 2, CV_8UC2, framebuf + fd.nv12.uv_offset, fd.nv12.uv_stride);
cv::cvtColorTwoPlane(y, uv, frame, cv::COLOR_YUV2RGB_NV12);
```

Two details that cause real bugs: **the UV plane is half-size in both dimensions** (hence the `/ 2`,
including on the `cv::Mat` dimensions), and **stride is not width** — you must pass `stride` as the
`cv::Mat` step or every frame shears progressively.

Hand-off to the consumer thread, with the reason in the comment:

```c
{
    std::lock_guard<std::mutex> g(ci.data_m);
    ci.data = frame.clone();     // deep copy: viewfinder will overwrite framebuf
    ci.data_ready = true;
}
ci.data_cv.notify_one();          // do NOT wait for the consumer here
```

Blocking the viewfinder callback on inference is the classic frame-drop bug: the driver cannot return
the buffer, so you lose frames *and* add latency. Clone, notify, return.

## 6. Screen + EGL: presenting a frame

`InitScreenWindow` → `InitGLContext` → `GLShowMat`, condensed. This is the path to copy for anything
that wants GPU presentation without a toolkit.

```c
// window: allocate, then read the size the compositor gave you, then declare GLES usage
screen_create_context(&si.context, 0);
screen_create_event(&si.event);
screen_create_window(&si.window, si.context);
screen_get_window_property_iv(si.window, SCREEN_PROPERTY_SIZE, si.size);

usage  = SCREEN_USAGE_OPENGL_ES2 | SCREEN_USAGE_OPENGL_ES3;
format = SCREEN_FORMAT_RGBA8888;
screen_set_window_property_iv(si.window, SCREEN_PROPERTY_USAGE,  &usage);
screen_set_window_property_iv(si.window, SCREEN_PROPERTY_FORMAT, &format);

// EGL: choose a config, make a context, wrap the Screen window as a native window
gli.display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
eglInitialize(gli.display, NULL, NULL);
eglChooseConfig(gli.display, config_attrib_list, configs, n, &num_configs);  // config: EGL_WINDOW_BIT,
                                                                             // EGL_OPENGL_ES3_BIT_KHR, 8/8/8/8
gli.context = eglCreateContext(gli.display, gli.config, EGL_NO_CONTEXT, context_attrib_list);
gli.surface = eglCreateWindowSurface(gli.display, gli.config,
                                    (EGLNativeWindowType)si.window, surface_attrib_list);
eglMakeCurrent(gli.display, gli.surface, gli.surface, gli.context);
```

The `(EGLNativeWindowType)si.window` cast is the whole trick: **a Screen window is EGL's native window
type on QNX.** No X11, no Wayland, no `wl_surface`.

The blit, per frame:

```c
cv::flip(output, tmp_frame, 0);          // GL origin is bottom-left; flip vertically

if (tmp_frame.step == cv::Mat::AUTO_STEP) {
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, tmp_frame.cols, tmp_frame.rows, 0,
                 GL_RGB, GL_UNSIGNED_BYTE, tmp_frame.data);
} else {
    glPixelStorei(GL_UNPACK_ALIGNMENT, (tmp_frame.step & 3) ? 1 : 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, tmp_frame.step / 3);   // stride in *pixels*
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, tmp_frame.cols, tmp_frame.rows, 0,
                 GL_RGB, GL_UNSIGNED_BYTE, tmp_frame.data);
}
glBlitFramebuffer(0, 0, tmp_frame.cols, tmp_frame.rows,
                  0, 0, window_width, window_height,
                  GL_COLOR_BUFFER_BIT, GL_LINEAR);
eglSwapBuffers(gli.display, gli.surface);

glPixelStorei(GL_UNPACK_ALIGNMENT, 4);   // reset: these are global GL state
glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
```

Input, without a toolkit:

```c
screen_get_event(si.context, si.event, timeout);                       // wait up to timeout
screen_get_event_property_iv(si.event, SCREEN_PROPERTY_TYPE, &type);
if (type == SCREEN_EVENT_KEYBOARD &&
    screen_get_event_property_iv(si.event, SCREEN_PROPERTY_FLAGS, &val) == 0 &&
    (val & SCREEN_FLAG_KEY_DOWN)) { /* key press */ }
```

Note the two different flips in a camera app: **horizontal** flip after capture (a viewfinder image is
mirrored), **vertical** flip before GL upload. Getting one and not the other produces a picture that is
upside-down *and* mirrored, which reads as "the camera is broken".

---

## 7. What a QNX patch actually contains

Six real hunks, from shipping ports. These are the shapes you will write; recognising them is most of
the skill.

**1. A header that moved.** `PATH_MAX` is in `<limits.h>` on QNX, not `<sys/syslimits.h>`:

```diff
 #elif defined(_AIX)
 #include <sys/limits.h>
+#elif defined(__QNX__)
+#include <limits.h> // QNX defines PATH_MAX in <limits.h>, not <sys/syslimits.h>
 #else
 #include <sys/syslimits.h>
 #endif
```

**2. Add `__QNX__` to an existing platform list** rather than inventing a new branch:

```diff
 #if defined(__linux__) || defined(__FreeBSD__) || defined(_AIX) || \
-        defined(__OpenBSD__) || defined(__NetBSD__)
+        defined(__OpenBSD__) || defined(__NetBSD__) || defined(__QNX__) // QNX has HOME
```

**3. A CMake CPU probe that QNX cannot answer.** All three CMake processor variables come back
`unknown`/empty; `uname -m` returns `x86pc`:

```cmake
elseif (CMAKE_SYSTEM_NAME MATCHES "QNX")
    execute_process(COMMAND uname -m
                    OUTPUT_VARIABLE GGML_QNX_UNAME_PROCESSOR
                    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    string(TOLOWER "${GGML_QNX_UNAME_PROCESSOR}" GGML_QNX_UNAME_PROCESSOR)
    if (GGML_QNX_UNAME_PROCESSOR MATCHES "^(x86_64|x86pc|i686|amd64)")
        set(GGML_SYSTEM_ARCH "x86" PARENT_SCOPE)
    endif()
```

**4. Memory query via the memory manager**, because `sysconf(_SC_PHYS_PAGES)` returns `-1`:

```c
mem_info_t msg;
msg.i.type = _MEM_INFO; msg.i.zero = 0; msg.i.flags = 0; msg.i.fd = NOFD;
if (MsgSend(MEMMGR_COID, &msg.i, sizeof(msg.i), &msg.o, sizeof(msg.o)) == 0) {
    *total = (size_t) msg.o.info.__posix_tmi_total;
    *free  = (size_t) msg.o.info.posix_tmi_length;
}
```

That is real message passing to a real service, and the shortest illustration of "the kernel isn't
where you think it is".

**5. Sockets are a library.** Qt-ish CMake:

```cmake
if (CMAKE_SYSTEM_NAME MATCHES "QNX")
    target_link_libraries(${TARGET} PRIVATE socket)   # -lsocket, not libc
endif()
```

**6. Turn off what cannot work yet.** gtk4's port disables Vulkan in `meson_options.txt`, and its
`qnx-screen-gdkglcontext.c` patch reads the backbuffer with `glReadPixels` at `end_frame` — a workaround
for QNX Screen composition, with the format check kept as a guard rather than assumed. Not elegant; it
is what shipping looks like.

---

## 8. Platform facts that decide whether your port compiles

Attributed to `qnx-platform-facts`, which requires command output before an entry is added.

| Fact | Consequence |
| --- | --- |
| Sockets in `libsocket`, regex in `libregex` | Undefined references until `-lsocket` / `-lregex`. Autotools with `AC_SEARCH_LIBS(socket)` links it itself — check before "fixing" |
| Default stack is far smaller than Linux's 8 MB | Big VLAs and large stack buffers segfault. Set stack explicitly (`-Wl,-z,stack-size=...` per project convention); `ulimit -s` reports `unlimited` and proves nothing |
| QNX headers need C99 | `-std=c90` dies with `unknown type name 'inline'` in `stdlib.h`. Prefer `-DCMAKE_C_STANDARD=99` over a patch |
| `open()` on a directory needs `O_DIRECTORY` | Directory-walking code misbehaves without it |
| `fork` exists, `spawn` is preferred | Spawn does not copy the address space; code relying on COW-after-fork needs rework, not a symbol swap |
| No `epoll`/`eventfd`/`timerfd`/`signalfd` | Use `poll`/`ionotify`, `MsgSendPulse`, `timer_create`+`SIGEV_PULSE`; shims exist (`qnx-ports/epoll` is one) |
| `inotify` → `devctl` + resmgr | Watch directories through a resource manager |
| `__QNX__` defined; `__unix__` also defined | Gate with `__QNX__`, not absence of `__linux__` |
| `_QNX_SOURCE` exposes QNX extensions | Missing type or function? Check feature-test macros before concluding absence |
| A `//` comment on its own line inside a backslash-continued `#if` breaks the build | Put it inline on the last `defined()` line |

---

## 9. APKBUILD anatomy, from `extra/llama.cpp`

```bash
# Alpine-Contributor: <original>      # provenance kept, renamed
# Alpine-Maintainer: <original>
# Maintainer: <QNX maintainer>
pkgname=llama.cpp
pkgver=0.0.9006
pkgrel=1
arch="all"
depends="$pkgname-libs=$pkgver-r$pkgrel libc++"
makedepends="cmake jq libc++-dev ninja openblas-dev openssl-dev qnx-io-sock-dev qnx-vulkan shaderc ..."
subpackages="$pkgname-vulkan $pkgname-dev $pkgname-libs $pkgname-extras llama-server:server"

# Private library directory, not /usr/lib
ldpath="/usr/lib/$pkgname"
sonameprefix="$pkgname:"
somask="libggml-base.so.0 libggml.so.0 libllama.so.0 ..."   # no bogus public provides

build() {
    export CFLAGS="$CFLAGS -Qunused-arguments"     # clang + default hardening flags
    export CXXFLAGS="$CXXFLAGS -Qunused-arguments"
    cmake -B build -G Ninja -Wno-dev \
        -DCMAKE_SUPPRESS_REGENERATION=ON \         # Ninja exits after CMake's glob re-check on QNX
        -DGGML_LTO=OFF -DGGML_NATIVE=OFF \
        -DGGML_BACKEND_DL=ON -DGGML_VULKAN=ON ...
    cmake --build build -- -j1                     # glslc silently exits 0 with no output in parallel
}

check() {
    local skip="test-arg-parser|test-backend-ops|test-state-restore-fragmented|..."
    ctest --test-dir build -E "$skip"              # skips are named and justified, not blanket-disabled
}

package() {
    DESTDIR="$pkgdir" cmake --install build
    # QNX fakeroot cannot chown
    install -dm 755 -o llama-server -g llama-server "$pkgdir/var/lib/llama-server" 2>/dev/null || \
        install -dm 755 "$pkgdir/var/lib/llama-server"
    find "$pkgdir/usr/bin/" -name "test-*" -exec rm {} \;
    rm "$pkgdir/usr/bin/convert_hf_to_gguf.py"      # needs a Python ML stack QNX doesn't package
}

libs()   { depends="libc++ libcrypto3 libssl3 openblas openmp"; amove usr/lib/llama.cpp; }
vulkan() { install_if="$pkgname-libs=... qnx-vulkan"; amove usr/lib/llama.cpp/libggml-vulkan.so; }
```

Lessons folded into that file, each of which cost someone a day:

- Libraries that are not public link targets need `somask` + `sonameprefix`, or `apk` advertises sonames
  nobody should link against.
- `-j1` for shader compilation is not superstition: the tool exits 0 and produces nothing under
  parallelism.
- `install_if` is how a subpackage auto-installs only when the GPU stack is present — no runtime probing.
- Skips in `check()` are enumerated with reasons. A blanket `options="!check"` (as gtk4 uses) is a
  different, blunter statement.

---

## 10. A service skeleton for claw-nx

Assembled from the two reference implementations. **Not yet compiled** — the value is the call order and
the ownership story, and it should be built and profiled on the target before anything depends on it.

```c
/* claw-nx local rule service: /dev/clawx */
#define CLAWX_DEADLINE_MS 15000

typedef struct {
    uint32_t event_id;      /* monotonic, assigned on raise      */
    uint32_t revision;
    uint64_t deadline_ns;   /* CLOCK_MONOTONIC                    */
    int      acked;
} clawx_state_t;

/* pulse codes */
enum { PULSE_DEADLINE = _PULSE_CODE_MINAVAIL, PULSE_SENSOR, PULSE_ACK, PULSE_QUIT };

static void on_deadline(message_context_t *ctp, int code, unsigned flags, void *h) {
    clawx_state_t *st = h;
    if (ctp->msg->pulse.value.sival_int != st->event_id) return;  /* stale pulse: ignore */
    if (st->acked) return;
    /* escalate: queue to the outbox thread, never block here */
}

/* sensor thread (low priority): blocking HTTP/UDP read, then */
MsgSendPulse(rule_coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_SENSOR, reading);
```

Design rules encoded there, which are the ones that will actually decide whether the demo holds up:

1. **Pulses carry identity, not just a type.** `sival_int` = event id lets a late timer be recognised
   and dropped rather than escalating a dead alert.
2. **The rule thread never touches the network or the disk.** It receives pulses, updates state, arms
   timers, and hands work to a lower-priority outbox thread.
3. **One-shot `CLOCK_MONOTONIC` timers, cancelled on acknowledgment.** Monotonic, because wall-clock
   jumps must not move a deadline.
4. **State that must survive a reboot goes through a qnx6 partition**, with the outbox bounded and its
   overflow policy explicit.

---

## 11. Rules for writing QNX code

- Prove the API exists on *this* image: `grep -r <symbol> /usr/include`, then compile.
- Prefer message passing to shared memory for anything crossing a process boundary; it carries priority
  inheritance for free.
- Never block a callback thread that a driver owns (camera viewfinder, Screen event pump). Copy and
  hand off.
- Bound every wait. Every blocking call needs a timeout or a pulse-timer, or one dead peer hangs your
  service.
- Log with `slog2` and a buffer per subsystem; correlate with event ids, not timestamps.
- One `#ifdef __QNX__` per platform decision, placed where the file already decides.
- When a Linux habit fails, check [`qnx-platform-facts`](https://github.com/qnx/qnx-agent-skills/blob/main/skills/qnx-platform-facts/SKILL.md)
  before inventing a workaround — the wall is usually documented with the fix.

---

## 12. Reading list, in the order I would follow it

| Path | What you get |
| --- | --- |
| `qnx-ports/mediapipe:mediapipe/examples/qnx/qnx_defs.cc` | Camera + Screen/EGL, complete, 705 lines — read this first if you touch sensors or video |
| `qnx-ports/epoll:epoll-mgr.c` | A real resource manager: channels, pulses, timers, `_IO_NOTIFY`, waiter lifecycle |
| `qnx-ports/aports:extra/llama.cpp/{APKBUILD,000[234]-*.patch}` | A complete modern QNX port: subpackages, patches, check skips |
| `qnx-ports/aports:extra/gtk4/qnx-screen-*.patch` | Screen integration in a large toolkit, warts included |
| `qnx/qnx-agent-skills:skills/qnx-platform-facts/SKILL.md` | The distilled "why did that fail on QNX" list |
| `qnx-ports/build-files:ports/weston/backends/qnx-screen/` | A Screen event monitor using `MsgSendPulse` — the toolkit-free event loop |
| `/usr/include/camera/`, `/usr/include/screen/` on the target | The headers are the most current documentation for these APIs |

The pack is adopted as tracked work in **`claw-nx-pxl.24`** (install, verify discovery, record target in `TARGET.md`).
That bead also carries the universal rules that bind every QNX implementation bead in this repo.
