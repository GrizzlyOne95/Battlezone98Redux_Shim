// Unit tests for the DXBC prewarm manifest, key reproduction and gate.
#include "dxbc_prewarm_policy.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace BZROpenShim;
using namespace BZROpenShim::DxbcPrewarm;

static int g_Failures = 0;

static void Check(bool condition, const char* what)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_Failures;
    }
}

static Record Sample()
{
    Record r;
    r.source = "openshim_enhanced_base-sm4.hlsl";
    r.defines = { { "SKINNED", "1" }, { "ODD;NAME", "a=b|c\\d\te" }, { "EMPTY", "" } };
    r.entry = "main_vp";
    r.target = "vs_4_0";
    r.flags1 = 0x00000800;
    r.flags2 = 0;
    r.lastKey = 0x0123456789abcdefull;
    r.rawHash = 0xfedcba9876543210ull;
    r.rawSize = 51234;
    r.path = "C:\\Games\\BZR\\openshim\\renderer\\enhanced\\openshim_enhanced_base-sm4.hlsl";
    r.includes = { "C:\\Games\\BZR\\openshim\\renderer\\enhanced\\openshim_surface_reactions.hlsl",
                   "C:\\x\\with|pipe.hlsl" };
    r.stamp = 0x1111222233334444ull;
    r.prewarmKey = 0x5555ull;
    r.prewarmRaw = 0x6666ull;
    r.state = State::Reproducible;
    return r;
}

static bool Same(const Record& a, const Record& b)
{
    return a.source == b.source && a.defines == b.defines && a.entry == b.entry &&
           a.target == b.target && a.flags1 == b.flags1 && a.flags2 == b.flags2 &&
           a.lastKey == b.lastKey && a.rawHash == b.rawHash && a.rawSize == b.rawSize &&
           a.path == b.path && a.includes == b.includes && a.stamp == b.stamp &&
           a.prewarmKey == b.prewarmKey && a.prewarmRaw == b.prewarmRaw && a.state == b.state;
}

static void TestManifestRoundTrip()
{
    Record a = Sample();
    Record b;
    b.source = "plain.hlsl";
    b.entry = "main";
    b.target = "ps_4_0";
    std::vector<Record> in = { a, b };
    const std::string text = Serialize(in);
    std::vector<Record> out;
    Check(Parse(text, out), "manifest parses");
    Check(out.size() == 2, "both records survive");
    if (out.size() == 2)
    {
        Check(Same(out[0], a), "escaped record round-trips exactly");
        Check(Same(out[1], b), "empty defines/includes round-trip");
        // Key reproduction depends on the identity being bit-identical.
        Check(RequestId(out[0]) == RequestId(a), "request id survives the round trip");
    }

    std::vector<Record> none;
    Check(!Parse("not a manifest\n", none), "foreign header rejected");
    Check(Parse(std::string(kManifestHeader) + "\ngarbage\tline\n", none) && none.empty(),
          "malformed line dropped, file kept");
    std::string truncated = text.substr(0, text.size() - 40);
    Check(Parse(truncated, none) && none.size() == 1, "truncated last line dropped");
}

static void TestRequestIdentity()
{
    const Record a = Sample();
    Record b = a;
    b.defines[0].value = "0";
    Check(RequestId(a) != RequestId(b), "define value is part of identity");
    b = a;
    b.flags1 ^= 1;
    Check(RequestId(a) != RequestId(b), "flags are part of identity");
    b = a;
    b.lastKey = 7;
    b.path = "elsewhere";
    b.state = State::Unknown;
    Check(RequestId(a) == RequestId(b), "observations are not part of identity");
    // Field boundaries cannot bleed: ("ab","c") vs ("a","bc").
    Record c = a, d = a;
    c.entry = "ab"; c.target = "c";
    d.entry = "a"; d.target = "bc";
    Check(RequestId(c) != RequestId(d), "length-prefixed fields");
}

