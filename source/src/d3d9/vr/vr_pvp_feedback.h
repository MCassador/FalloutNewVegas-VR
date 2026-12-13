#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "vr_game_images.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 16/11 (PvP: hit/kill markers, death cam, teammate outline), each behind its own key
   *
   * d3d9.vrPvpHitMarkers (True): our shot on an enemy of the match (a player or a bot; TDM: the other team, FFA: anyone),
   * seen in the game's hit marks (vr_decals' hook, the shooter us): a small "x" where it hit for 0.15 s and a short tick
   * (made here, the system's sound output); the head (the game's parts 1, 2, 13): amber and a higher tick. Our kill (the
   * host's kill feed: we the killer): a bigger red "x" for 0.35 s and a two-tone sound; a kill whose last hit was to the
   * head: the headshot's. d3d9.vrPvpHitMarkerVolume (0.5).
   *
   * d3d9.vrPvpDeathCam (True): our death in a running match: for 2.5 s a card fixed in the room in front of us (faded in
   * and out, no camera move: the get-up and respawn untouched) with "ABATIDO POR <name>", his weapon and where he is
   * (ahead / left / right / behind, metres), and a red plate over the killer's head. The PvP death screen opens after it.
   *
   * d3d9.vrPvpTeamOutline (True): TDM: every teammate (humans and bots, ourselves not) given the game's own effect shader
   * d3d9.vrPvpTeamOutlineShader (FalloutNV.esm's LifeDetected, 0x146) by PlayMagicShaderVisuals; taken off (sms) when no
   * more a teammate, dead, or out of the match. Checked each second (a new 3D after a respawn: applied again).
   */
  void vrPvpFeedbackConfigure(bool hitMarkers, float volume, bool deathCam, bool teamOutline, uint32_t outlineShader);

  /// The game's hit marks on an actor (vr_decals' hook, before vrPvpBeforeHitMarks)
  void vrPvpFeedbackHit(uintptr_t actor, const uint8_t* hitData);

  /// A kill of the match's kill feed (host and guests: vr_net), with the killer's name and weapon
  void vrPvpFeedbackKill(uint8_t killer, uint8_t victim, const std::string& killerName, const std::string& weapon);

  /// 17/11 (d3d9.vrPvpBulletWhiz): a shot by someone else (a projectile made, another player's round heard): if it is an
  /// enemy's in a PvP match and passes within 1 m of our head without hitting, the game's own FXBulletWhiz where it passed.
  /// Any thread (queued; played in update)
  void vrPvpFeedbackShot(uintptr_t shooter, const VrVector3& from, const VrVector3& way);
  void vrPvpFeedbackWhizConfigure(bool on);
  /// 17/11 (d3d9.vrPvpBackstab): a blade blow from behind an enemy kills (NVCoop API 23), its own sound, the medal
  void vrPvpFeedbackBackstabConfigure(bool on);

  /// 16/11: this round's (or the last finished round's) projectiles fired and those that hit an enemy; false none yet
  bool vrPvpFeedbackRoundAccuracy(uint32_t& shots, uint32_t& hits);

  class VrPvpFeedback {

  public:

    VrPvpFeedback(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    /// Each frame in game (the game's thread): the markers, the death card, the outline's check
    void update(const VrPose& head, const VrPose* aim, const std::function<VrVector3(const VrVector3&)>& toTracking,
                bool english, const VrPose* hands[2] = nullptr, const bool grips[2] = nullptr);

    void hide();

    /// The death card is showing: the PvP death screen waits for it
    bool deathCamBusy() const;

  private:

    VrGameImages& m_images;
    VrPaintList   m_markerList;
    VrPaintList   m_cardList;
    VrPaintList   m_tagList;
    std::unique_ptr<VrPaintPanel> m_marker;
    std::unique_ptr<VrPaintPanel> m_card;
    std::unique_ptr<VrPaintPanel> m_tag;
    // 16/11 King of the Hill: the zone's ring (flat on the ground) and its label
    VrPaintList   m_zoneList;
    VrPaintList   m_zoneLabelList;
    std::unique_ptr<VrPaintPanel> m_zone;
    std::unique_ptr<VrPaintPanel> m_zoneLabel;
    std::string   m_zoneDrawn, m_zoneLabelDrawn;
    void updateZone(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking, bool english);
    // 17/11 Capture the Flag: the flags and bases drawn, a grip at a flag touches it
    VrPaintList   m_flagList;
    VrPaintList   m_baseList;
    std::unique_ptr<VrPaintPanel> m_flag[2];
    std::unique_ptr<VrPaintPanel> m_base[2];
    std::string   m_flagDrawn[2], m_baseDrawn[2];
    bool          m_gripWas[2] = { };
    void updateCtf(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking, bool english,
                   const VrPose* hands[2], const bool grips[2]);
    // 17/11: a soft glow round a protected teammate (spawn protection), team-coloured, one panel each for up to three
    VrPaintList   m_glowList;
    std::unique_ptr<VrPaintPanel> m_glow[3];
    std::string   m_glowDrawn[3];
    uint32_t      m_glowSaid = 0xFFFFFFFF;
    void updateGlow(const VrPose& head, const std::function<VrVector3(const VrVector3&)>& toTracking);
    std::string   m_markerDrawn, m_cardDrawn, m_tagDrawn;

    uint32_t  m_hitSeen = 0, m_killSeen = 0, m_deathSeen = 0;
    uint64_t  m_markerUntil = 0;
    int       m_markerKind = 0;
    VrVector3 m_markerWorld = { };
    bool      m_markerHasWorld = false;

    uint64_t  m_deathStart = 0;
    bool      m_wasDown = false;
    VrPose    m_cardPose = { };
    uint32_t  m_outlineAt = 0;
    bool      m_warm = false;
  };

}
