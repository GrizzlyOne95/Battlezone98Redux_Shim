#pragma once

// Engine-independent rules for the Skirmish screen's map picture
// (src/patches/skirmish_screen.cpp, RefreshThumb). Each map's picture is
// <stem>.bmp beside its <stem>.bzn, the name the stock multiplayer lobby uses.
//
// A stock map's picture is in BZ_ASSETS, which the shell has mounted, so
// SetTextureOff finds it by bare name. A Workshop or addon strategy map is a
// multiplayer map: the single-player shell never mounts its folder (only the
// Skirmish launch does, Skirmish::MountLaunchedMap), so its <stem>.bmp is not
// in Ogre's resource groups and the picture stayed hidden. Those maps read the
// file from their own folder and show a PNG copy written into OpenShim's
// registered UI image folder under a name no other content uses.
#include <cctype>
#include <string>

namespace BZROpenShim::SkirmishThumbPolicy
{
    enum class Source
    {
        None,       // hide the picture
        Mounted,    // <stem>.bmp by bare name from the mounted content
        MapFolder,  // a copy of <folder>\<stem>.bmp
    };

    // Workshop maps never take a mounted <stem>.bmp: when one is there it
    // belongs to whichever mounted pack shipped that name, not to this map.
    inline Source Pick(bool stock, bool mountedHasBmp, bool folderHasBmp)
    {
        if (stock)
            return mountedHasBmp ? Source::Mounted : Source::None;
        return folderHasBmp ? Source::MapFolder : Source::None;
    }

    inline std::string BmpName(const std::string& stem)
    {
        return stem + ".bmp";
    }

    // The copy's texture name: prefixed so it cannot shadow or collide with a
    // mod's own <stem>.bmp when the map is later mounted for a match.
    inline std::string CopyTextureName(const std::string& stem)
    {
        std::string out = "openshim_skmap_";
        bool any = false;
        for (char ch : stem)
        {
            const unsigned char u = static_cast<unsigned char>(ch);
            out.push_back(std::isalnum(u) ? static_cast<char>(std::tolower(u)) : '_');
            any = true;
        }
        if (!any)
            out += "map";
        return out + ".png";
    }
}
