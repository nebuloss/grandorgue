/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#ifndef GOGUISCENEWRITER_H
#define GOGUISCENEWRITER_H

#include <map>
#include <memory>
#include <vector>

#include <wx/bitmap.h>
#include <wx/colour.h>
#include <wx/gdicmn.h>
#include <wx/string.h>

class GOBitmap;
class GODC;
class GOFont;
class GOGUIPanel;
class GOGuiImageCache;
class GOMidiObject;
class GOOrganController;
class wxImage;
class wxMemoryDC;

/**
 * Writes the panels of a loaded organ as a scene: a JSON description of
 * every panel element (rects, images per state, texts, the engine object it
 * shows) and the images it refers to as PNG files. A renderer needs nothing
 * else to draw the panels like GrandOrgue does.
 *
 * Output: <dir>/scene.json and <dir>/images/NNNN.png. The JSON is built
 * with a small streaming writer: Begin/End calls nest objects and arrays,
 * and every value is written with a key inside an object or without one
 * inside an array.
 */
class GOGUISceneWriter {
private:
  GOGuiImageCache &r_ImageCache;
  wxString m_Out;
  std::vector<bool> m_IsFirstStack;
  std::map<const wxImage *, unsigned> m_ImageIds;
  std::vector<const wxImage *> m_Images;
  std::unique_ptr<wxBitmap> mp_MeasureBitmap;
  std::unique_ptr<wxMemoryDC> mp_MeasureDC;
  std::unique_ptr<GODC> mp_MeasureGODC;
  double m_FontScale;

  void WriteKey(const wxString &key);
  void WriteRaw(const wxString &key, const wxString &raw);
  void Reset();
  void WriteOrganObject(
    GOOrganController &organController, bool withImageFiles);

  static wxString quote(const wxString &str);

public:
  /**
   * @param isMeasuringText whether texts are broken into lines and measured
   *   with wx (needs a display). Without it, texts carry only what is needed
   *   to lay them out (string, rect, font name and size, break width) and
   *   fontScale is not written: the renderer measures them itself.
   */
  GOGUISceneWriter(GOGuiImageCache &imageCache, bool isMeasuringText = true);
  ~GOGUISceneWriter();

  void BeginObject(const wxString &key = wxEmptyString);
  void EndObject();
  void BeginArray(const wxString &key = wxEmptyString);
  void EndArray();

  void Write(const wxString &key, const wxString &value);
  void Write(const wxString &key, const char *value);
  void Write(const wxString &key, int value);
  void Write(const wxString &key, unsigned value);
  void Write(const wxString &key, bool value);
  void Write(const wxString &key, double value);
  void WriteRect(const wxString &key, const wxRect &rect);
  void WritePoint(const wxString &key, int x, int y);
  void WriteColour(const wxString &key, const wxColour &colour);
  void WriteNull(const wxString &key);

  /**
   * Writes the id of the bitmap's source image (or null if it has none) and
   * registers the image to be saved as images/<id>.png
   */
  void WriteImage(const wxString &key, const GOBitmap &bitmap);

  /**
   * Writes a text drawn by GODC::DrawText, with the lines it breaks into and
   * their extents measured with wx at scale 1
   */
  void WriteText(
    const wxString &key,
    const wxString &text,
    const wxRect &rect,
    const wxColour &colour,
    GOFont &font,
    unsigned breakWidth,
    bool isAlignTop);

  /**
   * Writes the engine object a control shows and drives
   */
  void WriteControl(const wxString &key, GOMidiObject *pObject);

  /**
   * Writes all panels of the organ and their images into dirName
   * @return whether everything was written
   */
  bool WriteOrgan(GOOrganController &organController, const wxString &dirName);

  /**
   * @return the scene of all panels as JSON, without writing image files.
   *   The images keep their ids across calls (see GetImage)
   */
  wxString BuildScene(GOOrganController &organController);

  /**
   * @return {"panel": panelIndex, "element": {...}} as JSON, the element
   *   written as in BuildScene
   */
  wxString BuildElement(
    GOGUIPanel &panel, unsigned panelIndex, unsigned elementIndex);

  unsigned GetImageCount() const { return m_Images.size(); }
  const wxImage *GetImage(unsigned id) const {
    return id < m_Images.size() ? m_Images[id] : nullptr;
  }
};

#endif
