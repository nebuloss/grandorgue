/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#ifndef GOGUIIMAGECACHE_H
#define GOGUIIMAGECACHE_H

#include <wx/image.h>
#include <wx/string.h>

#include "ptrvector.h"

class GOFileStore;

class GOGuiImageCache {
private:
  static const wxString WX_EMPTY_STRING;

  const GOFileStore &r_FileStore;
  ptr_vector<const wxImage> m_images;
  std::vector<wxString> m_filenames;
  std::vector<wxString> m_masknames;

  const wxImage *FindImage(
    const wxString &filename, const wxString &maskname) const;

  bool LoadImageFromFile(const wxString &filename, wxImage &image);

  void RegisterImage(
    const wxString &filename, const wxString &maskname, wxImage *pImage);

public:
  GOGuiImageCache(const GOFileStore &fileStore);

  const wxImage *GetWoodImage(unsigned woodImageNum) const;

  void Cleanup() {
    m_images.clear();
    m_filenames.clear();
    m_masknames.clear();
  };

  const wxImage *LoadImage(
    const wxString &filename, const wxString &maskName = WX_EMPTY_STRING);

  /**
   * Finds the file and mask names an image of this cache was loaded from
   * @param pImage an image returned by LoadImage or GetWoodImage
   * @param outFilename the image file name (built-in images start with
   *   GOBitmapPrefix)
   * @param outMaskname the mask file name, empty if none
   * @return whether the image belongs to the cache
   */
  bool FindImageNames(
    const wxImage *pImage, wxString &outFilename, wxString &outMaskname) const;
};

#endif
