/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2023 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#ifndef GODC_H
#define GODC_H

#include <wx/gdicmn.h>
#include <wx/string.h>

class GOBitmap;
class GOFont;
class wxDC;
class wxColour;
class wxRect;

class GODC {
private:
  wxDC *m_DC;
  double m_Scale;
  double m_FontScale;

  wxString WrapText(const wxString &string, unsigned width);

public:
  GODC(wxDC *dc, double scale, double fontScale);

  void DrawBitmap(GOBitmap &bitmap, const wxRect &target);
  void DrawText(
    const wxString &text,
    const wxRect &rect,
    const wxColour &color,
    GOFont &font,
    unsigned text_width,
    bool top = false);

  wxRect ScaleRect(const wxRect &rect);

  /**
   * Breaks the text into lines the way DrawText does
   * @param text the text to break
   * @param font the font the text is drawn with (scaled like DrawText does)
   * @param textWidth the break width in unscaled panel pixels
   * @return the text with a '\n' between the lines
   */
  wxString GetWrappedText(
    const wxString &text, GOFont &font, unsigned textWidth);

  /**
   * Measures one line of text with the font of the last GetWrappedText call
   * @param text the line
   * @return its extent in scaled pixels
   */
  wxSize GetLineExtent(const wxString &text);
};

#endif
