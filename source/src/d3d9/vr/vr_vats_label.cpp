#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_vats_label.h"
#include "vr_math.h"

#include <algorithm>

namespace dxvk {

  namespace {

    constexpr uint32_t ImageWidth  = 320;
    constexpr uint32_t ImageHeight = 200;
    // Its width at a metre from the eyes, growing with the distance so it reads the same (m), at most this
    constexpr float    WidthPerMetre = 0.10f;
    constexpr float    MostWidth     = 0.9f;
    constexpr float    MaxPitch      = 1.05f;

    const VrColour Box = { 0.0f, 0.0f, 0.0f, 0.55f };

    // As V.A.T.S.'s: the name on top, a box below it with the chance's bar and its percentage
    void paint(VrPaintList& list, const std::string& name, int32_t percent, const VrColour& colour, const VrPaintFont* font) {
      float w = float(list.width()), h = float(list.height());
      list.clear();

      if (font)
        list.drawTextBlock(*font, name, 0.5f * w, 0.18f * h, 0.98f * w, 1.0f, 0.6f, 1, colour);

      float left = 0.18f * w, right = 0.82f * w, top = 0.36f * h, bottom = 0.96f * h, line = 0.025f * h;
      list.fillRect(left, top, right, bottom, Box);
      list.fillRect(left, top, right, top + line, colour);
      list.fillRect(left, bottom - line, right, bottom, colour);
      list.fillRect(left, top, left + line, bottom, colour);
      list.fillRect(right - line, top, right, bottom, colour);

      float fill = std::clamp(float(percent) / 100.0f, 0.0f, 1.0f);
      list.fillRect(left + 3.0f * line, top + 3.0f * line, left + 3.0f * line + (right - left - 6.0f * line) * fill,
        top + 9.0f * line, colour);

      if (font)
        list.drawTextBlock(*font, std::to_string(percent) + "%", 0.5f * w, 0.76f * h, 0.6f * w, 1.0f, 0.6f, 1, colour);
    }

  }


  VrVatsLabel::VrVatsLabel(VrPainter& painter, IVRBackend& backend, VrGameImages& images)
  : m_panel(painter, backend, VrPanelId::VatsLabel),
    m_list(ImageWidth, ImageHeight),
    m_images(images) { }


  void VrVatsLabel::show(const VrPose& head, const VrVector3& at, const std::string& name, int32_t percent) {
    if (m_failed)
      return;

    if (!m_drawn || name != m_name || percent != m_percent) {
      paint(m_list, name, percent, VrGameImages::hudColour(), m_images.font());

      if (!m_panel.paint(m_list)) {
        Logger::err("VR: Failed to draw the V.A.T.S. label, it is not shown");
        m_failed = true;
        hide();
        return;
      }

      static uint32_t logs = 0;

      if (logs++ < 20)
        Logger::info(str::format("VR: Bullet time: the label '", name, "' ", percent, "%"));

      m_name    = name;
      m_percent = percent;
      m_drawn   = true;
    }

    // Beside the limb, a little towards the eyes and to their right, facing them
    float distance = vrLength(at - head.position);
    VrVector3 toEye = (head.position - at) * (1.0f / std::max(distance, 1e-3f));
    VrVector3 right = vrRotate(head.orientation, VrVector3 { 1.0f, 0.0f, 0.0f });
    float width = std::min(WidthPerMetre * std::max(distance, 0.5f), MostWidth);
    VrVector3 centre = at + toEye * (0.15f * std::min(distance, 3.0f)) + right * (0.7f * width);
    VrPose pose = vrComputePanelPoseTowards(head, centre, vrLength(centre - head.position), MaxPitch);
    pose.position = centre;
    m_panel.show(pose, width);
  }


  void VrVatsLabel::hide() {
    m_panel.hide();
  }

}
