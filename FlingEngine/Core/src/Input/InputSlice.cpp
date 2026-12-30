#include "Input/InputSlice.h"
#include "MathUtils.h"

#include <limits>

namespace Fling
{
    namespace
    {
        /** A sum that stops at the limits of int32: a replay file can hold any deltas. */
        int32 SumOf(const std::vector<InputMouseSample>& t_Samples, int32 InputMouseSample::*t_Delta)
        {
            int64 Sum = 0;
            for (const InputMouseSample& Sample : t_Samples)
            {
                Sum += Sample.*t_Delta;
            }
            return static_cast<int32>(
                Math::Clamp<int64>(Sum, std::numeric_limits<int32>::min(), std::numeric_limits<int32>::max()));
        }
    } // namespace

    int32 InputSlice::MouseDeltaX() const
    {
        return SumOf(MouseSamples, &InputMouseSample::DeltaX);
    }

    int32 InputSlice::MouseDeltaY() const
    {
        return SumOf(MouseSamples, &InputMouseSample::DeltaY);
    }

    uint32 InputSlice::PressCount(const InputKey t_Key) const
    {
        uint32 Count = 0;
        for (const InputKeyEvent& Event : KeyEvents)
        {
            if (Event.Down && Event.Key == t_Key)
            {
                ++Count;
            }
        }
        return Count;
    }

    void InputSlice::Append(const InputMessage& t_Message, const InputCapture t_Forced)
    {
        const InputCapture Capture = t_Message.Capture | t_Forced;
        if (t_Message.Type == InputMessageType::MouseMove)
        {
            if (!HasCapture(Capture, InputCapture::Mouse))
            {
                MouseSamples.push_back(InputMouseSample{t_Message.Sequence, t_Message.DeltaX, t_Message.DeltaY});
            }
            return;
        }
        if (t_Message.Type != InputMessageType::KeyDown && t_Message.Type != InputMessageType::KeyUp)
        {
            return;
        }
        if (!IsKeyCaptured(Capture, t_Message.Key))
        {
            KeyEvents.push_back(
                InputKeyEvent{t_Message.Sequence, t_Message.Key, t_Message.Type == InputMessageType::KeyDown});
        }
    }

    void InputSlice::Clear()
    {
        Cut = InputCut{};
        MouseSamples.clear();
        KeyEvents.clear();
        Overran = false;
    }
} // namespace Fling
