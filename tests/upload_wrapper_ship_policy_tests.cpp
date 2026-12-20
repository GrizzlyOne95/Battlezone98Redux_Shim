#include "upload_wrapper_ship_policy.h"
#include "test_check.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

using namespace BZROpenShim::UploadWrapperShip;
using OpenShimTest::Check;

namespace
{
    std::string Script(const std::string& version)
    {
        return "#!/usr/bin/env bash\n# comment\nset -uo pipefail\nWRAPPER_VERSION=\"" + version +
            "\"\necho WRAPPER_VERSION=\"not-this-one\"\n";
    }
}

int main()
{
    // Versions: only "OpenShim-upload-YYYYMMDD[-tag]" has a date.
    Check(VersionDate("OpenShim-upload-20261217-currentlogs") == 20261217u, "a tagged version gives its date");
    Check(VersionDate("OpenShim-upload-20260920") == 20260920u, "a bare version gives its date");
    Check(VersionDate("OpenShim-upload-2026092-x") == 0, "seven digits are not a date");
    Check(VersionDate("OpenShim-upload-202609201") == 0, "nine digits are not a date");
    Check(VersionDate("OpenShim-upload-20260920-a b") == 0, "a tag with a space is refused");
    Check(VersionDate("OpenShim-upload-20260920-a\n") == 0, "a tag with a newline is refused");
    Check(VersionDate("V4.92-arms") == 0 && VersionDate("") == 0, "older naming schemes have no date");

    // The script's own version line, whole lines only.
    Check(VersionOfScript(Script("OpenShim-upload-20261220-selfrefresh")) == "OpenShim-upload-20261220-selfrefresh",
          "the version line is read");
    Check(VersionOfScript("echo hi\n").empty(), "no version line gives nothing");
    Check(VersionOfScript("  WRAPPER_VERSION=\"OpenShim-upload-20261220\"\n").empty(), "an indented line is not the version line");
    Check(VersionOfScript("WRAPPER_VERSION=\"OpenShim-upload-20261220\" # x\n").empty(), "a line with a trailing comment is not read");

    // What may replace an installed wrapper.
    Check(LooksLikeWrapper(Script("x")), "a bash script with LF endings is accepted");
    Check(!LooksLikeWrapper("#!/bin/sh\necho\n"), "another interpreter is refused");
    Check(!LooksLikeWrapper("#!/usr/bin/env bash\r\necho\r\n"), "CRLF endings are refused");
    Check(!LooksLikeWrapper("#!/usr/bin/env bash\n"), "a bare shebang is refused");
    Check(!LooksLikeWrapper(""), "an empty resource is refused");

    // The decision.
    const std::string current = Script("OpenShim-upload-20261220-selfrefresh");
    Check(Decide("", current) == Decision::NotWrapped, "no variable: not launched through a wrapper");
    Check(Decide("V4.92-arms", current) == Decision::NotWrapped, "an unrecognised version is left alone");
    Check(Decide("OpenShim-upload-20261220-selfrefresh", current) == Decision::Current, "the same version is current");
    Check(Decide("OpenShim-upload-20261220-other", current) == Decision::Ship,
          "the same day under another name gets this build's copy");
    Check(Decide("OpenShim-upload-20261220", current) == Decision::Ship, "the same day without a tag counts as another name");
    Check(Decide("OpenShim-upload-20270101-newer", current) == Decision::Current,
          "a wrapper newer than this build's copy is kept");
    Check(Decide("OpenShim-upload-20261219-older", current) == Decision::Ship, "an older wrapper gets this build's copy");
    Check(Decide("OpenShim-upload-20261219-older", "echo no version\n") == Decision::BadEmbedded,
          "a copy without a version is never shipped");
    std::string crlf;
    for (const char ch : current)
    {
        if (ch == '\n')
            crlf += '\r';
        crlf += ch;
    }
    Check(Decide("OpenShim-upload-20261219-older", crlf) == Decision::BadEmbedded, "a CRLF copy is never shipped");

    // The file the plugin embeds must itself pass, or no wrapper is ever
    // refreshed and nothing says why until a tester's bundle is read.
    {
        std::ifstream input(OPENSHIM_WRAPPER_SH, std::ios::binary);
        const std::string real((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        Check(!real.empty(), "upload/openshim_wrap.sh is readable");
        Check(LooksLikeWrapper(real), "upload/openshim_wrap.sh starts with the bash shebang and has LF endings");
        Check(VersionDate(VersionOfScript(real)) != 0,
              "upload/openshim_wrap.sh carries WRAPPER_VERSION=\"OpenShim-upload-YYYYMMDD-tag\"");
        Check(Decide("OpenShim-upload-20260101-old", real) == Decision::Ship,
              "upload/openshim_wrap.sh is shipped to an older wrapper");
    }

    if (OpenShimTest::ExitCode() == 0)
        std::printf("upload_wrapper_ship_policy_tests: all checks passed\n");
    return OpenShimTest::ExitCode();
}
