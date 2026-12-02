/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#include "GOGUISceneWriter.h"

#include <wx/arrstr.h>
#include <wx/dcmemory.h>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/intl.h>
#include <wx/log.h>

#include "gui/GOGuiImageCache.h"
#include "midi/objects/GOMidiObject.h"
#include "primitives/GOBitmap.h"
#include "primitives/GODC.h"
#include "primitives/GOFont.h"

#include "GOGUIPanel.h"
#include "GOOrganController.h"

static const unsigned SCENE_FORMAT = 1;

GOGUISceneWriter::GOGUISceneWriter(
  GOGuiImageCache &imageCache, bool isMeasuringText)
  : r_ImageCache(imageCache), m_FontScale(1) {
  if (isMeasuringText) {
    GOFont font;
    wxCoord cx, cy;

    mp_MeasureBitmap = std::make_unique<wxBitmap>(1, 1);
    mp_MeasureDC = std::make_unique<wxMemoryDC>();
    mp_MeasureDC->SelectObject(*mp_MeasureBitmap);
    // the same reference as GOGUIPanelWidget::initFont
    font.SetPoints(39);
    mp_MeasureDC->SetFont(font.GetFont(1));
    mp_MeasureDC->GetTextExtent(wxT("M"), &cx, &cy);
    m_FontScale = 62.0 / cy;
    mp_MeasureGODC = std::make_unique<GODC>(mp_MeasureDC.get(), 1, m_FontScale);
  }
}

GOGUISceneWriter::~GOGUISceneWriter() {
  mp_MeasureGODC.reset();
  if (mp_MeasureDC)
    mp_MeasureDC->SelectObject(wxNullBitmap);
}

wxString GOGUISceneWriter::quote(const wxString &str) {
  wxString res = wxT("\"");

  for (wxString::const_iterator it = str.begin(); it != str.end(); ++it) {
    const wxUniChar c = *it;

    if (c == wxT('"'))
      res += wxT("\\\"");
    else if (c == wxT('\\'))
      res += wxT("\\\\");
    else if (c == wxT('\n'))
      res += wxT("\\n");
    else if (c == wxT('\t'))
      res += wxT("\\t");
    else if (c.GetValue() < 0x20)
      res += wxString::Format(wxT("\\u%04x"), (unsigned)c.GetValue());
    else
      res += c;
  }
  res += wxT("\"");
  return res;
}

void GOGUISceneWriter::WriteKey(const wxString &key) {
  if (!m_IsFirstStack.empty()) {
    if (!m_IsFirstStack.back())
      m_Out += wxT(",");
    m_IsFirstStack.back() = false;
    m_Out += wxT("\n");
    m_Out += wxString(wxT(' '), m_IsFirstStack.size() * 2);
  }
  if (!key.IsEmpty())
    m_Out += quote(key) + wxT(": ");
}

void GOGUISceneWriter::WriteRaw(const wxString &key, const wxString &raw) {
  WriteKey(key);
  m_Out += raw;
}

void GOGUISceneWriter::BeginObject(const wxString &key) {
  WriteRaw(key, wxT("{"));
  m_IsFirstStack.push_back(true);
}

void GOGUISceneWriter::EndObject() {
  const bool isEmpty = m_IsFirstStack.back();

  m_IsFirstStack.pop_back();
  if (!isEmpty)
    m_Out += wxT("\n") + wxString(wxT(' '), m_IsFirstStack.size() * 2);
  m_Out += wxT("}");
}

void GOGUISceneWriter::BeginArray(const wxString &key) {
  WriteRaw(key, wxT("["));
  m_IsFirstStack.push_back(true);
}

void GOGUISceneWriter::EndArray() {
  const bool isEmpty = m_IsFirstStack.back();

  m_IsFirstStack.pop_back();
  if (!isEmpty)
    m_Out += wxT("\n") + wxString(wxT(' '), m_IsFirstStack.size() * 2);
  m_Out += wxT("]");
}

