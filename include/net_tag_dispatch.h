#pragma once

#include <cstdint>

namespace BZROpenShim
{
    // One shared detour on Net::Receive (0x00570500) for every OpenShim
    // network message. Net::Receive's prologue can be inline-detoured only
    // once (a second detour fails its byte guard), so features register a
    // handler for their own two-byte tag instead of detouring it themselves.
    //
    // OpenShim tags in use (check stock Net::Receive's tags too before adding
    // one; at most 8 handlers):
    //   'M','E' 0x454D  mission end            mp_mission_end_sync.cpp
    //   'S','D' 0x4453  splinter deploy        mp_splinter_sync.cpp
    //   'S','K' 0x4B53  splinter kill          mp_splinter_sync.cpp
    //   'T','Y' 0x5954  tracked turret batch   tracked_vehicle_class.cpp
    //   'O','V' 0x564F  OpenShim version       os_version_handshake.cpp
    //   'T','B' 0x4254  host co-op turbo mode  os_version_handshake.cpp
    //   'C','P' 0x5043  co-op production pool  coop_production_sharing.cpp
    namespace NetTagDispatch
    {
        // Called on the thread that runs Net::Receive. `buf` holds at least
        // the two tag bytes (len >= 2). Return true if the message was
        // consumed; false hands it, untouched, to the original dispatcher.
        using Handler = bool (*)(unsigned senderId, const unsigned char* buf, unsigned len);

        // `tag` is the first two payload bytes read as a little-endian ushort
        // (for example 'M','E' is 0x454D). Installs the Net::Receive detour on
        // the first call. Returns false if the detour cannot be installed
        // (byte guard, unresolved row), the table is full or the tag is taken.
        bool RegisterNetTagHandler(uint16_t tag, Handler handler);
    }
}
