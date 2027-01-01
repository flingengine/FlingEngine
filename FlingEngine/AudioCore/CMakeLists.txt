# AudioCore module: the low level of the sound. Clips and their decoders, the mixer, the audio thread and its life, and
# the devices of each platform. It plays voices and knows no world, entity or component: that is AudioGame.
# See Skills/audio.md.

fling_add_module(AudioCore
	PUBLIC_DEPS
		Core
		Resources
	PRIVATE_LIBS
		FlingExt::dr_libs	# AudioDecoders.cpp: WAV and MP3
		FlingExt::stb	# AudioDecoders.cpp: Ogg Vorbis
)

if( WIN32 )
	# WASAPI: COM, and the multimedia class scheduler
	target_link_libraries( AudioCore PRIVATE ole32 avrt )
endif()
