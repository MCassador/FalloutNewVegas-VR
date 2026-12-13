#pragma once

#include <string>
#include <vector>

#include "vr_game_images.h"
#include "vr_net.h"
#include "vr_match_mode.h"
#include "vr_paint_panel.h"

namespace dxvk {

  /**
   * \brief 11/11 (user: "a server list like MODWVR's", screenshots of its terminal): the co-op rooms found (DHT + LAN) on a
   *    RobCo terminal panel in front of the head, amber on black, pointed at with the controllers' lasers: a room picked
   *    and ENTRAR joins it (New Vegas Co-op's own Join Co-op, its JoinAddress set first), HOSPEDAR runs the co-op's Host
   *    Co-op, PROCURAR DE NOVO looks again, B closes it. Opened by the main menu's "Salas Online" and the VR menu's Online
   *    tab. Our own drawing and texts (Portuguese or English as the VR menu's); every step logged ("VR: Net: Lobby screen: ...").
   */
  class VrNetLobbyScreen {

  public:

    VrNetLobbyScreen(VrPainter& painter, IVRBackend& backend, VrGameImages& images);

    bool isOpen() const {
      return m_open;
    }

    /// It can be shown: a font to write with and no failure to draw it so far
    bool usable();

    /// Opens it in front of the head (tracking space); \p from said in the log
    void open(const VrPose& head, const std::string& from);

    void close(const char* why);

    /**
     * \brief Each frame while open: the hands' lasers on it, their triggers, B
     *
     * \param [in] aims Each controller's aim pose (tracking space), nullptr without it
     * \param [in] triggers Each one's trigger (or A) held
     * \param [in] back B held
     * \param [in] atMainMenu The game is at its main menu (where the co-op's Host and Join options are run)
     */
    void update(const VrPose* const aims[VrHandCount], const bool triggers[VrHandCount], bool back, bool atMainMenu);

  private:

    VrPaintPanel   m_panel;
    VrPaintList    m_list;
    IVRBackend&    m_backend;
    VrGameImages&  m_images;

    VrPose   m_pose;
    bool     m_open      = false;
    bool     m_failed    = false;
    bool     m_triggerWas[VrHandCount] = { true, true };
    bool     m_backWas   = true;
    bool     m_laser[VrHandCount]      = { false, false };
    uint32_t m_hand      = uint32_t(VrHand::Right);
    int32_t  m_hover     = -1;
    bool     m_atMainMenu = false;

    std::vector<VrNetRoom> m_rooms;
    // The room picked, by its address (the list is read again each second)
    std::string m_picked;
    uint32_t    m_refreshAt = 0;
    std::string m_myAddress;
    bool        m_hosting   = false;
    bool        m_searching = false;
    bool        m_joining   = false;
    std::string m_joinWhy;
    // A message of ours (an error, what was done) shown instead of the usual status until then
    std::string m_message;
    uint32_t    m_messageUntil = 0;
    std::string m_drawn;

    void refresh(bool force);

    void paint();

    int32_t hitAt(float x, float y) const;

    void press(int32_t target);

    void say(const std::string& message, uint32_t ms);

    std::string status() const;

    const VrNetRoom* pickedRoom() const;

  };

}
