#pragma once

#include "FlingTypes.h"
#include "Input/InputCut.h"
#include "Input/InputMessageProcessor.h"
#include "Input/InputRecording.h"
#include "SimRate.h"
#include "Strings/String.h"
#include "Threading/ThreadQueue.h"

#include <atomic>
#include <memory>
#include <optional>
#include <vector>

// Not in shipping builds (see WITH_INPUT_RECORDING in Core/CMakeLists.txt)
#if WITH_INPUT_RECORDING
namespace Fling
{
    class InputMessageHandler;

    enum class InputRecorderState : uint8
    {
        Idle,

        /** Waiting for the start delay to end. */
        Countdown,

        Recording,
    };

    /**
     * Records the input message stream to a file. It is one more consumer of the
     * message queue, with its own InputMessageProcessor, so it does not change what
     * other consumers see.
     *
     * When recording starts, every key that is held then is written as a KeyDown at
     * time 0, and the UI capture as a CaptureChanged (also when nothing is captured), so
     * a replay starts from the same capture. Connect and disconnect messages are not
     * written; the file header lists the devices.
     *
     * Threads: Input::Poll updates it, so it belongs to the writer lane of the input
     * queue. NoteTickCut and IsActive are thread safe, for the tick lane.
     */
    class InputRecorder
    {
    public:
        explicit InputRecorder(std::weak_ptr<InputMessageHandler> t_Handler) : m_Handler(std::move(t_Handler)) {}

        /**
         * Start a recording. A recording that is in progress is stopped and saved first.
         *
         * @param t_Path            The file to write. Relative paths are not changed here
         * @param t_StartDelay      Seconds to wait before recording starts
         * @param t_Duration        Seconds to record. 0 means "until Stop"
         */
        void Start(StringView t_Path, float t_StartDelay, float t_Duration);

        /**
         * Stop. During the countdown this cancels and writes nothing. During recording this
         * saves the file.
         *
         * @param t_TrimStopClick  True if a MouseLeft click stops the recording, for example
         *                         a UI button. The last MouseLeft press, and the mouse messages
         *                         after it, are not saved, so playback does not click that button
         * @return False if a save failed. GetLastError gives the reason
         */
        bool Stop(bool t_TrimStopClick = false);

        /**
         * Advance the countdown and the recording clock, and read new messages. Call this
         * once per frame, after the interfaces are polled. When the duration ends, the file
         * is saved.
         */
        void Update(float t_DeltaSeconds);

        /**
         * Note the input cut of a tick that ran. Call it once for
         * each tick. While recording, the saved file then has a cut per tick
         * (InputRecording::TickCuts), so a replay gives each tick the same messages at any
         * frame rate. Thread safe: the tick lane calls it, and the recorder takes the cuts
         * at its next Update or Stop. A tick that runs at the same time as Start or Stop on
         * another thread may or may not be in the file.
         */
        void NoteTickCut(const InputCut& t_Cut);

        /**
         * Note a change to the world that was made before the tick whose cut was noted last, so a
         * replay makes it before the same tick (InputRecording::Edits). The tick lane calls it,
         * after NoteTickCut of that tick. Does nothing while not recording.
         *
         * @param t_Text The edit, as one line of JSON text
         */
        void NoteTickEdit(String t_Text);

        /**
         * The simulation rate of the ticks whose cuts NoteTickCut gets. The saved file stores it
         * with the cuts (InputRecording::TickCutRate) and as its "tickRate". Set it before Start:
         * while the recorder is active a change is refused (false, and a log line), because a
         * file stores one rate.
         */
        bool SetTickRate(uint32 t_Hz);

        uint32 GetTickRate() const { return m_TickRate; }

        InputRecorderState GetState() const { return m_State; }

        bool IsActive() const { return m_State != InputRecorderState::Idle; }

        /** Seconds left in the countdown. */
        float GetCountdownRemaining() const { return m_CountdownRemaining; }

        /** The start delay given to Start. */
        float GetCountdownTotal() const { return m_CountdownTotal; }

        /** Seconds since recording started. */
        float GetElapsed() const { return static_cast<float>(m_Elapsed); }

        /** The duration given to Start. 0 means "until Stop". */
        float GetDuration() const { return m_Duration; }

        /** The file that the current or the last recording writes to. */
        const String& GetPath() const { return m_Path; }

        /** The number of messages in the current recording. */
        size_t GetMessageCount() const { return m_Recording.Messages.size(); }

        /** The file of the last recording that was saved. Empty if none was saved. */
        const String& GetLastSavedPath() const { return m_LastSavedPath; }

        /** Increases by 1 for each saved recording, so UI can see that a new file exists. */
        uint32 GetSaveCount() const { return m_SaveCount; }

        /** The reason the last save failed. Empty if it did not fail. */
        const String& GetLastError() const { return m_LastError; }

        /** One line for each message that was recorded, and lines for start, stop and save. */
        InputEventLog& GetLog() { return m_Log; }

        const InputEventLog& GetLog() const { return m_Log; }

    private:
        void BeginRecording();

        bool FinishRecording();

        void ReadMessages();

        /** What the tick lane sends: the cut of a tick, or an edit of the tick whose cut came last. */
        struct TickNote
        {
            uint64 Cut = 0;

            /** Not empty: this is an edit, and Cut has no meaning. */
            String Edit;
        };

        /** Move the cuts and the edits that the tick lane sent into m_TickCutSequences and m_Recording. */
        void TakeTickCuts();

        /** Remove the last MouseLeft KeyDown and the mouse messages after it, if only mouse messages follow it. */
        void TrimStopClick();

        /** Add a message to the recording (and its device, the first time), and log it. */
        void AddMessage(const InputMessageHandler& t_Handler, InputMessage t_Message);

        std::weak_ptr<InputMessageHandler> m_Handler;

        std::optional<InputMessageProcessor> m_Processor;

        /** The queue sequence of each recorded message (0 for the held keys at the start). */
        std::vector<uint64> m_SourceSequences;

        /** The cut of each tick that ran while recording, as a queue sequence. */
        std::vector<uint64> m_TickCutSequences;

        /** True while recording: the tick lane sends its notes to m_TickCutInbox. */
        std::atomic<bool> m_TakesTickCuts{false};

        ThreadQueue<TickNote> m_TickCutInbox;

        InputRecording m_Recording;

        InputEventLog m_Log;

        String m_Path;

        String m_LastSavedPath;

        String m_LastError;

        /** Atomic so that IsActive is thread safe. Only the writer changes it. */
        std::atomic<InputRecorderState> m_State{InputRecorderState::Idle};

        float m_CountdownRemaining = 0.0f;

        float m_CountdownTotal = 0.0f;

        /**
         * The recording clock, moved by the delta time given to Update. A message gets the
         * clock time of the Update that reads it, the same clock that InputPlayback uses.
         */
        double m_Elapsed = 0.0;

        float m_Duration = 0.0f;

        uint32 m_SaveCount = 0;

        /** @see SetTickRate */
        uint32 m_TickRate = SimRate::DefaultHz;
    };
} // namespace Fling
#endif // WITH_INPUT_RECORDING
