/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#include "GOMidiRtPortFactory.h"

#include <wx/intl.h>
#include <wx/log.h>
#include <wx/regex.h>

#include <vector>

#include "GOMidiPortFactory.h"
#include "GOMidiRtInPort.h"
#include "GOMidiRtOutPort.h"

const wxString GOMidiRtPortFactory::PORT_NAME = wxT("Rt");

static std::vector<RtMidi::Api> apis;
static bool hasApisPopulated = false;

GOMidiRtPortFactory::GOMidiRtPortFactory()
  : m_AlsaDevnamePattern("([^:]+):([^:]+) ([0-9]+:[0-9]+)"),
    // Client Name:Port Name ClientNum:PortNum
    m_JackDevnamePattern(
      "Midi-Bridge:([^:]+):\\(([a-z]+)_([0-9]+)\\) ([^:-]+)(-[0-9]+)?$"),
    // Midi-Bridge:Client Name:(direction_num)) Port Name{-Num}
    m_WinMmDevnamePattern("([^:]+) ([0-9]+)$")
// Device Name PortNum
{
  if (!hasApisPopulated) {
    RtMidi::getCompiledApi(apis);
    hasApisPopulated = true;
  }
}

GOMidiRtPortFactory::~GOMidiRtPortFactory() {
  for (std::map<RtMidi::Api, RtMidiOut *>::iterator it = m_RtMidiOuts.begin();
       it != m_RtMidiOuts.end();
       it++) {
    RtMidiOut *const pRtMidi = it->second;

    if (pRtMidi != NULL) {
      it->second = NULL;
      delete pRtMidi;
    }
  }
  m_RtMidiOuts.clear();

  for (std::map<RtMidi::Api, RtMidiIn *>::iterator it = m_RtMidiIns.begin();
       it != m_RtMidiIns.end();
       it++) {
    RtMidiIn *const pRtMidi = it->second;

    if (pRtMidi != NULL) {
      it->second = NULL;
      delete pRtMidi;
    }
  }
  m_RtMidiIns.clear();
}

static GOMidiRtPortFactory *instance = NULL;

GOMidiRtPortFactory *GOMidiRtPortFactory::getInstance() {
  if (!instance)
    instance = new GOMidiRtPortFactory();
  return instance;
}

void GOMidiRtPortFactory::terminateInstance() {
  GOMidiRtPortFactory *oldInstance = instance;

  if (oldInstance) {
    instance = NULL;
    delete oldInstance;
  }
}

void GOMidiRtPortFactory::addMissingInDevices(
  GOMidiSystem *midi,
  const GOPortsConfig &portsConfig,
  ptr_vector<GOMidiPort> &ports) {

  for (unsigned i = 0; i < apis.size(); i++)
    try {
      const RtMidi::Api api = apis[i];
      const std::string apiName = RtMidi::getApiName(api);

      if (portsConfig.IsEnabled(PORT_NAME, apiName)) {
        RtMidiIn *&pRtMidiIn(m_RtMidiIns[api]);

        if (pRtMidiIn == NULL)
          pRtMidiIn
            = new RtMidiIn(api, std::string("GrandOrgueMidiIn-") + apiName);

        for (unsigned j = 0; j < pRtMidiIn->getPortCount(); j++) {
          const wxString deviceName
            = wxString::FromAscii(pRtMidiIn->getPortName(j).c_str());
          bool found = false;

          for (unsigned k = 0; k < ports.size(); k++) {
            GOMidiPort *const pOld = ports[k];

            if (pOld && pOld->IsEqualTo(PORT_NAME, apiName, deviceName)) {
              found = true;
              break;
            }
          }
          if (!found)
            ports.push_back(new GOMidiRtInPort(
              midi,
              api,
              deviceName,
              GetFullName(api, apiName, deviceName)));
        }
      }
    } catch (RtMidiError &e) {
      wxString error = wxString::FromAscii(e.getMessage().c_str());
      wxLogError(_("RtMidi error: %s"), error.c_str());
    }
}

