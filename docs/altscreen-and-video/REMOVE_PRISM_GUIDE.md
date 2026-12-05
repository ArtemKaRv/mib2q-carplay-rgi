# Runbook: Removing PRISM Waiting Loader & Watermark

This is a step-by-step mechanical guide for removing the PRISM waiting animation, Apple-flight transition, and signature watermark from `altscreen_render` (e.g. after rebasing on or merging from upstream).

## Goal

- Spend **zero time and zero GPU/VRAM resources** on the PRISM waiting screen or watermark.
- Go directly from the stock Virtual Cockpit display to live decoded CarPlay video on plane 99 as soon as the first decoded frame is ready.
- Keep the public C API (`screen_egl_present.h`) signatures intact so callers and teardown paths stay minimal and clean.

## Do NOT Touch

- Do **not** modify `java_patch/**` — Java already stays on the stock display until `ALTEVT_VIDEO_ON` as long as `altscreen_render` does not report `LOADER_READY`.
- Do **not** remove `altscreen_render/loader/loader_layout.h` — `sink_omx_qnx.c` still includes it for `LOADER_STYLE_CLASSIC` / `LOADER_STYLE_SPORT`.
- Do **not** change function signatures in `altscreen_render/screen_egl_present.h`.

---

## Step 1: `altscreen_render/screen_egl_present.c`

### 1.1 Remove PRISM `#include`s

Delete these 4 lines from the top of `altscreen_render/screen_egl_present.c`:

```c
#include "loader/prism_baked.h"
#include "loader/prism_waiting.h"
#include "loader/prism_transition.h"
#include "loader/loader_layout.h"
```

### 1.2 Remove unused fields from `struct screen_egl_present`

Delete all PRISM shader/texture/FBO/layout fields:
- `transition_program`, `transition_art`, `transition_fbo`
- `transition_pos`, `transition_uv`, `transition_camera`, `transition_mix`, `transition_art_rect`
- `art_rect[4]`
- `transition_video`, `transition_art_sampler`, `transition_material`
- `transition_started_ns`, `loader_elapsed_ms`, `transition_work_ns`, `transition_max_ns`, `transition_frames`
- `transition_layout`
- `loader_program`, `loader_attr_pos`, `loader_u_ires`, `loader_u_itime`, `loader_u_content`, `loader_u_sigrect`, `loader_u_raster`, `loader_u_logo`, `loader_u_sig`
- `logo_texture`, `sig_texture`
- `loader_frames`, `loader_failures`, `loader_first_logged`
- `loader_view_area_mode`, `loader_layout_style`

**Keep** these fields (used by the retained no-op lifecycle/hold API and unit test):

```c
    int transition_pending, transition_active;

    pthread_t loader_thread;
    volatile int loader_thread_started;
    volatile int loader_stop;
    volatile int loader_exited;
    volatile uint64_t loader_hold_until_ns;
    int loader_stream_pending;
```

### 1.3 Delete dead PRISM helper functions

Delete these `static` functions completely:
- `ep_make_loader_program()`
- `ep_make_transition()`
- `ep_upload_rgba()`
- `ep_upload_png()`
- `ep_make_loader_textures()`
- `ep_loader_should_stop()`
- `ep_draw_waiting()`
- `ep_loader_frame()`
- `ep_loader_thread_main()`
- `#define EP_PRISM_VISIBLE_MS ...`

### 1.4 Clean up `ep_init_egl()`

Remove `t_prism`, `t_art` and all calls to `ep_make_loader_program`, `ep_make_loader_textures`, and `ep_make_transition`. Keep only `ep_make_program(p)`:

```c
    uint64_t t_begin = ep_monotonic_ns(), t_egl, t_yuv;
    ...
    t_egl = ep_monotonic_ns();
    if (ep_make_program(p) != 0) return -1;
    t_yuv = ep_monotonic_ns();
    fprintf(stderr,
            "altscreen_render[egl]: startup egl=%llu yuv=%llu ms\n",
            (unsigned long long)((t_egl - t_begin) / 1000000ULL),
            (unsigned long long)((t_yuv - t_egl) / 1000000ULL));
```

