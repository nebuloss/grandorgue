/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2023 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#ifndef GOFONT_H
#define GOFONT_H

#include <vector>

#include <wx/font.h>
#include <wx/string.h>

/**
 * A panel font: wxNORMAL_FONT with the face names asked for (a name only
 * sticks when the face exists) and a size in points.
 *
 * The wxFont is only made when it is needed (GetFont, GetName): building
 * wxNORMAL_FONT or checking a face name needs a display on GTK, and the
 * engine library loads panels without one.
 */
class GOFont {
private:
  std::vector<wxString> m_RequestedNames;
  unsigned m_Points;
  mutable bool m_IsFontReady;
  mutable wxFont m_Font;
  mutable wxString m_Name;
  wxFont m_ScaledFont;
  double m_Scale;

  void PrepareFont() const;

public:
  GOFont();

  /**
   * @return the last name asked for whose face exists, or empty
   */
  const wxString &GetName() const;
  /**
   * @return the names asked for, in order, whether their faces exist or not
   */
  const std::vector<wxString> &GetRequestedNames() const {
    return m_RequestedNames;
  }
  void SetName(const wxString &name);
  unsigned GetPoints() const { return m_Points; }
  void SetPoints(unsigned points);
  wxFont GetFont(double scale);
};

#endif
