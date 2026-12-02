/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2023 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#ifndef GOSTDPATH_H
#define GOSTDPATH_H

#include <wx/string.h>

class GOStdPath {
public:
  static void InitLocaleDir();
  /**
   * The installation prefix (with bin/, lib/ and share/ below it). By
   * default the parent of the executable's directory; a library loaded by
   * another program sets it from its own location.
   */
  static wxString GetBaseDir();
  static void SetBaseDir(const wxString &baseDir);
  static wxString GetResourceDir();
  static wxString GetConfigDir();
  static wxString GetDocumentDir();
  static wxString GetGrandOrgueDir();
  static wxString GetGrandOrgueSubDir(const wxString &subdir);
};

#endif
