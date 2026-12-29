// The functions of libasound.so.2 that AlsaAudioDevice.cpp calls: FLING_ALSA(return type, name, arguments).
//
// Include this file once for each task, with FLING_ALSA defined. It has no include guard.

FLING_ALSA(int, snd_pcm_open, (snd_pcm_t**, const char*, int, int))
FLING_ALSA(int, snd_pcm_set_params, (snd_pcm_t*, int, int, unsigned int, unsigned int, int, unsigned int))
FLING_ALSA(int, snd_pcm_wait, (snd_pcm_t*, int))
FLING_ALSA(long, snd_pcm_writei, (snd_pcm_t*, const void*, unsigned long))
FLING_ALSA(int, snd_pcm_recover, (snd_pcm_t*, int, int))
FLING_ALSA(int, snd_pcm_drop, (snd_pcm_t*))
FLING_ALSA(int, snd_pcm_close, (snd_pcm_t*))
FLING_ALSA(const char*, snd_strerror, (int))
FLING_ALSA(int, snd_lib_error_set_handler, (void (*)(const char*, int, const char*, int, const char*, ...)))
