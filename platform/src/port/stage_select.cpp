#include <atomic>

#include "port/port.h"

namespace {

enum class Region { Terrace, Fountain, Kitchen, Bedroom, EngineRoom, Garden, Gate, PlanetOfTrials, CenterOfUniverse, Story };

const char* const kRegionLabels[] = {
    "Terrace", "Fountain", "Kitchen", "Bedroom", "Engine Room", "Garden", "Gate", "Planet of Trials", "Center of the Universe",
    "Story and Observatory",
};

struct StageEntry {
    const char* name;
    const char* label;
    int scenarios;
    Region region;
};

// Scenario counts come from each stage's ScenarioData.bcsv in RMGE01.
// Story/menu-only stages are deliberately omitted; every entry here can be
// entered as gameplay through requestChangeStageInGameMoving.
const StageEntry kStages[] = {
    {"EggStarGalaxy", "Good Egg Galaxy", 6, Region::Terrace},
    {"HoneyBeeKingdomGalaxy", "Honeyhive Galaxy", 6, Region::Terrace},
    {"SurfingLv1Galaxy", "Loopdeeloop Galaxy", 1, Region::Terrace},
    {"FlipPanelExGalaxy", "Flipswitch Galaxy", 1, Region::Terrace},
    {"TriLegLv1Galaxy", "Bowser Jr.'s Robot Reactor", 1, Region::Terrace},
    {"BeltConveyerExGalaxy", "Sweet Sweet Galaxy", 1, Region::Terrace},
    {"StarDustGalaxy", "Space Junk Galaxy", 6, Region::Fountain},
    {"BattleShipGalaxy", "Battlerock Galaxy", 7, Region::Fountain},
    {"TamakoroExLv1Galaxy", "Rolling Green Galaxy", 1, Region::Fountain},
    {"BreakDownPlanetGalaxy", "Hurry-Scurry Galaxy", 1, Region::Fountain},
    {"KoopaBattleVs1Galaxy", "Bowser's Star Reactor", 1, Region::Fountain},
    {"CocoonExGalaxy", "Sling Pod Galaxy", 1, Region::Fountain},
    {"HeavenlyBeachGalaxy", "Beach Bowl Galaxy", 6, Region::Kitchen},
    {"PhantomGalaxy", "Ghostly Galaxy", 6, Region::Kitchen},
    {"CubeBubbleExLv1Galaxy", "Bubble Breeze Galaxy", 1, Region::Kitchen},
    {"OceanFloaterLandGalaxy", "Buoy Base Galaxy", 2, Region::Kitchen},
    {"KoopaJrShipLv1Galaxy", "Bowser Jr.'s Airship Armada", 1, Region::Kitchen},
    {"TearDropGalaxy", "Drip Drop Galaxy", 1, Region::Kitchen},
    {"CosmosGardenGalaxy", "Gusty Garden Galaxy", 6, Region::Bedroom},
    {"IceVolcanoGalaxy", "Freezeflame Galaxy", 6, Region::Bedroom},
    {"SandClockGalaxy", "Dusty Dune Galaxy", 7, Region::Bedroom},
    {"HoneyBeeExGalaxy", "Honeyclimb Galaxy", 1, Region::Bedroom},
    {"KoopaBattleVs2Galaxy", "Bowser's Dark Matter Plant", 1, Region::Bedroom},
    {"FishTunnelGalaxy", "Bigmouth Galaxy", 1, Region::Bedroom},
    {"ReverseKingdomGalaxy", "Gold Leaf Galaxy", 6, Region::EngineRoom},
    {"OceanRingGalaxy", "Sea Slide Galaxy", 6, Region::EngineRoom},
    {"FactoryGalaxy", "Toy Time Galaxy", 6, Region::EngineRoom},
    {"SkullSharkGalaxy", "Bonefin Galaxy", 1, Region::EngineRoom},
    {"FloaterOtaKingGalaxy", "Bowser Jr.'s Lava Reactor", 1, Region::EngineRoom},
    {"TransformationExGalaxy", "Sand Spiral Galaxy", 1, Region::EngineRoom},
    {"OceanPhantomCaveGalaxy", "Deep Dark Galaxy", 6, Region::Garden},
    {"CannonFleetGalaxy", "Dreadnought Galaxy", 6, Region::Garden},
    {"HellProminenceGalaxy", "Melty Molten Galaxy", 6, Region::Garden},
    {"DarkRoomGalaxy", "Matter Splatter Galaxy", 1, Region::Garden},
    {"SnowCapsuleGalaxy", "Snow Cap Galaxy", 1, Region::Garden},
    {"HeavensDoorGalaxy", "Gateway Galaxy", 2, Region::Gate},
    {"TeresaMario2DGalaxy", "Boo's Boneyard Galaxy", 1, Region::Gate},
    {"TamakoroExLv2Galaxy", "Rolling Gizmo Galaxy", 1, Region::PlanetOfTrials},
    {"CubeBubbleExLv2Galaxy", "Bubble Blast Galaxy", 1, Region::PlanetOfTrials},
    {"SurfingLv2Galaxy", "Loopdeeswoop Galaxy", 1, Region::PlanetOfTrials},
    {"PeachCastleFinalGalaxy", "Grand Finale Galaxy", 1, Region::PlanetOfTrials},
    {"KoopaBattleVs3Galaxy", "Bowser's Galaxy Reactor", 1, Region::CenterOfUniverse},
    {"AstroGalaxy", "Comet Observatory", 5, Region::Story},
    {"LibraryRoom", "Library", 1, Region::Story},
    {"PeachCastleGardenGalaxy", "Castle Gardens", 1, Region::Story},
};

std::atomic<int> sPending{0};

int clampIndex(int index) {
    const int count = (int)(sizeof(kStages) / sizeof(kStages[0]));
    return index < 0 ? 0 : index >= count ? count - 1 : index;
}

}  // namespace

extern "C" int port_stage_count(void) { return (int)(sizeof(kStages) / sizeof(kStages[0])); }
extern "C" const char* port_stage_name(int index) { return kStages[clampIndex(index)].name; }
extern "C" const char* port_stage_label(int index) { return kStages[clampIndex(index)].label; }
extern "C" int port_stage_scenario_count(int index) { return kStages[clampIndex(index)].scenarios; }

extern "C" int port_stage_region_count(void) { return (int)(sizeof(kRegionLabels) / sizeof(kRegionLabels[0])); }
extern "C" const char* port_stage_region_label(int region) { return kRegionLabels[region]; }

extern "C" int port_stage_region_entry(int region, int entry) {
    for (int index = 0; index < port_stage_count(); ++index) {
        if ((int)kStages[index].region == region && entry-- == 0) return index;
    }
    return -1;
}

extern "C" void port_stage_request(int index, int scenario) {
    index = clampIndex(index);
    int count = kStages[index].scenarios;
    scenario = scenario < 1 ? 1 : scenario > count ? count : scenario;
    // Zero means no request, so both packed fields are stored one-based.
    sPending.store(((scenario & 0xFF) << 8) | ((index + 1) & 0xFF));
}

extern "C" int port_stage_request_pending(void) { return sPending.load() != 0; }

extern "C" int port_stage_take_request(int* index, int* scenario) {
    int request = sPending.exchange(0);
    if (!request) return 0;
    if (index) *index = (request & 0xFF) - 1;
    if (scenario) *scenario = (request >> 8) & 0xFF;
    return 1;
}