static void TestKeyReproduction()
{
    // The worker computes the cache key with the same recipe as the hook:
    // identical preprocessed text + entry/target/flags must give one key.
    const std::string pre = "#line 1 \"openshim_enhanced_base-sm4.hlsl\"\nfloat4 main_vp() : SV_Position { return 0; }\n";
    const Record r = Sample();
    const uint64_t hookKey = DxbcCachePolicy::ComputeKey(pre.data(), pre.size(), "main_vp", "vs_4_0", r.flags1, r.flags2);
    std::vector<Record> out;
    Parse(Serialize({ r }), out);
    const uint64_t workerKey = DxbcCachePolicy::ComputeKey(pre.data(), pre.size(), out[0].entry.c_str(),
                                                           out[0].target.c_str(), out[0].flags1, out[0].flags2);
    Check(hookKey == workerKey, "worker key matches hook key after manifest round trip");

    // Decide: disk reproduces the game's key -> nothing to do, proven.
    Record d = Sample();
    d.state = State::Unknown;
    d.lastKey = hookKey;
    Check(Decide(d, d.rawHash, hookKey, false) == Outcome::Matches, "matching key needs no compile");
    Check(d.state == State::Reproducible, "matching raw + key proves the recipe");
    Record e = Sample();
    e.state = State::Unknown;
    e.lastKey = hookKey;
    Check(Decide(e, e.rawHash + 1, hookKey, false) == Outcome::Matches && e.state == State::Unknown,
          "matching key from other text does not prove the recipe");
    Check(Decide(d, 99, hookKey + 1, true) == Outcome::Cached, "new key already cached");
    Check(Decide(d, 99, hookKey + 1, false) == Outcome::Compile, "new key missing: compile");
}

static void TestObserve()
{
    Record r;
    bool confirmed = false, refuted = false;
    Check(ObserveCompile(r, 10, 20, 30, &confirmed, &refuted), "first observation changes the record");
    r.stamp = 5;
    Check(!ObserveCompile(r, 10, 20, 30, &confirmed, &refuted), "same observation is a no-op");
    Check(r.stamp == 5, "no-op keeps the stamp");
    Check(ObserveCompile(r, 11, 21, 31), "edited source changes the record");
    Check(r.stamp == 0, "a change clears the stamp for a re-check");

    // Worker prewarmed key 40 from raw 50; the game then compiles raw 50.
    r.prewarmKey = 40;
    r.prewarmRaw = 50;
    Check(ObserveCompile(r, 40, 50, 31, &confirmed, &refuted) && confirmed && !refuted,
          "game reproduces the prewarmed key");
    Check(r.state == State::Reproducible && r.prewarmKey == 0, "confirmation recorded");

    r.prewarmKey = 41;
    r.prewarmRaw = 51;
    Check(ObserveCompile(r, 42, 51, 31, &confirmed, &refuted) && refuted && !confirmed,
          "same source, other key refutes the worker");
    Check(r.state == State::Unreproducible, "refuted record is disabled");
    Check(Plan(r, true, 123) == Precheck::Skip, "unreproducible records are never planned");

    Record s;
    s.state = State::Reproducible;
    s.prewarmKey = 60;
    s.prewarmRaw = 61;
    Check(ObserveCompile(s, 62, 63, 1, &confirmed, &refuted) && !refuted && !confirmed,
          "edited again after the prewarm: not a refutation");
    Check(s.state == State::Reproducible, "edit after prewarm keeps the state");
}

static void TestPlan()
{
    Record r = Sample();
    r.state = State::Unknown;
    r.stamp = 0;
    Check(Plan(r, true, 77) == Precheck::Preprocess, "never-handled record is preprocessed");
    r.stamp = 77;
    Check(Plan(r, true, 77) == Precheck::Skip, "unchanged files: cheap skip, no reads");
    Check(Plan(r, true, 78) == Precheck::Preprocess, "changed stamp: preprocess");
    Check(Plan(r, false, 78) == Precheck::Resolve, "missing file: resolve again");
    r.path.clear();
    Check(Plan(r, false, 0) == Precheck::Resolve, "no path yet: resolve");
}

static void TestGate()
{
    const uint64_t now = 100000;
    Check(Evaluate(false, true, false, now, 0) == Gate::Run, "shell, idle: run");
    Check(Evaluate(false, false, false, now, 0) == Gate::Pause, "before the first shell: pause");
    Check(Evaluate(false, true, true, now, 0) == Gate::Pause, "mission loading/running: pause");
    Check(Evaluate(false, true, false, now, now - 100) == Gate::Pause, "game compiling: pause");
    Check(Evaluate(false, true, false, now, now - kQuietAfterGameCompileMs) == Gate::Run,
          "quiet window elapsed: run");
    Check(Evaluate(true, true, false, now, 0) == Gate::Stop, "shutdown wins");
    Check(Evaluate(true, true, true, now, now) == Gate::Stop, "shutdown wins over mission");
}

int main()
{
    TestManifestRoundTrip();
    TestRequestIdentity();
    TestKeyReproduction();
    TestObserve();
    TestPlan();
    TestGate();
    if (g_Failures)
    {
        std::fprintf(stderr, "%d failure(s)\n", g_Failures);
        return 1;
    }
    std::printf("dxbc_prewarm_policy_tests: all passed\n");
    return 0;
}
