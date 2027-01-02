# AudioGame module: the sound that gameplay asks for. Components, cues and music in the ECS, their systems, and the scene
# that turns them into voices of AudioCore. It is presentation, as Graphics is: nothing goes back to the simulation.
# See Skills/audio.md.

fling_add_module(AudioGame
	PUBLIC_DEPS
		AudioCore
		Engine
)