### 1.5 Silence unused parameters in `screen_egl_present_create_output()`

Replace assignments to `p->loader_view_area_mode` / `p->loader_layout_style` with:

```c
    (void)view_area_mode;
    (void)layout_style;
```

### 1.6 Make `screen_egl_present_start_loader()` a no-op

Replace the entire body of `screen_egl_present_start_loader()` with:

```c
int screen_egl_present_start_loader(screen_egl_present_t *p) {
    if (!p || !p->gl_lock_initialized) return -1;
    pthread_mutex_lock(&p->gl_lock);
    p->transition_pending = 0;
    p->transition_active = 0;
    p->loader_stop = 0;
    p->loader_exited = 1; /* no loader thread will ever run */
    p->loader_thread_started = 0;
    pthread_mutex_unlock(&p->gl_lock);
    return 0;
}
```

### 1.7 Remove Apple-flight transition from `screen_egl_present_frame()`

1. Delete the `if (p->transition_pending) { ... }` block and the `if (p->transition_active && ... >= PRISM_TRANSITION_MS...) { ... }` block.
2. Replace `if (p->transition_active) { ... } else { glUseProgram(p->program); glUniform1i(p->uniform_tex, 0); }` with:
   ```c
   glUseProgram(p->program);
   glUniform1i(p->uniform_tex, 0);
   ```
3. Near the end of `screen_egl_present_frame()`, delete the unreachable `if (p->transition_active) { ... }` timing block.

### 1.8 Clean up `screen_egl_present_destroy()`

Delete the `glDeleteFramebuffers` / `glDeleteTextures` / `glDeleteProgram` calls for:
- `p->transition_fbo`
- `p->transition_art`
- `p->transition_program`
- `p->logo_texture`
- `p->sig_texture`
- `p->loader_program`

Keep `if (p->program) glDeleteProgram(p->program);`.

---

## Step 2: `altscreen_render/sink_omx_qnx.c` (CRITICAL)

In `_StartLoader(ScreenSink *me)`, set `me->loaderReady = 0;` instead of `me->loaderReady = rc == 0;`:

```c
/* The PRISM waiting step is removed: screen_egl_present_start_loader is a
 * no-op that posts nothing to plane 99. Do NOT publish loaderReady here —
 * otherwise Java (AltScreenModule) would switch the Virtual Cockpit to plane 99
 * before the first decoded video frame exists (exposing an unswapped surface on
 * cold start or a stale frame from the previous session on reconnect). The
 * cluster stays on the stock display until ALTEVT_VIDEO_ON fires on the first
 * real decoded frame. */
static int _StartLoader(ScreenSink *me) {
    int rc = screen_egl_present_start_loader(me->present);
    pthread_mutex_lock(&me->lock);
    me->loaderReady = 0;
    pthread_mutex_unlock(&me->lock);
    return rc;
}
```

---

## Step 3: Build files (`Makefile` & `build_renderers.sh`)

1. In `altscreen_render/Makefile`:
   - Remove `loader/prism.c` from `SINK`.
   - Remove `loader/prism_baked.h loader/prism.h loader/prism_waiting.h loader/prism_transition.h` from the `$(TARGET):` dependency list (keep `loader/loader_layout.h`).
2. In `scripts/build_renderers.sh`:
   - Remove `loader/prism.c` from `AS_SRCS`:
     ```sh
     AS_SRCS="main.c frame_io.c altctl.c sink_omx_qnx.c screen_egl_present.c ../common/cluster_surface.c"
     ```

---

## Step 4: Blank out the PNG assets & re-bake `prism_baked.h` (defense-in-depth)

Even though `prism_baked.h` is no longer compiled into `altscreen_render`, zeroing the PNGs guarantees no watermark or logo pixels remain in the repo assets:

```bash
python3 -c '
import struct, zlib
def blank_png(w, h):
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    raw = b"".join(b"\x00" + b"\x00" * (w * 4) for _ in range(h))
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9))
            + chunk(b"IEND", b""))
open("altscreen_render/loader/logo_material.png", "wb").write(blank_png(512, 512))
open("altscreen_render/loader/sig_prism_soft.png", "wb").write(blank_png(122, 18))
'
python3 tools/loader_preview/bake_prism.py
```

