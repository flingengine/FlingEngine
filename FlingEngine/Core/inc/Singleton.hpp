#pragma once

/**
 * Declare the Get() of the singleton t_Type, exported by the module that t_Api
 * names. Use it in namespace Fling, after a forward declaration of t_Type.
 */
#define FLING_DECLARE_SINGLETON(t_Api, t_Type)                                                                         \
    template <>                                                                                                        \
    t_Api t_Type& Singleton<t_Type>::Get()

/** Define the Get() of the singleton t_Type. Use it in namespace Fling, in one source file. */
#define FLING_DEFINE_SINGLETON(t_Type)                                                                                 \
    template <>                                                                                                        \
    t_Type& Singleton<t_Type>::Get()                                                                                   \
    {                                                                                                                  \
        static t_Type Instance;                                                                                        \
        return Instance;                                                                                               \
    }                                                                                                                  \
    static_assert(true, "")

namespace Fling
{
    /**
     * Class that can have only one instance.
     *
     * Get() has no definition here. A definition in a header gives each shared
     * library its own instance. For each singleton type, declare Get() with
     * FLING_DECLARE_SINGLETON before the class, and define it with
     * FLING_DEFINE_SINGLETON in one source file of the module that owns it.
     * Without them, the link fails.
     */
    template <class T>
    class Singleton
    {
    public:

        static T& Get();

        // Have separate virtual init and shutdown functions so that we 
        // can control the creation order

        virtual void Init() {}

        virtual void Shutdown() {}

    protected:

        /**
        * Every singleton must have a default constructor so that explicit
        * creation and destruction of them is maintained. Use Init and Shutdown to
        * handle initializing of singletons.
        */
        explicit Singleton() = default;

    };

}   // namespace Fling