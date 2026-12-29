# Audio module: the mixer, the audio thread, the platform devices, and the ECS side (emitters, music,
# one-shot cues). It is presentation, as Graphics is: nothing goes back to the simulation. Only
# Application links it. See Skills/audio.md.

fling_add_module(Audio
	PUBLIC_DEPS
		Core
		Resources
		Engine
)

if( WIN32 )
	# WASAPI: COM, and the multimedia class scheduler
	target_link_libraries( Audio PRIVATE ole32 avrt )
endif()
