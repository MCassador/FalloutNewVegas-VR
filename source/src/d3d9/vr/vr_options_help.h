#pragma once

#include <string>

namespace dxvk {

  /// 04/12: a short description (UTF-8) of the VR menu's row whose label is shown as \p shownLabel, or nullptr (vr_options_help.cpp)
  const char* vrOptionsHelp(const std::string& shownLabel);

}
