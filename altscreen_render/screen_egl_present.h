/*
 * Copyright (c) 2026 LuKa (@LuKa_dev)
 */

#ifndef ALTSCREEN_SCREEN_EGL_PRESENT_H
#define ALTSCREEN_SCREEN_EGL_PRESENT_H

typedef struct screen_egl_present screen_egl_present_t;

/* Create the managed RGBA8888 cluster output immediately, before an RTSP/OMX
 * session exists. The PRISM waiting loader is removed: nothing is posted until
 * the first decoded picture; decoder-native Qualcomm 32m sources are attached
 * later. */
screen_egl_present_t *screen_egl_present_create_output(int width, int height,
                                                       volatile int *view_area_mode,
                                                       volatile int *layout_style);

/* Allocate decoder-native Qualcomm 32m Screen WINDOW buffers and import them as
 * external EGLImages without replacing the existing RGBA output window. */
int screen_egl_present_attach_sources(screen_egl_present_t *p,
                                      unsigned int source_count);

/* Loader lifecycle retained for sink plumbing: start is a success no-op (the
 * PRISM waiting step is removed; it posts nothing and starts no thread), stop
 * and the hold helpers degrade to inert early-returns. */
int  screen_egl_present_start_loader(screen_egl_present_t *p);
void screen_egl_present_stop_loader(screen_egl_present_t *p);
/* Always 0 since the PRISM removal; kept for the sink's recycle gate. */
int screen_egl_present_transition_active(screen_egl_present_t *p);
/* Inert since the PRISM removal (no loader thread to pace). */
void screen_egl_present_set_stream_pending(screen_egl_present_t *p, int pending);
/* Always 0 since the PRISM removal: no minimum loader display window exists. */
long screen_egl_present_loader_hold_remaining_ms(screen_egl_present_t *p);

void *screen_egl_present_source_pointer(screen_egl_present_t *p,
                                        unsigned int index);
unsigned int screen_egl_present_source_capacity(screen_egl_present_t *p,
                                                 unsigned int index);

/* Draw decoded 32m buffers directly through
 * the Adreno external-image sampler into
 * the RGBA cluster window.  The call completes GPU reads before returning, so
 * the presentation worker may safely recycle that exact OMX output buffer.
 * Never call from the decoder callback; queue its source index to the worker. */
int screen_egl_present_frame(screen_egl_present_t *p,
                             unsigned int source_index,
                             unsigned int filled_len);
/* Called after the presentation worker has stopped, before the next session. */
void screen_egl_present_reset_timing(screen_egl_present_t *p);

/* Recreate only the managed RGBA8888 plane-99 window and its EGLSurface.
 * Decoder-native WINDOW buffers, pixmap aliases, EGLImages, textures and OMX
 * pointers remain intact.  Must be called by the server thread, never from an
 * OMX callback. */
int screen_egl_present_recover_output(screen_egl_present_t *p);

void screen_egl_present_destroy(screen_egl_present_t *p);

#endif /* ALTSCREEN_SCREEN_EGL_PRESENT_H */
