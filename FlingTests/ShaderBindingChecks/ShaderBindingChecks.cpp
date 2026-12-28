// The compile checks of the generated shader headers. With nothing defined this file must build. With one
// FLING_SHADER_CASE_<Name> defined, it must not: a binding that is not set, or that has the wrong kind or type,
// is a compile error on every compiler.

#include "../ShaderReflect/Golden/Golden.h"

using namespace Fling;
namespace Golden = Shaders::Test::Golden;

// Never called: only the types matter
Golden::Bindings Make(const TypedBuffer<Golden::Frame>& t_Frame,
                      const TypedBuffer<Golden::Lights>& t_Lights,
                      const TypedBuffer<Golden::Item>& t_Items,
                      const TypedBuffer<Golden::Count>& t_Count,
                      const TypedBuffer<float>& t_Numbers,
                      const SampledRef& t_Texture)
{
    (void)t_Lights;
    return Golden::Bindings{
        .frame = t_Frame,
#if defined(FLING_SHADER_CASE_MissingBuffer)
#elif defined(FLING_SHADER_CASE_WrongStruct)
        .Lights_1 = t_Frame,
#elif defined(FLING_SHADER_CASE_TextureForBuffer)
        .Lights_1 = t_Texture,
#else
        .Lights_1 = t_Lights,
#endif
        .Items = t_Items,
#if defined(FLING_SHADER_CASE_BufferForTexture)
        .base = t_Frame,
#elif !defined(FLING_SHADER_CASE_MissingTexture)
        .base = t_Texture,
#endif
        .sky = t_Texture,
        .count = t_Count,
        .Numbers = t_Numbers,
    };
}

int main()
{
    // The names that C++ or the header uses have a _ at the end, and the constants keep their defaults
    Golden::Frame Frame;
    Frame.friend_ = 1;
    Frame.Bits_ = 2;
    const Golden::Constants Constants;
    const auto Bits = Constants.Bits();
    return Constants.FAST && Constants.OFFSET == -2 && Constants.SCALE == 1.5f && Bits.size() == 3 && Bits[0] == 1u &&
                   Golden::Desc().InterfaceHash() == Golden::InterfaceHash
               ? 0
               : 1;
}
