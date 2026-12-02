/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2023 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#include "GOFont.h"

#include <wx/gdicmn.h>

GOFont::GOFont() : m_Points(0), m_IsFontReady(false), m_Scale(0) {}

void GOFont::PrepareFont() const {
  if (!m_IsFontReady) {
    m_Font = *wxNORMAL_FONT;
    m_Name = wxEmptyString;
    for (const wxString &name : m_RequestedNames) {
      wxFont newFont = m_Font;

      if (newFont.SetFaceName(name)) {
        m_Font = newFont;
        m_Name = name;
      }
    }
    if (m_Points)
      m_Font.SetPointSize(m_Points);
    m_IsFontReady = true;
  }
}

const wxString &GOFont::GetName() const {
  PrepareFont();
  return m_Name;
}

void GOFont::SetName(const wxString &name) {
  if (name == wxEmptyString)
    return;
  m_RequestedNames.push_back(name);
  m_IsFontReady = false;
  m_Scale = 0;
}

void GOFont::SetPoints(unsigned points) {
  m_Points = points;
  m_IsFontReady = false;
  m_Scale = 0;
}

wxFont GOFont::GetFont(double scale) {
  PrepareFont();
  if (m_Scale != scale) {
    m_ScaledFont = m_Font;
    m_ScaledFont.SetPointSize(m_Points * scale);
    m_Scale = scale;
  }
  return m_ScaledFont;
}