void GOMidiRtPortFactory::addMissingOutDevices(
  GOMidiSystem *midi,
  const GOPortsConfig &portsConfig,
  ptr_vector<GOMidiPort> &ports) {

  for (unsigned i = 0; i < apis.size(); i++)
    try {
      const RtMidi::Api api = apis[i];
      const std::string apiName = RtMidi::getApiName(api);

      if (portsConfig.IsEnabled(PORT_NAME, apiName)) {
        RtMidiOut *&pRtMidiOut(m_RtMidiOuts[api]);

        if (pRtMidiOut == NULL)
          pRtMidiOut
            = new RtMidiOut(api, std::string("GrandOrgueMidiOut-") + apiName);

        for (unsigned j = 0; j < pRtMidiOut->getPortCount(); j++) {
          const wxString deviceName
            = wxString::FromAscii(pRtMidiOut->getPortName(j).c_str());
          bool found = false;

          for (unsigned k = 0; k < ports.size(); k++) {
            const GOMidiPort *const pOld = ports[k];

            if (pOld && pOld->IsEqualTo(PORT_NAME, apiName, deviceName)) {
              found = true;
              break;
            }
          }
          if (!found)
            ports.push_back(new GOMidiRtOutPort(
              midi,
              api,
              deviceName,
              GetFullName(api, apiName, deviceName)));
        }
      }
    } catch (RtMidiError &e) {
      wxString error = wxString::FromAscii(e.getMessage().c_str());
      wxLogError(_("RtMidi error: %s"), error.c_str());
    }
}

#ifdef __linux__
#include <alsa/asoundlib.h>
#include <climits>
#include <cstdlib>
#endif

#ifdef __linux__
/**
 * The USB port path ("4-1.1.2.2") of the sound card behind an ALSA
 * sequencer client, or empty when it is not a USB card. Identical devices
 * (two keyboards of the same model) have the same client and port names and
 * client numbers that follow the probe order; the port path tells them
 * apart for as long as they stay plugged into the same sockets.
 */
static wxString alsa_usb_path(long client) {
  snd_seq_t *seq = nullptr;
  int card = -1;

  if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_OUTPUT, SND_SEQ_NONBLOCK) < 0)
    return wxEmptyString;

  snd_seq_client_info_t *info;

  snd_seq_client_info_alloca(&info);
  if (snd_seq_get_any_client_info(seq, client, info) >= 0)
    card = snd_seq_client_info_get_card(info);
  snd_seq_close(seq);
  if (card < 0)
    return wxEmptyString;

  char resolved[PATH_MAX];
  const std::string link
    = "/sys/class/sound/card" + std::to_string(card) + "/device";

  if (!realpath(link.c_str(), resolved))
    return wxEmptyString;

  // .../usb4/4-1/4-1.1/4-1.1.2/4-1.1.2.2/4-1.1.2.2:1.0
  wxString iface = wxString::FromUTF8(resolved).AfterLast(wxT('/'));
  wxString path = iface.BeforeFirst(wxT(':'));

  if (path == iface || !path.Contains(wxT("-")))
    return wxEmptyString;
  return path;
}
#endif

wxString GOMidiRtPortFactory::GetUsbPath(
  RtMidi::Api api, const wxString &deviceName) {
#ifdef __linux__
  long client;

  if (
    api == RtMidi::Api::LINUX_ALSA && m_AlsaDevnamePattern.Matches(deviceName)
    && m_AlsaDevnamePattern.GetMatch(deviceName, 3)
         .BeforeFirst(wxT(':'))
         .ToLong(&client))
    return alsa_usb_path(client);
#endif
  return wxEmptyString;
}

wxString GOMidiRtPortFactory::GetFullName(
  RtMidi::Api api, const wxString &apiName, const wxString &deviceName) {
  const wxString usbPath = GetUsbPath(api, deviceName);

  return GOMidiPortFactory::getInstance().ComposeDeviceName(
    PORT_NAME,
    apiName,
    usbPath.IsEmpty() ? deviceName : deviceName + wxT(" usb-") + usbPath);
}

static bool hasApiNamesPopulated = false;
static std::vector<wxString> apiNames;

