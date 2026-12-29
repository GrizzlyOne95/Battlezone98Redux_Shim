#include "contextual_hud_policy.h"
#include "sprite_color_hook.h"
#include "test_check.h"
#include <limits>
using namespace BZROpenShim::ContextualHud;
using OpenShimTest::Check;
int main()
{
    Settings settings;
    Check(!settings.Active(), "all shipped groups are disabled");
    Check(DotCorner(4,4)==1 && DotCorner(8,8)==2 && DotCorner(2,2)==0 && DotCorner(-1,4)==0, "a small square loses its corners, a tiny one stays whole");
    GroupSettings fade{true,25,2500,500};
    Activity activity;
    Check(activity.Opacity(fade,9000)==1, "missing observation fails fully visible");
    activity.Observe(5,1000);
    Check(activity.Opacity(fade,3500)==1, "new observation holds full opacity through the delay");
    Check(std::abs(activity.Opacity(fade,3750)-0.625f)<0.0001f, "halfway smooth fade respects idle opacity");
    Check(std::abs(activity.Opacity(fade,4000)-0.25f)<0.0001f, "fade reaches the configured floor");
    float previous=1;
    for(uint64_t now=3500;now<5000;now+=5)
    {
        float value=activity.Opacity(fade,now);
        Check(value<=previous && value>=0.25f,"idle fade is monotone and bounded");previous=value;
    }
    activity.Observe(5,6000);
    Check(activity.Opacity(fade,6000)==0.25f,"unchanged readings do not restart the hold");
    activity.Observe(6,6000);
    Check(activity.Opacity(fade,6000)==1,"relevant changes reveal immediately");
    Check(activity.Opacity(fade,5999)==1,"clock reversal fails visible");
    activity.Observe(6,5000);
    Check(activity.changedAt==5000,"observation recovers from a clock reversal");
    fade.fadeMs=0;fade.delayMs=0;
    Check(activity.Opacity(fade,5001)==0.25f,"instant fades use the idle opacity after the hold");
    fade.idlePercent=0;
    Check(activity.Opacity(fade,5001)==0,"explicit hidden choice hides idle geometry");
    fade.enabled=false;
    Check(activity.Opacity(fade,5001)==1,"disabled group retains stock opacity");

    State state;
    std::array<uint64_t,kGroups> values{1,2,3};
    state.Observe(11,values,1000);
    state.Observe(11,values,5000);
    Check(state.groups[0].changedAt==1000,"stable weapon selection/loadout/ammo can fade");
    values[1]=99;state.Observe(11,values,6000);
    Check(state.groups[0].changedAt==1000 && state.groups[1].changedAt==6000 && state.groups[2].changedAt==1000,
        "scrap activity never reveals the other groups");
    values[2]=99;state.Observe(11,values,7000);
    Check(state.groups[1].changedAt==6000 && state.groups[2].changedAt==7000,"pilots have independent activity timing");
    state.Observe(12,values,8000);
    for(const auto& group:state.groups)Check(group.changedAt==8000,"player/team change reveals all groups");
    state.Observe(0,values,9000);
    Check(!state.owner && !state.groups[0].observed,"invalid snapshots discard the preceding player's state");
    state.Observe(12,values,10000);state.Reset();
    Check(!state.groups[0].observed,"mission/config reset removes fade history");

    // Commands are sampled inside their native renderer, after the safe-frame
    // driver samples the other groups. Unchanged active menus must remain visible.
    const size_t commands = static_cast<size_t>(Group::Commands);
    fade = {true,0,1000,500};
    state.Observe(20,values,1000,commands);
    Check(!state.groups[commands].observed,"safe-frame observations leave command history untouched");
    state.groups[commands].Observe(7,1000);
    Check(state.groups[commands].Opacity(fade,3000)==0,"idle command interface can fade completely away");
    state.groups[commands].Observe(7,3000,true);
    Check(state.groups[commands].Opacity(fade,3000)==1,"repeated command input reveals an unchanged menu");
    state.groups[commands].Observe(7,10000,true);
    state.Observe(20,values,10000,commands);
    Check(state.groups[commands].Opacity(fade,11000)==1,"an active menu refreshes the hold independently of other groups");
    state.groups[commands].Observe(7,11000);
    Check(state.groups[commands].Opacity(fade,11500)==0,"idle fade resumes after the final active frame");
    Check(state.groups[0].changedAt==1000,"command activity never reveals the weapon list");
    state.Observe(21,values,12000,commands);
    Check(!state.groups[commands].observed,"a new player invalidates render-sampled command history");

    Check(HullWarning(24,100) && !HullWarning(25,100),"hull warning matches the native strict 25-percent threshold");
    Check(HullWarning(1,0) && HullWarning(std::numeric_limits<float>::quiet_NaN(),100),"invalid hull values fail visible");
    Check(AmmoWarning(9,3,{10,20,0,0,0}),"all available weapons unaffordable pins the ammo meter");
    Check(!AmmoWarning(10,3,{10,20,0,0,0}),"one affordable available weapon clears the native warning");
    Check(!AmmoWarning(0,1,{0,0,0,0,0}),"zero-cost weapons do not create an empty-ammo warning");
    Check(!AmmoWarning(0,0,{0,0,0,0,0}),"no weapons does not create an ammo warning");
    RadarContacts radar;
    radar.Begin(); radar.Observe(10); radar.Observe(20);
    Check(radar.added,"a newly native-visible radar contact reveals the widget");
    radar.Commit(); radar.Begin(); radar.Observe(20); radar.Observe(10); radar.Observe(10);
    Check(!radar.added && radar.count==2,"contact reordering and duplicate draws do not refresh radar activity");
    radar.Commit(); radar.Begin(); radar.Observe(10);
    Check(!radar.added,"a disappearing contact does not keep radar awake");
    radar.Commit(); radar.Begin(); radar.Observe(10); radar.Observe(20);
    Check(radar.added,"a contact becoming visible again restarts the hold");
    Activity radarActivity; radarActivity.Observe(1,1000);
    Check(radarActivity.Opacity(fade,5000)==0,"stable radar state can fade completely");
    radarActivity.Observe(1,5000,radar.added);
    Check(radarActivity.Opacity(fade,5000)==1,"contact arrival reveals an otherwise unchanged radar");
    radar.Commit(); radar.Begin();
    for(uint32_t i=1;i<=RadarContacts::Capacity+1;++i)radar.Observe(i);
    Check(radar.invalid,"contact history overflow fails visible instead of silently dropping new contacts");
    radar = {}; radar.Begin(); radar.Observe(10);
    Check(radar.added && radar.count==1,"mission/player reset discards prior radar visibility history");
    radar.Observe(0); Check(radar.invalid,"unreadable contact identity fails visible");
    const size_t hull = static_cast<size_t>(Group::Hull), ammo = static_cast<size_t>(Group::Ammo);
    state.groups[hull].Observe(100,1000);
    state.groups[ammo].Observe(100,1000);
    state.groups[hull].Observe(24,5000,HullWarning(24,100));
    Check(state.groups[hull].Opacity(fade,5000)==1 && state.groups[ammo].Opacity(fade,5000)==0,
        "hull warnings reveal only hull while unchanged ammo remains hidden");
    state.groups[hull].Observe(24,15000,true);
    Check(state.groups[hull].Opacity(fade,16000)==1,"persistent critical state keeps refreshing the hold");
    state.groups[hull].Observe(50,16000);
    Check(state.groups[hull].Opacity(fade,17000)==1 && state.groups[hull].Opacity(fade,17500)==0,
        "repair clears the warning and starts a fresh idle hold");
    state.groups[ammo].Observe(99,18000);
    Check(state.groups[ammo].Opacity(fade,18000)==1 && state.groups[hull].Opacity(fade,18000)==0,
        "spending or refilling ammo reveals it independently of hull");

    // Radar enemy pin: perceived team against the native enemy-team mask.
    const uint32_t enemies = (1u<<2)|(1u<<5);
    Check(EnemyContact(2,enemies) && EnemyContact(5,enemies),"a perceived enemy team pins the radar");
    Check(!EnemyContact(1,enemies),"a perceived friendly team (disguised enemy) does not pin");
    Check(!EnemyContact(0,0xFFFFFFFFu),"neutral team 0 never pins");
    Check(!EnemyContact(-1,0xFFFFFFFFu) && !EnemyContact(16,0xFFFFFFFFu),"out-of-range teams fail as not enemy");
    Check(!EnemyContact(2,0),"without the relation row nothing pins");
    Activity pinned; pinned.Observe(1,1000);
    for(uint64_t now=1000;now<=20000;now+=1000) pinned.Observe(1,now,EnemyContact(2,enemies));
    Check(pinned.Opacity(fade,20000)==1,"a persistent enemy contact keeps the radar solid");
    pinned.Observe(1,21000,EnemyContact(1,enemies));
    Check(pinned.Opacity(fade,22500)==0,"the hold resumes after the last enemy leaves");

    // Producer build-menu pin for scrap and pilots.
    const std::array<uintptr_t,4> producers{0x100,0x200,0x300,0};
    Check(IsProducerVtable(0x200,producers) && !IsProducerVtable(0x400,producers),"exact producer vtables only");
    Check(!IsProducerVtable(0,producers),"an unbound (zero) vtable entry never matches a null object");
    Check(ProductionMenuOpen(1,[](int){return true;}),"a selected producer opens the build menu");
    Check(!ProductionMenuOpen(0,[](int){return true;}),"no selection, no build menu");
    Check(!ProductionMenuOpen(2,[](int i){return i==0;}),"a mixed selection is not a build menu");
    Check(!ProductionMenuOpen(kMaxSelected+1,[](int){return true;}),"an out-of-range selection count fails closed");
    const size_t scrap = static_cast<size_t>(Group::Scrap), pilots = static_cast<size_t>(Group::Pilots);
    State menu; std::array<uint64_t,kGroups> stable{1,2,3};
    menu.Observe(30,stable,1000,commands);
    menu.Observe(30,stable,9000,commands,Bit(Group::Scrap)|Bit(Group::Pilots));
    Check(menu.groups[scrap].changedAt==9000 && menu.groups[pilots].changedAt==9000 && menu.groups[0].changedAt==1000,
        "a build-menu pin refreshes scrap and pilots only");

    Check(ScaleAlpha(0x804080FF,0.25f)==0x204080FF,"multiply native alpha while preserving RGB");
    Check(ScaleAlpha(0x004080FF,0.25f)==0x004080FF,"native transparency remains transparent");
    Check(ScaleAlpha(0x804080FF,1)==0x804080FF,"full opacity is byte identical");
    Check(ScaleAlpha(0x804080FF,0)==0x004080FF,"hidden leaves RGB intact");
    Check(ScaleAlpha(0x804080FF,std::numeric_limits<float>::quiet_NaN())==0x804080FF,
        "bad opacity fails visible");

    // Shared sprite color hook composition (ContextualHud + EngineFlames).
    using BZROpenShim::SpriteColorHook::ApplyTransforms;
    using BZROpenShim::SpriteColorHook::kNoFlameRgbOverride;
    Check(ApplyTransforms(0xA0112233u, kNoFlameRgbOverride, 1.0f) == 0xA0112233u,
        "no flame tint and full HUD opacity returns stock color unchanged");
    Check(ApplyTransforms(0xA0112233u, 0x00FF6814u, 1.0f) == 0xA0FF6814u,
        "flame RGB tint replaces RGB while preserving stock alpha");
    Check(ApplyTransforms(0x80112233u, kNoFlameRgbOverride, 0.25f) == 0x20112233u,
        "HUD fade scales alpha while preserving stock RGB");
    Check(ApplyTransforms(0x80112233u, 0x00FF6814u, 0.25f) == 0x20FF6814u,
        "flame RGB tint and HUD fade compose independently on RGB and alpha");
}
