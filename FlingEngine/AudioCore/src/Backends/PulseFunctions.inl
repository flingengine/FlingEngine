// The functions of libpulse.so.0 that PulseAudioDevice.cpp calls: FLING_PULSE(return type, name, arguments).
//
// Include this file once for each task, with FLING_PULSE defined. It has no include guard.

FLING_PULSE(pa_mainloop*, pa_mainloop_new, ())
FLING_PULSE(void, pa_mainloop_free, (pa_mainloop*))
FLING_PULSE(pa_mainloop_api*, pa_mainloop_get_api, (pa_mainloop*))
FLING_PULSE(int, pa_mainloop_prepare, (pa_mainloop*, int))
FLING_PULSE(int, pa_mainloop_poll, (pa_mainloop*))
FLING_PULSE(int, pa_mainloop_dispatch, (pa_mainloop*))
FLING_PULSE(pa_context*, pa_context_new, (pa_mainloop_api*, const char*))
FLING_PULSE(int, pa_context_connect, (pa_context*, const char*, int, const void*))
FLING_PULSE(int, pa_context_get_state, (const pa_context*))
FLING_PULSE(int, pa_context_errno, (const pa_context*))
FLING_PULSE(void, pa_context_disconnect, (pa_context*))
FLING_PULSE(void, pa_context_unref, (pa_context*))
FLING_PULSE(const char*, pa_strerror, (int))
FLING_PULSE(pa_stream*, pa_stream_new, (pa_context*, const char*, const pa_sample_spec*, const void*))
FLING_PULSE(int,
            pa_stream_connect_playback,
            (pa_stream*, const char*, const pa_buffer_attr*, int, const void*, pa_stream*))
FLING_PULSE(int, pa_stream_get_state, (const pa_stream*))
FLING_PULSE(size_t, pa_stream_writable_size, (const pa_stream*))
FLING_PULSE(int, pa_stream_write, (pa_stream*, const void*, size_t, void (*)(void*), int64, int))
FLING_PULSE(int, pa_stream_disconnect, (pa_stream*))
FLING_PULSE(void, pa_stream_unref, (pa_stream*))
