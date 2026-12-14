#include "menu_narration_policy.h"
#include "test_check.h"

#include <string>

using OpenShimTest::Check;
using namespace BZROpenShim::MenuNarrationPolicy;

int main()
{
    Check(CleanForSpeech("") == "" && CleanForSpeech("   ") == "" && CleanForSpeech("*") == "",
          "nothing to say stays empty");
    Check(CleanForSpeech("  Menu   Text\tSize \r\n") == "Menu Text Size",
          "white space collapses and the ends are trimmed");
    Check(CleanForSpeech("* Takes effect after restarting Battlezone.") == "Takes effect after restarting Battlezone.",
          "the restart marker is not read out");
    Check(CleanForSpeech("Menu Text Size = Large  (applied)") == "Menu Text Size, Large (applied)",
          "a status line reads as label, value");
    Check(CleanForSpeech("A=B") == "A, B", "an equals sign without spaces still separates");
    Check(CleanForSpeech("Scrap/Pilot HUD") == "Scrap Pilot HUD", "a slash between words is a pause, not a word");
    Check(CleanForSpeech("Scale 1/2 and 3/4") == "Scale 1/2 and 3/4", "a slash between digits is kept");
    Check(CleanForSpeech("Reticle & Hits") == "Reticle & Hits", "an ampersand is left for the voice to read as and");
    {
        const std::string accented = "Couleur du r\xE9ticule";
        Check(CleanForSpeech(accented) == accented, "ANSI bytes above 0x7F pass through untouched");
    }
    {
        const std::string longText(900, 'a');
        Check(CleanForSpeech(longText).size() == kMaxSpokenChars, "one endless word is cut at the cap");
        std::string words;
        while (words.size() < 900)
            words += "word ";
        const std::string cut = CleanForSpeech(words);
        Check(cut.size() <= kMaxSpokenChars && cut.size() > kMaxSpokenChars - 8 && cut.back() == 'd',
              "a long text is cut at a word boundary");
        Check(CleanForSpeech("one two three", 7) == "one two", "the cap is a parameter");
    }

    Check(RowPhrase("Menu Text Size", "Large", "Makes the Options text larger.") ==
              "Menu Text Size, Large. Makes the Options text larger.",
          "a row reads label, value, then its description");
    Check(RowPhrase("Key Bindings", "", "Open the key-binding editor.") == "Key Bindings. Open the key-binding editor.",
          "a row without a value skips the comma");
    Check(RowPhrase("Sound Channels", "64", "") == "Sound Channels, 64", "a row without a description is label and value");
    Check(RowPhrase("", "", "") == "", "an empty row says nothing");
    Check(RowPhrase("Renderer", "DX11*", "Restart required.") == "Renderer, DX11. Restart required.",
          "the restart marker on a value is dropped");

    Check(TitlePhrase("Video", "Renderer and shadows.") == "Video. Renderer and shadows.",
          "a tile reads its name, then its blurb");
    Check(TitlePhrase("Video", "") == "Video" && TitlePhrase("", "Blurb.") == "Blurb.",
          "either half may be missing");
    {
        std::string phrase = "Is it on?";
        AppendSentence(phrase, "Yes");
        Check(phrase == "Is it on? Yes", "a part that ends a sentence gets no extra full stop");
        phrase = "Changes are saved";
        AppendSentence(phrase, "   ");
        Check(phrase == "Changes are saved", "an empty part adds nothing");
    }

    Gate gate;
    Check(!gate.ShouldSpeak(""), "the gate never passes silence");
    Check(gate.ShouldSpeak("Video. Renderer."), "a new phrase is spoken");
    Check(!gate.ShouldSpeak("Video. Renderer."), "the same phrase is not repeated while the focus stays");
    Check(gate.ShouldSpeak("Audio. Sound."), "moving to another item speaks it");
    Check(gate.ShouldSpeak("Video. Renderer."), "moving back speaks the first item again");
    gate.Reset();
    Check(gate.ShouldSpeak("Video. Renderer."), "after the pointer leaves, the same item is read again");
    Check(!gate.ShouldSpeak("") && !gate.ShouldSpeak("Video. Renderer."),
          "silence does not clear what was last spoken");

    Check(kSettleMs >= 100 && kSettleMs <= 400, "the settle delay is long enough to skip a sweep and short enough to feel live");
    return OpenShimTest::ExitCode();
}