---

## Step 5: `tests/altscreen_present_test.c`

Update the host unit test (compiled with `-Wall -Wextra -Werror`):

1. Remove `loader_posts`, `framebuffer`, `cache_draws`, `first_loader_time`, `wait_for_loader()`.
2. Remove unused GL stubs: `glBindFramebuffer`, `glUniform1f`, `glUniform2f`, `glUniform4fv`, `glClearColor`, `glClear`, `glDisableVertexAttribArray`.
3. In `glViewport`, assert only `w == 1440 && h == 542` (remove `PRISM_CACHE_WIDTH`/`PRISM_CACHE_HEIGHT`).
4. In `eglSwapBuffers` and `glDrawArrays`, assert `active_program == 22` directly (remove `11` and `33` branches).
5. In `main()`:
   - Remove assignments to deleted fields (`loader_program`, `loader_u_itime`, `logo_texture`, `sig_texture`, `transition_program`, `transition_fbo`).
   - Assert after `screen_egl_present_start_loader(&presenter)` that `video_posts == 0 && draws == 0 && !presenter.loader_thread_started && presenter.loader_exited && !presenter.transition_pending`.
   - Replace the Apple-flight loop with `assert(!screen_egl_present_transition_active(&presenter));`.

---

## Step 6: Documentation (`screen_egl_present.h` & `CLUSTER_LOADER.md`)

1. Update doc comments in `altscreen_render/screen_egl_present.h` to note that `start_loader` is a no-op and `transition_active` / `loader_hold_remaining_ms` always return `0`.
2. Add a banner at the top of `docs/altscreen-and-video/CLUSTER_LOADER.md` noting that PRISM waiting, shader/texture init, Apple-flight transition, and `LOADER_READY` are removed in this tree.

---

## Common Mistakes to Avoid

| Mistake | Why it breaks | Fix |
|---|---|---|
| Leaving `me->loaderReady = rc == 0` in `sink_omx_qnx.c` | Java switches Virtual Cockpit to plane 99 before any frame is swapped (blank buffer on cold start, stale previous-session frame on reconnect) | Set `me->loaderReady = 0;` |
| Leaving `ep_make_loader_program()` / `ep_make_loader_textures()` / `ep_make_transition()` in `ep_init_egl()` | Wastes startup time & ~1 MB VRAM, still links `prism_baked.h` + `stb_image`, and a failure in dead code breaks video init | Delete all 3 calls and their helper functions |
| Deleting `loader/loader_layout.h` | Breaks `sink_omx_qnx.c` compilation (`LOADER_STYLE_CLASSIC` / `LOADER_STYLE_SPORT`) | Keep `loader/loader_layout.h` |
| Leaving unused variables (`cache_draws`) or unused params (`view_area_mode`, `layout_style`) | Fails `scripts/run_tests.sh` (`-Wall -Wextra -Werror`) | Remove dead test vars and cast `(void)view_area_mode; (void)layout_style;` |

---

## Verification Checklist

Run these commands after applying the changes:

```bash
# 1. Host unit test (strict warnings as errors)
cc -std=gnu99 -O1 -Wall -Wextra -Werror -Wno-unused-function \
   -ffunction-sections -fdata-sections \
   -Ialtscreen_render/hostcheck -Icommon \
   tests/altscreen_present_test.c -Wl,--gc-sections -lpthread -lm \
   -o /tmp/altscreen_present && /tmp/altscreen_present

# 2. QNX syntax check
make -C altscreen_render hostcheck

# 3. Verify no stale PRISM symbols remain in presenter or test
git grep -niE "prism|logo_texture|sig_texture|loader_program|transition_program|transition_fbo|transition_art" \
   -- altscreen_render/screen_egl_present.c tests/altscreen_present_test.c
# Expected: only comments/puts mentioning "PRISM" removal.

# 4. Verify QNX ARM cross-build (requires Docker)
bash scripts/build_renderers.sh
```