void GOGUISceneWriter::Write(const wxString &key, const wxString &value) {
  WriteRaw(key, quote(value));
}

void GOGUISceneWriter::Write(const wxString &key, const char *value) {
  Write(key, wxString::FromUTF8(value));
}

void GOGUISceneWriter::Write(const wxString &key, int value) {
  WriteRaw(key, wxString::Format(wxT("%d"), value));
}

void GOGUISceneWriter::Write(const wxString &key, unsigned value) {
  WriteRaw(key, wxString::Format(wxT("%u"), value));
}

void GOGUISceneWriter::Write(const wxString &key, bool value) {
  WriteRaw(key, value ? wxT("true") : wxT("false"));
}

void GOGUISceneWriter::Write(const wxString &key, double value) {
  WriteRaw(key, wxString::FromCDouble(value));
}

void GOGUISceneWriter::WriteRect(const wxString &key, const wxRect &rect) {
  WriteRaw(
    key,
    wxString::Format(
      wxT("[%d, %d, %d, %d]"),
      rect.GetX(),
      rect.GetY(),
      rect.GetWidth(),
      rect.GetHeight()));
}

void GOGUISceneWriter::WritePoint(const wxString &key, int x, int y) {
  WriteRaw(key, wxString::Format(wxT("[%d, %d]"), x, y));
}

void GOGUISceneWriter::WriteColour(
  const wxString &key, const wxColour &colour) {
  Write(key, colour.GetAsString(wxC2S_HTML_SYNTAX));
}

void GOGUISceneWriter::WriteNull(const wxString &key) {
  WriteRaw(key, wxT("null"));
}

void GOGUISceneWriter::WriteImage(const wxString &key, const GOBitmap &bitmap) {
  const wxImage *pImage = bitmap.GetSourceImage();

  if (pImage) {
    auto found = m_ImageIds.find(pImage);
    unsigned id;

    if (found != m_ImageIds.end())
      id = found->second;
    else {
      id = m_Images.size();
      m_ImageIds[pImage] = id;
      m_Images.push_back(pImage);
    }
    Write(key, id);
  } else
    WriteNull(key);
}

void GOGUISceneWriter::WriteText(
  const wxString &key,
  const wxString &text,
  const wxRect &rect,
  const wxColour &colour,
  GOFont &font,
  unsigned breakWidth,
  bool isAlignTop) {
  BeginObject(key);
  Write(wxT("text"), text);
  WriteRect(wxT("rect"), rect);
  WriteColour(wxT("colour"), colour);
  if (!mp_MeasureGODC) {
    BeginObject(wxT("font"));
    // GOFont::GetName() needs a display: the renderer picks the last name
    // whose face exists
    BeginArray(wxT("names"));
    for (const wxString &name : font.GetRequestedNames())
      Write(wxEmptyString, name);
    EndArray();
    Write(wxT("points"), font.GetPoints());
    EndObject();
    Write(wxT("breakWidth"), breakWidth);
    Write(wxT("isAlignTop"), isAlignTop);
    EndObject();
    return;
  }

  const wxString wrapped
    = mp_MeasureGODC->GetWrappedText(text, font, breakWidth);
  const wxFont wxf = font.GetFont(m_FontScale);

  BeginObject(wxT("font"));
  Write(wxT("name"), font.GetName());
  Write(wxT("points"), font.GetPoints());
  Write(wxT("face"), wxf.GetFaceName());
  Write(wxT("scaledPoints"), wxf.GetPointSize());
  Write(wxT("isBold"), wxf.GetWeight() >= wxFONTWEIGHT_BOLD);
  EndObject();
  Write(wxT("breakWidth"), breakWidth);
  Write(wxT("isAlignTop"), isAlignTop);
  BeginArray(wxT("lines"));
  for (const wxString &line : wxSplit(wrapped, wxT('\n'), 0)) {
    const wxSize extent = mp_MeasureGODC->GetLineExtent(line);

    BeginObject();
    Write(wxT("text"), line);
    Write(wxT("width"), extent.GetWidth());
    Write(wxT("height"), extent.GetHeight());
    EndObject();
  }
  EndArray();
  EndObject();
}

