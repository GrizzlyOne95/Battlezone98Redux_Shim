// german_text_fixes_policy.h
//
// Corrections to the German column of the game's localization_table.csv, from
// the Workshop mod "German translation fix" (3081850199) by Maverick Zero, used
// with permission. Each row names the stock text it corrects: a table that a
// mod or a game update already changed is left alone. Text is Windows-1252, as
// in the game's file.
#pragma once

#include <cstddef>
#include <cstring>

namespace BZROpenShim::GermanTextFixes
{
    // GameLanguageGet: 1..7 = En Fr De Es It Pt Ru.
    constexpr int kGerman = 3;

    struct Fix
    {
        const char* section;
        const char* key;
        const char* stock; // what the game shows; a name missing from the table shows its key
        const char* text;
    };

    inline constexpr Fix kFixes[] = {
        { "options", "input_config",
          "Steurungskonfiguration",
          "Steuerungskonfiguration" },
        { "multi_message", "high_end_one",
          "<system> Um einen guten Spielflu\xDF"" mit mehr als 6 Spielern zu gew\xE4""hrleisten, empfehlen wir, da\xDF"" Sie ein Modem mit mindestens 2Mb benutzen oder eine IPX-Netzwerkverbindung.",
          "<system> Um einen guten Spielfluss mit mehr als 6 Spielern zu gew\xE4""hrleisten, empfehlen wir, da\xDF"" Sie ein Modem mit mindestens 2Mb benutzen oder eine IPX-Netzwerkverbindung." },
        { "multi_message", "only_host_lock",
          "Nur der Ersteller kann es sperren",
          "Nur der Ersteller kann sperren" },
        { "multi_message", "only_host_unlock",
          "Nur der Ersteller kann es freischalten",
          "Nur der Ersteller kann freischalten" },
        { "multi_message", "building_destroyed_by",
          "s Geb\xE4""ude wurder zerst\xF6""rt von",
          "s Geb\xE4""ude wurde zerst\xF6""rt von" },
        { "multi_three", "kill_limit",
          "Absch\xFC""sselimit",
          "Abschusslimit" },
        { "multi_error", "joystick5",
          "Unbekannter Controller Fehler.",
          "Unbekannter Controllerfehler." },
        { "multi_common", "chat",
          "Schwatz",
          "Chat" },
        { "mission_title", "bdmisn15.bzn",
          "Die ausgekl\xFC""gelsten Pl\xE4""ne ...",
          "Die ausgekl\xFC""geltsten Pl\xE4""ne ..." },
        { "joystick", "jsticka",
          "Standardjoystick: 2 Tasten, 2 Axen",
          "Standardjoystick: 2 Tasten, 2 Achsen" },
        { "joystick", "jstickb",
          "Standardjoystick: 4 Tasten, 2 Axen",
          "Standardjoystick: 4 Tasten, 2 Achsen" },
        { "joystick", "jstickc",
          "Standardjoystick mit Hat: 4 Tasten, 2 Axen",
          "Standardjoystick mit Hat: 4 Tasten, 2 Achsen" },
        { "joystick", "jstickd",
          "Standardjoystick: 4 Tasten, 3 Axen",
          "Standardjoystick: 4 Tasten, 3 Achsen" },
        { "joystick", "jsticke",
          "Standardjoystick mit Hat: 4 Tasten, 3 Axen",
          "Standardjoystick mit Hat: 4 Tasten, 3 Achsen" },
        { "graphic_options", "terrain_dist",
          "Draw Distance",
          "Sichtweite" },
        { "input_config", "reserved_key",
          "Dieser Schl\xFC""ssel ist bereits reserviert. Bitte w\xE4""hle einen anderen.",
          "Diese Taste ist bereits reserviert. Bitte w\xE4""hle eine andere." },
        { "license", "not_accept",
          "Nicht annehmen",
          "Ablehnen" },
        { "names", "Combat Training 1",
          "Schu\xDF""training 1",
          "Schusstraining 1" },
        { "names", "Combat Training 2",
          "Schu\xDF""training 2",
          "Schusstraining 2" },
        { "names", "Black Dog Base",
          "St\xFC""tzpunkt Black Dogs",
          "Black Dogs St\xFC""tzpunkt" },
        { "names", "Heavy Infantry",
          "Infanterie schwere",
          "Schwere Infanterie" },
        { "names", "Red Devil",
          "Teufel Rote",
          "Roter Teufel" },
        { "names", "Ammo Dropper",
          "Tropfer Muni.",
          "Munitionskapsel" },
        { "names", "Repair Dropper",
          "Tropfer Reparatur",
          "Reparaturkapsel" },
        { "names", "Heavy APC",
          "GPT schweres",
          "Schweres GPT" },
        { "names", "Mobile Repair Unit",
          "Mobiler Instandsetzungseinheit",
          "Mobile Instandsetzungseinheit" },
        { "names", "Tachyon gun",
          "Tachyon gun",
          "Tachyonengesch\xFC""tz" },
        { "names", "Ion gun",
          "Ion gun",
          "Ionengesch\xFC""tz" },
        { "names", "Gauss rifle",
          "Gauss rifle",
          "Gaussgesch\xFC""tz" },
    };
    constexpr size_t kFixCount = sizeof(kFixes) / sizeof(kFixes[0]);

    // The corrected text when `shown` is still the stock text of row `index`.
    inline const char* Correct(size_t index, const char* shown)
    {
        return index < kFixCount && shown && std::strcmp(shown, kFixes[index].stock) == 0 ? kFixes[index].text
                                                                                         : nullptr;
    }
}
