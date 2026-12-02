/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#include "GOGUIManualBackground.h"

#include "config/GOConfigReader.h"
#include "model/GOManual.h"
#include "primitives/GODC.h"

#include "GOGUIDisplayMetrics.h"
#include "GOGUILayoutEngine.h"
#include "GOGUIPanel.h"
#include "GOGUISceneWriter.h"

GOGUIManualBackground::GOGUIManualBackground(
  GOGUIPanel *panel, unsigned manual_number)
  : GOGUIControl(panel, NULL), m_ManualNumber(manual_number) {}

void GOGUIManualBackground::Init(GOConfigReader &cfg, wxString group) {
  GOGUIControl::Init(cfg, group);
}

void GOGUIManualBackground::Load(GOConfigReader &cfg, wxString group) {
  GOGUIControl::Load(cfg, group);
}

void GOGUIManualBackground::Layout() {
  const GOGUILayoutEngine::MANUAL_RENDER_INFO &mri
    = m_layout->GetManualRenderInfo(m_ManualNumber);
  m_BoundingRect = wxRect(mri.x, mri.y, mri.width, mri.height);
  m_VRect = wxRect(
    m_layout->GetCenterX(), mri.y, m_layout->GetCenterWidth(), mri.height);
  m_VBackground.SetSourceImage(
    m_panel->GetWoodImage(m_metrics->GetKeyVertBackgroundImageNum()));
  m_HRect = wxRect(
    m_layout->GetCenterX(),
    mri.piston_y,
    m_layout->GetCenterWidth(),
    (!m_ManualNumber && m_metrics->HasExtraPedalButtonRow())
      ? 2 * m_metrics->GetButtonHeight()
      : m_metrics->GetButtonHeight());
  m_HBackground.SetSourceImage(
    m_panel->GetWoodImage(m_metrics->GetKeyHorizBackgroundImageNum()));
}

void GOGUIManualBackground::PrepareDraw(double scale, GOBitmap *background) {
  m_VBackground.BuildTileBitmap(scale, m_VRect, 0, 0, background);
  m_HBackground.BuildTileBitmap(scale, m_HRect, 0, 0, background);
}

void GOGUIManualBackground::Draw(GODC &dc) {
  dc.DrawBitmap(m_VBackground, m_VRect);
  dc.DrawBitmap(m_HBackground, m_HRect);
  GOGUIControl::Draw(dc);
}

void GOGUIManualBackground::WriteScene(GOGUISceneWriter &writer) {
  WriteSceneHeader(writer, wxT("manualBackground"));
  writer.Write(wxT("manualNumber"), m_ManualNumber);
  writer.BeginArray(wxT("tiles"));
  writer.BeginObject();
  writer.WriteRect(wxT("rect"), m_VRect);
  writer.WritePoint(wxT("tileOffset"), 0, 0);
  writer.WriteImage(wxT("image"), m_VBackground);
  writer.EndObject();
  writer.BeginObject();
  writer.WriteRect(wxT("rect"), m_HRect);
  writer.WritePoint(wxT("tileOffset"), 0, 0);
  writer.WriteImage(wxT("image"), m_HBackground);
  writer.EndObject();
  writer.EndArray();
}