void GOGUISceneWriter::WriteControl(
  const wxString &key, GOMidiObject *pObject) {
  if (pObject) {
    BeginObject(key);
    Write(wxT("type"), pObject->GetMidiTypeCode());
    Write(wxT("group"), pObject->GetGroup());
    Write(wxT("name"), pObject->GetName());
    EndObject();
  } else
    WriteNull(key);
}

void GOGUISceneWriter::Reset() {
  m_Out.Clear();
  m_IsFirstStack.clear();
}

void GOGUISceneWriter::WriteOrganObject(
  GOOrganController &organController, bool withImageFiles) {
  BeginObject();
  Write(wxT("format"), SCENE_FORMAT);
  Write(wxT("organ"), organController.GetOrganName());
  if (mp_MeasureGODC)
    Write(wxT("fontScale"), m_FontScale);
  BeginArray(wxT("panels"));
  for (unsigned nPanels = organController.GetPanelCount(), panelI = 0;
       panelI < nPanels;
       panelI++) {
    BeginObject();
    Write(wxT("index"), panelI);
    organController.GetPanel(panelI)->WriteScene(*this);
    EndObject();
  }
  EndArray();
  BeginArray(wxT("images"));
  for (unsigned nImages = m_Images.size(), imageI = 0; imageI < nImages;
       imageI++) {
    const wxImage &image = *m_Images[imageI];
    wxString name, mask;

    r_ImageCache.FindImageNames(&image, name, mask);
    BeginObject();
    Write(wxT("id"), imageI);
    Write(wxT("source"), name);
    Write(wxT("mask"), mask);
    Write(wxT("isBuiltIn"), name.StartsWith(wxT(GOBitmapPrefix)));
    Write(wxT("width"), image.GetWidth());
    Write(wxT("height"), image.GetHeight());
    Write(wxT("hasAlpha"), image.HasAlpha());
    if (withImageFiles)
      Write(wxT("file"), wxString::Format(wxT("images/%04u.png"), imageI));
    EndObject();
  }
  EndArray();
  EndObject();
  m_Out += wxT("\n");
}

bool GOGUISceneWriter::WriteOrgan(
  GOOrganController &organController, const wxString &dirName) {
  const wxString imageDirName
    = dirName + wxFileName::GetPathSeparator() + wxT("images");
  bool isOk = wxFileName::DirExists(imageDirName)
    || wxFileName::Mkdir(imageDirName, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL);

  Reset();
  WriteOrganObject(organController, true);
  for (unsigned nImages = m_Images.size(), imageI = 0; isOk && imageI < nImages;
       imageI++) {
    const wxString fileName = wxString::Format(wxT("images/%04u.png"), imageI);

    if (!m_Images[imageI]->SaveFile(
          dirName + wxFileName::GetPathSeparator() + fileName,
          wxBITMAP_TYPE_PNG)) {
      wxLogError(_("Cannot write %s"), fileName);
      isOk = false;
    }
  }
  if (isOk) {
    wxFile file;

    isOk = file.Create(
             dirName + wxFileName::GetPathSeparator() + wxT("scene.json"), true)
      && file.Write(m_Out, wxConvUTF8) && file.Close();
  }
  return isOk;
}

wxString GOGUISceneWriter::BuildScene(GOOrganController &organController) {
  Reset();
  WriteOrganObject(organController, false);
  return m_Out;
}

wxString GOGUISceneWriter::BuildElement(
  GOGUIPanel &panel, unsigned panelIndex, unsigned elementIndex) {
  Reset();
  BeginObject();
  Write(wxT("panel"), panelIndex);
  BeginObject(wxT("element"));
  panel.WriteElementScene(*this, elementIndex);
  EndObject();
  EndObject();
  return m_Out;
}
