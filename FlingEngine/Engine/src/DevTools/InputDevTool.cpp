#include "DevTools/DevTools.h"
#include "Input/Input.h"
#include "Input/InputMessageHandler.h"
#include "Input/VirtualInputDeviceInterface.h"
#include "InputDevTool.h"
#include "World.h"

#include <algorithm>
#include <cmath>
#include <utility>

#if WITH_DEV_TOOLS
namespace Fling
{
    namespace
    {
        /** A key can be held at most this long. A client waits for it. */
        constexpr uint64 MaxHoldTicks = 10'000;

        /** A mouse moves at most this many counts at once. */
        constexpr double MaxMouseMove = 100'000.0;

        InputDeviceType DeviceTypeOf(const InputKey t_Key)
        {
            if (t_Key.HasFlag(InputKeyFlags::Gamepad))
            {
                return InputDeviceType::Gamepad;
            }
            return t_Key.HasFlag(InputKeyFlags::Mouse) ? InputDeviceType::Mouse : InputDeviceType::Keyboard;
        }

        InputDeviceInfo DescribeDevice(const InputDeviceType t_Type)
        {
            InputDeviceInfo Info;
            Info.Type = t_Type;
            Info.DisplayName = String("Dev tool ") + ToString(t_Type);
            Info.HardwarePath = String("devtool:") + ToString(t_Type);
            switch (t_Type)
            {
            case InputDeviceType::Mouse:
                Info.Capabilities = InputDeviceCapabilities::MouseButtons | InputDeviceCapabilities::Pointer |
                                    InputDeviceCapabilities::RelativeMotion | InputDeviceCapabilities::Wheel;
                break;
            case InputDeviceType::Gamepad:
                Info.Capabilities = InputDeviceCapabilities::Buttons;
                break;
            default:
                Info.Capabilities = InputDeviceCapabilities::Keys;
                break;
            }
            return Info;
        }

        /** Two numbers of a parameter. Returns the error, or an empty text. */
        String ReadPair(const Json& t_Params, const StringView t_Name, double& t_OutX, double& t_OutY)
        {
            std::vector<double> Values;
            if (!t_Params.GetNumbers(t_Name, Values) || Values.size() != 2 ||
                !(std::abs(Values[0]) <= MaxMouseMove && std::abs(Values[1]) <= MaxMouseMove))
            {
                return "\"" + String(t_Name) + "\" must be 2 numbers x,y from -100000 to 100000, not " +
                       t_Params.Get(t_Name).DumpShort();
            }
            t_OutX = Values[0];
            t_OutY = Values[1];
            return {};
        }
    } // namespace

    InputDevTool::~InputDevTool()
    {
        if (const std::shared_ptr<InputMessageHandler> Handler = m_Handler.lock())
        {
            Handler->RemoveInterface(m_InterfaceId);
        }
    }

    bool InputDevTool::IsReady(const DevReply& t_Reply)
    {
        if (!Input::Get().IsInitialized())
        {
            t_Reply.Error(DevError::NotPossible, "the game has no input");
            return false;
        }
        if (m_World->IsPaused())
        {
            t_Reply.Error(DevError::NotPossible, "the game is paused, so no tick would see the input. Call resume");
            return false;
        }
        const std::shared_ptr<InputMessageHandler>& Handler = Input::Get().GetHandler();
        if (m_Handler.lock() != Handler)
        {
            m_Devices.clear();
            m_Held.clear();
            m_Interface = std::make_shared<VirtualInputDeviceInterface>("DevTool");
            m_InterfaceId = Handler->AddInterface(m_Interface);
            m_Handler = Handler;
        }
        return true;
    }

    InputDeviceId InputDevTool::DeviceOf(const InputDeviceType t_Type)
    {
        InputDeviceId& Device = m_Devices[t_Type];
        if (!Device.IsValid())
        {
            Device = m_Interface->CreateDevice(DescribeDevice(t_Type));
        }
        return Device;
    }

    void InputDevTool::Press(const Json& t_Params, const DevReply& t_Reply)
    {
        const String Name = t_Params.GetString("key");
        const InputKey Key = InputKey::FromName(Name);
        if (!Key.IsValid() || Key.HasFlag(InputKeyFlags::Axis))
        {
            t_Reply.Error(DevError::InvalidParams,
                          "there is no key '" + Name +
                              "'. Use a name such as W, Space, LeftShift, Up, MouseLeft or GamepadA "
                              "(Core/inc/Input/InputKeyList.inl)");
            return;
        }
        const uint64 Ticks = t_Params.GetUInt64("ticks", 1);
        if (Ticks == 0 || Ticks > MaxHoldTicks)
        {
            t_Reply.Error(DevError::InvalidParams, "\"ticks\" must be from 1 to " + std::to_string(MaxHoldTicks));
            return;
        }
        if (!IsReady(t_Reply))
        {
            return;
        }
        if (std::any_of(m_Held.begin(), m_Held.end(), [&](const HeldKey& t_Each) { return t_Each.Key == Key; }))
        {
            t_Reply.Error(DevError::NotPossible, Name + " is held already by another press");
            return;
        }
        InputMessage Down;
        Down.Type = InputMessageType::KeyDown;
        Down.Device = DeviceOf(DeviceTypeOf(Key));
        Down.Key = Key;
        m_Interface->Queue(Down);
        // One more: the tick that runs now can have its input already
        const uint64 Now = m_World->GetTickCount();
        m_Held.push_back(HeldKey{Key, Down.Device, t_Reply, Now, Now + Ticks + 1});
    }

