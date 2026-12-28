#include "PreCullView.h"

namespace Fling
{
    namespace
    {
        Frustum g_View;
        bool g_HasView = false;
        float g_Margin = 0.0f;
    } // namespace

    void PreCullView::Set(const Frustum* t_View, const float t_Margin)
    {
        g_Margin = t_Margin;
        g_HasView = t_View != nullptr;
        if (t_View != nullptr)
        {
            g_View = *t_View;
        }
    }

    float PreCullView::Margin()
    {
        return g_Margin;
    }

    const Frustum* PreCullView::Get()
    {
        return g_HasView ? &g_View : nullptr;
    }
} // namespace Fling
