#include "../main/boards/MyPaperS31/cellular/CellularRecovery.h"
#include <cassert>
#include <cstdio>

using nt26::Recovery;
using A = Recovery::Action;
int main() {
    Recovery r;
    // Healthy WLAN + voice, no cellular DHCP.
    for (int t = 0; t < 300; ++t)
        assert(r.step(t, true, false, false, false) == (t && t%60 == 0 ? A::Check : A::None));
    for (int t = 0; t < 60; ++t)
        assert(r.step(300+t, false, false, false, false) ==
               (t >= 10 && t%5 == 0 ? A::Check : A::None));
    assert(r.step(360, false, false, false, false) == A::Restart);
    assert(r.step(420, false, false, false, true) == A::None);
    assert(r.step(421, false, false, false, false) == A::Radio);
    assert(r.step(540, false, false, false, false) == A::Check);
    assert(r.step(541, false, false, false, false) == A::Radio);
    assert(r.step(781, false, false, false, false) == A::Radio);
    assert(r.step(1261, false, false, false, false) == A::Radio);
    assert(r.backoff == 600);
    assert(r.step(1262, true, false, false, false) == A::None);
    assert(!r.restarted && r.lost < 0);
    // Data-only outage: never cycle RF while registered.
    assert(r.step(1300, true, true, false, false) == A::None);
    assert(r.step(1330, true, true, false, false) == A::Data);
    assert(r.step(1360, true, true, false, false) == A::Restart);
    assert(r.step(1420, true, true, false, false) == A::Restart);
    assert(r.step(1421, true, true, true, false) == A::None);
    // Phone/SMS owns the modem. On late registration give DHCP a grace period.
    assert(r.step(1500, false, true, false, false) == A::None);
    assert(r.step(1570, false, true, false, true) == A::None);
    assert(r.step(1571, true, true, false, false) == A::Data);
    assert(r.step(1572, true, true, false, false) != A::Restart);
    assert(r.step(1573, true, true, true, false) == A::None);
    assert(r.step(1574, false, true, false, false) == A::None);
    assert(r.step(1584, false, true, false, false) == A::Check);
    assert(r.step(1585, true, true, true, false) == A::None);
    puts("S31 recovery policy OK");
}