wxString GOMidiRtPortFactory::getApiName(RtMidi::Api api) {
  return wxString(RtMidi::getApiName(api));
}

const std::vector<wxString> &GOMidiRtPortFactory::getApis() {
  if (!hasApiNamesPopulated) {
    std::vector<RtMidi::Api> apiIndices;
    RtMidi::getCompiledApi(apiIndices);

    for (unsigned k = 0; k < apiIndices.size(); k++) {
      apiNames.push_back(getApiName(apiIndices[k]));
    }
    hasApiNamesPopulated = true;
  }
  return apiNames;
}

wxString GOMidiRtPortFactory::GetDefaultLogicalName(
  RtMidi::Api api, const wxString &deviceName, const wxString &fullName) {
  wxString logicalName;

  switch (api) {
  case RtMidi::Api::LINUX_ALSA:
    if (m_AlsaDevnamePattern.Matches(deviceName)) {
      const wxString usbPath = GetUsbPath(api, deviceName);

      logicalName = m_AlsaDevnamePattern.GetMatch(deviceName, 2);
      if (!usbPath.IsEmpty())
        logicalName += wxT(" usb-") + usbPath;
    }
    break;
  case RtMidi::Api::UNIX_JACK:
    if (m_JackDevnamePattern.Matches(deviceName))
      logicalName = m_JackDevnamePattern.GetMatch(deviceName, 4);
    break;
  case RtMidi::Api::WINDOWS_MM:
    if (m_WinMmDevnamePattern.Matches(deviceName))
      logicalName = m_WinMmDevnamePattern.GetMatch(deviceName, 1);
    break;
  default:
    break;
  }
  if (logicalName.IsEmpty())
    // by default logical name equals to the full physical name
    logicalName = fullName;
  else // add the api name to the logical name
    logicalName = GOMidiPortFactory::getInstance().ComposeDeviceName(
      PORT_NAME, getApiName(api), logicalName);
  return logicalName;
}

wxString GOMidiRtPortFactory::GetDefaultRegEx(
  RtMidi::Api api, const wxString &deviceName, const wxString &fullName) {
  wxString regEx;

  switch (api) {
  case RtMidi::Api::LINUX_ALSA:
    if (m_AlsaDevnamePattern.Matches(deviceName)) {
      const wxString usbPath = GetUsbPath(api, deviceName);

      // Client Name:Port Name, then the USB port of the card if any
      regEx = wxString::Format(
        wxT("%s:%s"),
        GOPortFactory::escapeRegex(
          m_AlsaDevnamePattern.GetMatch(deviceName, 1)),
        GOPortFactory::escapeRegex(
          m_AlsaDevnamePattern.GetMatch(deviceName, 2)));
      if (!usbPath.IsEmpty())
        regEx += wxT(" [0-9]+:[0-9]+ usb-")
          + GOPortFactory::escapeRegex(usbPath) + wxT("$");
    }
    break;
  case RtMidi::Api::UNIX_JACK:
    if (m_JackDevnamePattern.Matches(deviceName))
      // Midi-Bridge:Client Name:(direction_num)) Port Name
      regEx = wxString::Format(
        wxT("Midi-Bridge:%s:(%s_%s) %s"),
        GOPortFactory::escapeRegex(
          m_JackDevnamePattern.GetMatch(deviceName, 1)),
        m_JackDevnamePattern.GetMatch(deviceName, 2),
        m_JackDevnamePattern.GetMatch(deviceName, 3),
        GOPortFactory::escapeRegex(
          m_JackDevnamePattern.GetMatch(deviceName, 4)));
    break;
  case RtMidi::Api::WINDOWS_MM:
    if (m_WinMmDevnamePattern.Matches(deviceName))
      // Device Name
      regEx = GOPortFactory::escapeRegex(
        m_WinMmDevnamePattern.GetMatch(deviceName, 1));
    break;
  default:
    break;
  }
  if (!regEx.IsEmpty())
    // add the api name to the regex
    regEx = GOMidiPortFactory::getInstance().ComposeDeviceName(
      PORT_NAME, getApiName(api), regEx);
  return regEx;
}
