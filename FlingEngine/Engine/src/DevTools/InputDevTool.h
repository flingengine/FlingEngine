#pragma once

#include "DevTools/DevTool.h"

#if WITH_DEV_TOOLS
#include "DevTools/DevCommands.h"
#include "FlingTypes.h"
#include "Input/InputDeviceTypes.h"
#include "Input/InputKey.h"

#include <map>
#include <memory>
#include <vector>

namespace Fling
{
    class InputMessageHandler;
    class VirtualInputDeviceInterface;
    class World;

    /**
     * Plays the game from a shell: press a key for some ticks, and move the mouse. The messages come from virtual
     * devices, so the game and a recording see them as they see real input.
     */
    class InputDevTool final : public DevTool
    {
    public:
        ~InputDevTool() override;

        void Register(DevTools& t_Tools) override;

        /** Releases the keys whose time is over. */
        void OnFrame() override;

    private:
        struct HeldKey
        {
            InputKey Key;
            InputDeviceId Device;
            DevReply Reply;
            uint64 FirstTick = 0;
            uint64 LastTick = 0;
        };

        void Press(const Json& t_Params, const DevReply& t_Reply);
        void MoveMouse(const Json& t_Params, const DevReply& t_Reply);

        /** False, with the answer sent, if the game cannot take input now. */
        bool IsReady(const DevReply& t_Reply);

        /** The virtual device of this type. Made when it is first used, so a game sees none that nobody uses. */
        InputDeviceId DeviceOf(InputDeviceType t_Type);

        World* m_World = nullptr;

        std::shared_ptr<VirtualInputDeviceInterface> m_Interface;
        InputInterfaceId m_InterfaceId;

        /** The handler that has m_Interface. */
        std::weak_ptr<InputMessageHandler> m_Handler;

        std::map<InputDeviceType, InputDeviceId> m_Devices;

        std::vector<HeldKey> m_Held;

        /** Where the virtual cursor is. */
        float m_MouseX = 0.0f;
        float m_MouseY = 0.0f;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