    void InputDevTool::MoveMouse(const Json& t_Params, const DevReply& t_Reply)
    {
        if (!t_Params.Contains("move") && !t_Params.Contains("wheel"))
        {
            t_Reply.Error(DevError::InvalidParams, "mouse needs a \"move\" or a \"wheel\"");
            return;
        }
        double MoveX = 0.0;
        double MoveY = 0.0;
        double WheelX = 0.0;
        double WheelY = 0.0;
        String Error = t_Params.Contains("move") ? ReadPair(t_Params, "move", MoveX, MoveY) : String();
        if (Error.empty() && t_Params.Contains("wheel"))
        {
            Error = ReadPair(t_Params, "wheel", WheelX, WheelY);
        }
        if (!Error.empty())
        {
            t_Reply.Error(DevError::InvalidParams, Error);
            return;
        }
        if (!IsReady(t_Reply))
        {
            return;
        }
        const InputDeviceId Mouse = DeviceOf(InputDeviceType::Mouse);
        if (t_Params.Contains("move"))
        {
            InputMessage Move;
            Move.Type = InputMessageType::MouseMove;
            Move.Device = Mouse;
            Move.DeltaX = static_cast<int32>(std::lround(MoveX));
            Move.DeltaY = static_cast<int32>(std::lround(MoveY));
            m_MouseX += static_cast<float>(Move.DeltaX);
            m_MouseY += static_cast<float>(Move.DeltaY);
            Move.PositionX = m_MouseX;
            Move.PositionY = m_MouseY;
            m_Interface->Queue(Move);
        }
        if (t_Params.Contains("wheel"))
        {
            InputMessage Wheel;
            Wheel.Type = InputMessageType::MouseWheel;
            Wheel.Device = Mouse;
            Wheel.WheelX = static_cast<float>(WheelX);
            Wheel.WheelY = static_cast<float>(WheelY);
            m_Interface->Queue(Wheel);
        }
        Json Out = Json::Object();
        Out.SetUInt64("tick", m_World->GetTickCount());
        t_Reply.Result(Out);
    }

    void InputDevTool::OnFrame()
    {
        const uint64 Now = m_World != nullptr ? m_World->GetTickCount() : 0;
        std::erase_if(m_Held,
                      [&](const HeldKey& t_Each)
                      {
                          // Play that starts counts its ticks from 0 again: the key does not go into it
                          if (Now >= t_Each.FirstTick && Now < t_Each.LastTick)
                          {
                              return false;
                          }
                          InputMessage Up;
                          Up.Type = InputMessageType::KeyUp;
                          Up.Device = t_Each.Device;
                          Up.Key = t_Each.Key;
                          m_Interface->Queue(Up);
                          Json Out = Json::Object();
                          Out.SetUInt64("tick", Now);
                          t_Each.Reply.Result(Out);
                          return true;
                      });
    }

    void InputDevTool::Register(DevTools& t_Tools)
    {
        m_World = t_Tools.GetWorld();
        if (m_World == nullptr)
        {
            return;
        }
        DevCommands& Commands = t_Tools.Commands();
        Commands.Add({.Name = "press",
                      .Description = "Press a key or a button, hold it for some ticks, and release it",
                      .Params = {{.Name = "key",
                                  .Required = true,
                                  .Description = "its name, such as W, Space, MouseLeft or GamepadA"},
                                 {.Name = "ticks",
                                  .Kind = DevParamKind::Count,
                                  .Description = "hold it for at least this many ticks (1)"}},
                      .Run = [this](const Json& t_Params, const DevReply& t_Reply)
                      {
                          Press(t_Params, t_Reply);
                      }});

        Commands.Add({.Name = "mouse",
                      .Description = "Move the mouse, or turn its wheel",
                      .Params = {{.Name = "move",
                                  .Kind = DevParamKind::Numbers,
                                  .Description = "x,y in counts: right and down are positive"},
                                 {.Name = "wheel", .Kind = DevParamKind::Numbers, .Description = "x,y"}},
                      .Run = [this](const Json& t_Params, const DevReply& t_Reply)
                      {
                          MoveMouse(t_Params, t_Reply);
                      }});
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
