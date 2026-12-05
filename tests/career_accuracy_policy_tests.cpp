#include "career_accuracy_policy.h"
#include "test_check.h"

using namespace BZROpenShim::CareerAccuracy;
using OpenShimTest::Check;

int main()
{
    ShotLedger<4> ledger;
    const uintptr_t owner = 0x1000, other = 0x2000;
    ledger.Record(0xA0, owner, 1);
    Check(ledger.TryCredit(0xA0, owner, 2, false) == Credit::Credited, "first enemy damage credits the shot");
    Check(ledger.TryCredit(0xA0, owner, 3, false) == Credit::AlreadyCredited,
          "splash on a second enemy does not credit the same shot again");
    Check(ledger.TryCredit(0xB0, owner, 2, false) == Credit::NotRecorded, "unrecorded ordnance never scores");

    ledger.Record(0xB0, owner, 1);
    Check(ledger.TryCredit(0xB0, owner, 1, false) == Credit::Allied, "own team is not a hit");
    Check(ledger.TryCredit(0xB0, owner, 4, true) == Credit::Allied, "allied team is not a hit");
    Check(ledger.TryCredit(0xB0, owner, -1, false) == Credit::NotTarget, "unreadable team is not a hit");
    Check(ledger.TryCredit(0xB0, owner, 0, false) == Credit::NotTarget, "neutral props are not targets");
    Check(ledger.TryCredit(0xB0, other, 2, false) == Credit::WrongDamager, "another owner's blast is not a hit");
    Check(ledger.TryCredit(0xB0, owner, 5, false) == Credit::Credited, "a later enemy hit still credits the shot");

    // Pooled reuse: the factory hands the same pointer out to someone else.
    ledger.Record(0xC0, owner, 1);
    ledger.Forget(0xC0);
    Check(ledger.TryCredit(0xC0, owner, 2, false) == Credit::NotRecorded, "a reused pointer forgets the old shot");
    ledger.Record(0xC0, owner, 1);
    Check(ledger.TryCredit(0xC0, owner, 2, false) == Credit::Credited, "a re-recorded pointer is a fresh shot");

    // Eviction: the oldest record goes when every slot is in use.
    ShotLedger<2> small;
    small.Record(1, owner, 1);
    small.Record(2, owner, 1);
    small.Record(3, owner, 1);
    Check(!small.Contains(1) && small.Contains(2) && small.Contains(3), "ring evicts the oldest shot");
    small.Clear();
    Check(!small.Contains(2) && !small.Contains(3), "clear drops every shot");

    Check(ClassifyVictim(2, 1, false) == Credit::Credited && ClassifyVictim(1, 1, false) == Credit::Allied &&
          ClassifyVictim(3, 1, true) == Credit::Allied && ClassifyVictim(0, 1, false) == Credit::NotTarget,
          "snipes use the same victim rules as hits");
    ShotLedger<2> found;
    found.Record(0x10, owner, 3);
    Check(found.Find(0x10) && found.Find(0x10)->team == 3 && !found.Find(0x20), "find returns the shot's record");

    Check(FormatAccuracy(0, 0) == "-", "no shots shows a dash");
    Check(FormatAccuracy(3, 1) == "33.3%", "one decimal");
    Check(FormatAccuracy(4, 9) == "100.0%", "hits are clamped to shots");
    Check(FormatAccuracy(10, -2) == "0.0%", "negative hits read as zero");
    return OpenShimTest::ExitCode();
}
