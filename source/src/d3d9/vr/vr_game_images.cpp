#include <vector>

#include "../../util/log/log.h"
#include "../../util/util_string.h"

#include "vr_game_addresses.h"
#include "vr_game_file.h"
#include <cstring>

#include "vr_game_images.h"

namespace dxvk {

  namespace {

    // The game's HUD fonts, then the console's, which is known to read;
    // each font's first texture is named after it
    constexpr const char* Fonts[] = {
      "Data\\Textures\\Fonts\\Monofonto_Large",
      "Data\\Textures\\Fonts\\Glow_Monofonto_Medium",
      "Data\\Textures\\Fonts\\Fixedsys_Comp_uniform_width",
    };

    // The amber of the game's default HUD
    constexpr uint32_t DefaultHudColour = 0xFFB642FFu;

    bool readImage(const std::string& path, VrImage& image) {
      std::vector<uint8_t> data;

      if (!VrGameFile::read(path.c_str(), VrGame::ArchiveTextures, data)) {
        Logger::warn(str::format("VR: The file ", path, " was not found or not read"));
        return false;
      }

      // 08/11: the file's name before it, as some archives keep it
      const uint8_t* start = data.data();
      size_t         size  = data.size();

      if (size > 300 && std::memcmp(start, "DDS ", 4) != 0 && std::memcmp(start + start[0] + 1, "DDS ", 4) == 0) {
        size  -= start[0] + 1u;
        start += start[0] + 1u;
      }

      if (!vrDecodeDds(start, size, image)) {
        Logger::warn(str::format("VR: The file ", path, " was read, ", size, " bytes starting ", uint32_t(start[0]), " ", uint32_t(start[1]), " ",
          uint32_t(start[2]), " ", uint32_t(start[3]), ", but is no picture that can be read"));
        return false;
      }

      return true;
    }

    // A font's .tex: its width and height (32 bits each), then its pixels, 4 bytes each with the alpha last
    bool readTex(const std::string& path, VrImage& image) {
      std::vector<uint8_t> data;

      if (!VrGameFile::read(path.c_str(), VrGame::ArchiveTextures, data) || data.size() < 8)
        return false;

      uint32_t width  = data[0] | (data[1] << 8) | (data[2] << 16) | (uint32_t(data[3]) << 24);
      uint32_t height = data[4] | (data[5] << 8) | (data[6] << 16) | (uint32_t(data[7]) << 24);

      if (!width || !height || width > 4096 || height > 4096 || data.size() < 8 + size_t(width) * height * 4)
        return false;

      image.width  = width;
      image.height = height;
      image.pixels.resize(size_t(width) * height);

      for (size_t i = 0; i < image.pixels.size(); i++) {
        const uint8_t* p = &data[8 + i * 4];
        image.pixels[i] = (uint32_t(p[3]) << 24) | (uint32_t(p[0]) << 16) | (uint32_t(p[1]) << 8) | p[2];
      }

      Logger::info(str::format("VR: The font's glyphs are read from its own ", path, " (", width, "x", height, ")"));
      return true;
    }

  }


  const VrImage* VrGameImages::picture(const std::string& path) {
    if (path.empty() || m_missing.count(path))
      return nullptr;

    auto found = m_pictures.find(path);

    if (found != m_pictures.end())
      return &found->second;

    VrImage image;

    if (!readImage("Data\\Textures\\" + path, image)) {
      Logger::warn(str::format("VR: The interface picture '", path, "' could not be read"));
      m_missing[path] = true;
      return nullptr;
    }

    return &m_pictures.emplace(path, std::move(image)).first->second;
  }


  const VrPaintFont* VrGameImages::font() {
    if (m_fontRead)
      return m_fontLoaded ? &m_font : nullptr;

    m_fontRead = true;

    for (const char* name : Fonts) {
      std::string base = name;
      std::vector<uint8_t> data;

      // 25/10 (letters broken up on BT's map screen): a font replaced by loose files (a translation) brings its
      // glyphs in <name>.tex, which the game draws it with: the original _0_Lod_A.dds has them elsewhere
      if (VrGameFile::read((base + ".fnt").c_str(), VrGame::ArchiveTextures, data)
       && m_font.metrics.parse(data.data(), data.size())
       && (readTex(base + ".tex", m_font.glyphs) || readImage(base + "_0_Lod_A.dds", m_font.glyphs))) {
        Logger::info(str::format("VR: The VR panels write with the font '", base, "'"));
        m_fontLoaded = true;
        return &m_font;
      }
    }

    Logger::warn("VR: None of the game's fonts could be read, the VR panels show no text");
    return nullptr;
  }


  VrColour VrGameImages::hudColour() {
    auto setting = reinterpret_cast<const uint8_t*>(VrGame::HudColorSetting);
    uint32_t rgba = *reinterpret_cast<const uint32_t*>(setting + VrGame::SettingValue);

    // A colour the player cannot have chosen: the setting is not loaded
    if ((rgba & 0xFF) == 0)
      rgba = DefaultHudColour;

    return VrColour::fromRgba(rgba | 0xFFu);
  }

}
