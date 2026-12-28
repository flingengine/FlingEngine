#pragma once

#include <type_traits>

namespace Fling
{
    /**
     * Class that can have only one instance.
     *
     * An engine singleton declares its own Get before the class, and defines it in the .cpp
     * file of the module that owns it: `template <> Timing& Singleton<Timing>::Get();`. The
     * definition below is in each binary that calls it, so a game library that hot reload
     * loads would get an instance of its own.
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

    template<typename T>
    T& Singleton<T>::Get()
    {
        static_assert(std::is_default_constructible<T>::value,
            "T is required to be default constructible");

        static T m_Instance;

        return m_Instance;
    }

}   // namespace Fling