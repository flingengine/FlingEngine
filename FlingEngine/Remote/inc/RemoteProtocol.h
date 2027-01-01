#pragma once

#include "FlingTypes.h"
#include "Strings/String.h"

#include <cstddef>

/**
 * What the server and a client agree on. The messages are JSON-RPC 2.0, one JSON object on
 * each line, over TCP to 127.0.0.1. The first request of a connection must be "hello" with
 * the token of the session. Skills/remote-control.md describes it.
 */
namespace Fling::RemoteProtocol
{
    /** Goes up when a client of the version before cannot talk to the server any more. */
    inline constexpr int32 Version = 1;

    /** The first request of a connection: {"token":"..."}. */
    inline constexpr const char* HelloMethod = "hello";

    /** The longest line before hello, and after it. */
    inline constexpr size_t MaxHelloBytes = 4 * 1024;
    inline constexpr size_t MaxLineBytes = 1024 * 1024;

    /** How deep the lists and objects of a request may nest. */
    inline constexpr uint32 MaxDepth = 64;

    /** The error codes: the ones of JSON-RPC, then our own. A command gives a DevError, which has the same numbers. */
    enum ErrorCode : int32
    {
        ParseError = -32700,
        InvalidRequest = -32600,
        MethodNotFound = -32601,
        InvalidParams = -32602,
        InternalError = -32603,

        /** The command is valid, but the game cannot do it now (it is paused, there is no renderer). */
        NotPossible = -32000,

        /** The first request was not a hello with the right token. The server closes the connection. */
        NotAuthorized = -32001,
    };
} // namespace Fling::RemoteProtocol
