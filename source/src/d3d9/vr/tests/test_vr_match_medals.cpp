#include "test.h"
#include "../vr_match_mode.h"

#include <algorithm>

using namespace dxvk;

namespace {
  VrMatchModeState activeMatch(VrMatchMode mode = VrMatchMode::FreeForAll, uint16_t score = 1000) {
    VrMatchModeState state;
    VrMatchSettings settings;
    settings.mode = mode;
    settings.botsEnabled = false;
    settings.scoreLimit = score;
    CHECK(state.configure(settings, 123));
    CHECK(state.addPlayer(0, false));
    CHECK(state.addPlayer(1, false));
    CHECK(state.addPlayer(VrMatchBotIdFirst, true));
    CHECK(state.start(true));
    CHECK(state.activate());
    return state;
  }

  const VrMatchPlayer& player(const VrMatchModeState& state, uint8_t id) {
    for (uint32_t i = 0; i < state.snapshot().playerCount; ++i)
      if (state.snapshot().players[i].id == id)
        return state.snapshot().players[i];
    CHECK(false);
    return state.snapshot().players[0];
  }

  uint8_t medal(const VrMatchSnapshot& snapshot, VrMatchMedal kind) {
    return snapshot.medals.ids[uint32_t(kind)];
  }
}

TEST_CASE(match_medals_track_streaks_and_nonlethal_headshots) {
  auto state = activeMatch();
  CHECK(state.recordHeadshot(0, 1));
  CHECK(state.recordHeadshot(0, 1));
  CHECK(player(state, 0).headshots == 2);
  CHECK(player(state, 0).kills == 0);
  CHECK(state.recordKill(0, 1));
  CHECK(state.recordKill(0, 1));
  CHECK(player(state, 0).currentStreak == 2);
  CHECK(player(state, 0).bestStreak == 2);
  CHECK(state.recordDeath(0));
  CHECK(player(state, 0).currentStreak == 0);
  CHECK(player(state, 0).bestStreak == 2);
  CHECK(state.recordKill(0, 1));
  CHECK(state.recordKill(1, 0));
  CHECK(player(state, 0).currentStreak == 0);
  CHECK(player(state, 0).bestStreak == 2);
  CHECK(!state.recordHeadshot(0, 0));
  CHECK(state.addLatePlayer(2));
  CHECK(!state.recordHeadshot(2, 1));
  CHECK(!state.recordHeadshot(0, 2));
  CHECK(!state.recordKill(2, 1));
  CHECK(state.removePlayer(1));
  CHECK(!state.recordHeadshot(0, 1));
  state.finish();
  CHECK(medal(state.snapshot(), VrMatchMedal::MostKills) == 0);
  CHECK(medal(state.snapshot(), VrMatchMedal::BestStreak) == 0);
  CHECK(medal(state.snapshot(), VrMatchMedal::MostHeadshots) == 0);
  CHECK(!state.recordHeadshot(0, VrMatchBotIdFirst));
}

TEST_CASE(match_medals_deterministic_winners_bots_ties_and_spectators) {
  VrMatchSnapshot snapshot;
  snapshot.playerCount = 5;
  for (uint32_t i = 0; i < 5; ++i) {
    snapshot.players[i].id = uint8_t(i);
    snapshot.players[i].connected = true;
  }
  snapshot.players[0].joining = true;
  snapshot.players[0].kills = snapshot.players[0].bestStreak = 100;
  snapshot.players[1].kills = 3;
  snapshot.players[1].deaths = 1;
  snapshot.players[1].bestStreak = 2;
  snapshot.players[1].headshots = 6;
  snapshot.players[2] = snapshot.players[1];
  snapshot.players[2].id = 2;
  snapshot.players[2].connected = false; // completed statistics survive leaving
  snapshot.players[3].id = VrMatchBotIdFirst;
  snapshot.players[3].bot = true;
  snapshot.players[3].kills = snapshot.players[3].bestStreak = 5;
  const auto winners = vrMatchMedalWinners(snapshot);
  CHECK(winners.ids[uint32_t(VrMatchMedal::MostKills)] == VrMatchBotIdFirst);
  CHECK(winners.ids[uint32_t(VrMatchMedal::BestStreak)] == VrMatchBotIdFirst);
  CHECK(winners.ids[uint32_t(VrMatchMedal::MostHeadshots)] == 1);
  CHECK(winners.ids[uint32_t(VrMatchMedal::FewestDeaths)] == VrMatchBotIdFirst);
  CHECK(winners.ids[uint32_t(VrMatchMedal::Mvp)] == VrMatchBotIdFirst);
  std::swap(snapshot.players[1], snapshot.players[2]);
  const auto reordered = vrMatchMedalWinners(snapshot);
  for (uint32_t i = 0; i < VrMatchMedalCount; ++i)
    CHECK(reordered.ids[i] == winners.ids[i]);
  const auto empty = vrMatchMedalWinners(VrMatchSnapshot{ });
  for (uint8_t id : empty.ids)
    CHECK(id == VrMatchNoMedalWinner);
}

TEST_CASE(match_medals_wire_roundtrip_rejects_wrong_versions_and_results) {
  auto state = activeMatch(VrMatchMode::FreeForAll, 1);
  CHECK(state.recordHeadshot(0, 1));
  CHECK(state.recordHeadshot(0, 1));
  CHECK(state.recordKill(0, 1)); // score limit ends and computes medals immediately
  CHECK(state.snapshot().phase == VrMatchPhase::Finished);
  CHECK(medal(state.snapshot(), VrMatchMedal::Mvp) == 0);
  std::vector<uint8_t> bytes;
  CHECK(vrMatchSerializeSnapshot(state.snapshot(), bytes));
  CHECK(bytes.size() == 441);
  CHECK(bytes[4] == 9);
  VrMatchSnapshot read;
  CHECK(vrMatchDeserializeSnapshot(bytes.data(), uint32_t(bytes.size()), read));
  CHECK(read.players[0].headshots == 2);
  CHECK(read.players[0].bestStreak == 1);
  CHECK(medal(read, VrMatchMedal::Mvp) == 0);
  CHECK(!vrMatchDeserializeSnapshot(bytes.data(), uint32_t(bytes.size() - 1), read));
  auto bad = bytes;
  bad[4] = 8;
  CHECK(!vrMatchDeserializeSnapshot(bad.data(), uint32_t(bad.size()), read));
  bad = bytes;
  bad[36 + uint32_t(VrMatchMedal::Mvp)] = 77;
  CHECK(!vrMatchDeserializeSnapshot(bad.data(), uint32_t(bad.size()), read));
  auto invalid = state.snapshot();
  invalid.players[0].currentStreak = 2;
  CHECK(!vrMatchSerializeSnapshot(invalid, bad));
  state.reset();
  CHECK(medal(state.snapshot(), VrMatchMedal::Mvp) == VrMatchNoMedalWinner);
}

TEST_CASE(match_medals_rejects_friendly_headshots_and_counts_timer_finish) {
  auto state = activeMatch(VrMatchMode::TeamDeathmatch);
  const auto& snapshot = state.snapshot();
  uint8_t sameSide = snapshot.players[2].team == snapshot.players[0].team ? 0 : 1;
  CHECK(!state.recordHeadshot(sameSide, VrMatchBotIdFirst));
  CHECK(state.recordKill(0, 1));
  CHECK(state.recordKill(0, 1));
  CHECK(state.recordDeath(0));
  state.tick(1000.0f);
  CHECK(state.snapshot().phase == VrMatchPhase::Finished);
  CHECK(medal(state.snapshot(), VrMatchMedal::BestStreak) == 0);
  CHECK(player(state, 0).bestStreak == 2);
  CHECK(medal(state.snapshot(), VrMatchMedal::MostHeadshots) == VrMatchNoMedalWinner);
}

TEST_CASE(match_medals_accepts_confirmed_final_hit_only_with_host_grace) {
  auto state = activeMatch(VrMatchMode::FreeForAll, 1);
  CHECK(state.recordKill(0, 1));
  CHECK(state.snapshot().phase == VrMatchPhase::Finished);
  CHECK(!state.recordHeadshot(0, 1));
  CHECK(state.recordHeadshot(0, 1, true));
  CHECK(medal(state.snapshot(), VrMatchMedal::MostHeadshots) == 0);
  CHECK(player(state, 0).headshots == 1);
  std::vector<uint8_t> bytes;
  CHECK(vrMatchSerializeSnapshot(state.snapshot(), bytes));
  VrMatchSnapshot received;
  CHECK(vrMatchDeserializeSnapshot(bytes.data(), uint32_t(bytes.size()), received));
  CHECK(medal(received, VrMatchMedal::MostHeadshots) == 0);
}
