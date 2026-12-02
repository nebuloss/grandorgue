/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

#include "goengine.h"

#include <dlfcn.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wx/app.h>
#include <wx/filename.h>
#include <wx/filesys.h>
#include <wx/fs_zip.h>
#include <wx/image.h>
#include <wx/init.h>
#include <wx/intl.h>
#include <wx/log.h>
#include <wx/stdpaths.h>

#include "archive/GOArchiveManager.h"
#include "combinations/GOSetter.h"
#include "config/GOAudioDeviceConfig.h"
#include "config/GOConfig.h"
#include "config/GOMidiDeviceConfig.h"
#include "gui/GOGuiImageCache.h"
#include "gui/panels/GOGUIPanel.h"
#include "gui/panels/GOGUISceneWriter.h"
#include "loader/GOProgressMonitor.h"
#include "midi/GOMidiListener.h"
#include "midi/GOMidiSystem.h"
#include "midi/elements/GOMidiReceiver.h"
#include "midi/events/GOMidiCallback.h"
#include "midi/events/GOMidiEvent.h"
#include "midi/ports/GOMidiPort.h"
#include "midi/ports/GOMidiRtPortFactory.h"
#include "model/GOCacheObject.h"
#include "model/GOManual.h"
#include "modification/GOModificationListener.h"
#include "sound/GOSoundCloseListener.h"
#include "sound/GOSoundSystem.h"
#include "temperaments/GOTemperament.h"
#include "temperaments/GOTemperamentList.h"
#include "threading/GOMutex.h"
#include "threading/GOMutexLocker.h"

#include "GOEvent.h"
#include "GOMemoryPool.h"
#include "GOOrgan.h"
#include "GOOrganController.h"
#include "GOStdPath.h"
#include "go_ids.h"
#include "go_limits.h"

namespace {

std::string to_utf8(const wxString &str) {
  const wxScopedCharBuffer buf = str.utf8_str();

  return std::string(buf.data(), buf.length());
}

char *dup_string(const std::string &str) {
  char *res = static_cast<char *>(malloc(str.size() + 1));

  if (res)
    memcpy(res, str.c_str(), str.size() + 1);
  return res;
}

void set_error(char **error, const std::string &msg) {
  if (error)
    *error = dup_string(msg);
}

std::string json_quote(const std::string &str) {
  std::string res = "\"";

  for (unsigned char c : str) {
    if (c == '"')
      res += "\\\"";
    else if (c == '\\')
      res += "\\\\";
    else if (c == '\n')
      res += "\\n";
    else if (c == '\t')
      res += "\\t";
    else if (c < 0x20) {
      char buf[8];

      snprintf(buf, sizeof(buf), "\\u%04x", c);
      res += buf;
    } else
      res += c;
  }
  return res + "\"";
}

class GOEngineApp : public wxAppConsole {
public:
  // no command line to parse: the engine is a library
  bool OnInit() override { return true; }
};

// the progress of a load, read from any thread (go_engine_load_progress)
// while the engine thread loads; a cancel makes the load stop
class GOLoadProgress : public GOProgressMonitor {
  mutable std::mutex m_Mutex;
  long m_Max = 0;
  long m_Value = 0;
  std::string m_Text;
  std::atomic<bool> m_IsLoading{false};
  std::atomic<bool> m_IsCancelling{false};

public:
  void Start() {
    std::lock_guard<std::mutex> lock(m_Mutex);

    m_Max = m_Value = 0;
    m_Text.clear();
    m_IsCancelling = false;
    m_IsLoading = true;
  }
  void Stop() { m_IsLoading = false; }
  void Cancel() {
    if (m_IsLoading)
      m_IsCancelling = true;
  }
  bool IsLoading() const { return m_IsLoading; }
  bool IsCancelled() const { return m_IsCancelling; }

  void Get(long &value, long &max, std::string &text) const {
    std::lock_guard<std::mutex> lock(m_Mutex);

    value = m_Value;
    max = m_Max;
    text = m_Text;
  }

  void Setup(long max, const wxString &title, const wxString &msg) override {
    Reset(max, msg);
  }
  void Reset(long max, const wxString &msg) override {
    std::lock_guard<std::mutex> lock(m_Mutex);

    m_Max = max;
    m_Value = 0;
    m_Text = msg.utf8_str().data();
  }
  bool Update(unsigned value, const wxString &msg) override {
    {
      std::lock_guard<std::mutex> lock(m_Mutex);

      m_Value = value;
      if (!msg.IsEmpty())
        m_Text = msg.utf8_str().data();
    }
    return !m_IsCancelling;
  }
};

} // namespace

struct go_engine : public wxEvtHandler,
                   private GOGUIPanelListener,
                   private GOMidiCallback,
                   private GOModificationListener,
                   private GOSoundCloseListener {
private:
  class Log : public wxLog {
    go_engine &r_engine;

  protected:
    // the message only: the GUI's log window adds no time stamp either
    void DoLogRecord(
      wxLogLevel level,
      const wxString &msg,
      const wxLogRecordInfo &info) override {
      if (msg.IsEmpty())
        return;
      if (level <= wxLOG_Info || getenv("GOENGINE_DEBUG"))
        fprintf(stderr, "goengine: %s\n", msg.utf8_str().data());
      if (level <= wxLOG_Warning)
        r_engine.AddMessage(
          level <= wxLOG_Error ? "error" : "warning", "", to_utf8(msg));
    }

  public:
    Log(go_engine &engine) : r_engine(engine) {}
  };

  std::thread m_thread;
  int m_EventFd;
  std::string m_InstanceName;
  std::string m_ConfigFile;

  // engine thread only
  std::unique_ptr<GOConfig> mp_config;
  std::unique_ptr<GOSoundSystem> mp_sound;
  std::unique_ptr<GOGUISceneWriter> mp_writer;
  std::map<const GOGUIPanel *, unsigned> m_PanelIndices;
  GOMidiListener m_MidiListener;
  bool m_WithSound;

  // m_OrganLock guards p_organ against the MIDI threads
  GOMutex m_OrganLock;
  GOOrganController *p_organ;
  bool m_IsOrganReady;
  std::vector<GOSoundDevInfo> m_AudioDevices;

  // m_EventMutex guards the events waiting for go_engine_events()
  std::mutex m_EventMutex;
  std::set<std::pair<unsigned, unsigned>> m_ChangedElements;
  std::vector<std::string> m_OtherEvents;
  // coalesced: one event per call of go_engine_events()
  bool m_IsSettingsChanged = false;
  bool m_AreMetersDue = false;
  // the MIDI devices and channels that played a note since the last events
  std::set<std::pair<unsigned, int>> m_PlayedKeyboards;
  std::atomic<bool> m_IsMetering{false};
  // the manual waiting for a key of the keyboard to assign, or -1
  std::atomic<int> m_LearningManual{-1};
  GOLoadProgress m_LoadProgress;

  void Signal() {
    const uint64_t one = 1;

    if (write(m_EventFd, &one, sizeof(one)) < 0) {
      // the counter is saturated: the reader is already due
    }
  }

  void AddEvent(const std::string &json) {
    {
      std::lock_guard<std::mutex> lock(m_EventMutex);

      m_OtherEvents.push_back(json);
    }
    Signal();
  }

  void AddMessage(
    const std::string &level,
    const std::string &title,
    const std::string &text) {
    AddEvent(
      "{\"type\": \"message\", \"level\": " + json_quote(level)
      + ", \"title\": " + json_quote(title) + ", \"text\": " + json_quote(text)
      + "}");
  }

  // any thread
  void OnControlChanged(GOGUIPanel &panel, GOGUIControl &control) override {
    const auto found = m_PanelIndices.find(&panel);
    const int elementIndex = panel.FindControlIndex(&control);

    if (found != m_PanelIndices.end() && elementIndex >= 0) {
      {
        std::lock_guard<std::mutex> lock(m_EventMutex);

        m_ChangedElements.insert(
          std::make_pair(found->second, (unsigned)elementIndex));
      }
      Signal();
    }
  }

  // a MIDI thread
  void OnMidiEvent(const GOMidiEvent &event) override {
    GOMutexLocker locker(m_OrganLock);

    if (m_IsOrganReady && p_organ)
      p_organ->ProcessMidi(event);
    if (event.GetMidiType() == GOMidiEvent::MIDI_NOTE && event.GetValue() > 0) {
      bool isNew;
      {
        std::lock_guard<std::mutex> lock(m_EventMutex);

        isNew = m_PlayedKeyboards.emplace(event.GetDevice(), event.GetChannel())
                  .second;
      }
      if (isNew)
        Signal();
    }
    // assigning a keyboard: the first key pressed tells which one
    if (
      m_LearningManual >= 0 && event.GetMidiType() == GOMidiEvent::MIDI_NOTE
      && event.GetValue() > 0) {
      const int manual = m_LearningManual.exchange(-1);
      const unsigned deviceId = event.GetDevice();
      const int channel = event.GetChannel();

      if (manual >= 0)
        CallAfter([this, manual, deviceId, channel]() {
          AssignKeyboard(manual, deviceId, channel);
        });
    }
  }

  void OnBeforeSoundClose() override { StopOrgan(false); }

  // stops the sound; the controls keep working when stopAll is false
  void StopOrgan(bool stopAll = true) {
    if (p_organ && p_organ->IsOrganStarted())
      p_organ->StopOrgan(*mp_sound);
    if (p_organ && stopAll)
      p_organ->StopControls();
  }

  // starts the organ with sound when the audio is open, else its controls
  // only: drawstops, combinations and the setter work the same either way
  void StartOrganIfReady() {
    if (!p_organ || p_organ->IsOrganStarted())
      return;
    if (m_WithSound && mp_sound->IsOpen()) {
      p_organ->StopControls();
      p_organ->StartOrgan(*mp_sound);
    } else
      p_organ->StartControls();
  }

  // GrandOrgue's application events, see GOPostAppEvent()
  bool TryBefore(wxEvent &event) override {
    const wxEventType type = event.GetEventType();

    if (type == wxEVT_SHOWMSG) {
      wxMsgBoxEvent &msgEvent = static_cast<wxMsgBoxEvent &>(event);

      // the load was cancelled on purpose and nothing of it is kept
      if (
        msgEvent.getText()
        == _("Load aborted by the user - only parts of the organ are loaded."))
        return true;
      // out of memory: the load fails with its own message
      if (msgEvent.getText().StartsWith(_("Out of memory - only parts")))
        return true;
      AddMessage(
        (msgEvent.getStyle() & wxICON_ERROR) ? "error" : "info",
        to_utf8(msgEvent.getTitle()),
        to_utf8(msgEvent.getText()));
      return true;
    }
    if (type == wxEVT_RENAMEFILE) {
      wxRenameFileEvent &renameEvent = static_cast<wxRenameFileEvent &>(event);

      AddMessage(
        "warning",
        "",
        to_utf8(wxString::Format(
          wxT("%s was not renamed: the engine cannot ask where to"),
          renameEvent.getFilename())));
      return true;
    }
    if (type == wxEVT_MENU) {
      if (event.GetId() == ID_AUDIO_PANIC) {
        if (m_WithSound) {
          mp_sound->AssureSoundIsClosed();
          mp_sound->AssureSoundIsOpen();
          StartOrganIfReady();
        }
      } else if (event.GetId() == ID_FILE_EXIT)
        AddEvent("{\"type\": \"command\", \"name\": \"exit\"}");
      return true;
    }
    if (type == wxEVT_SETVALUE) {
      SignalSettingsChanged();
      return true;
    }
    if (type == wxEVT_METERS) {
      if (m_IsMetering) {
        {
          std::lock_guard<std::mutex> lock(m_EventMutex);

          m_AreMetersDue = true;
        }
        Signal();
      }
      return true;
    }
    if (type == wxEVT_WINTITLE || type == wxEVT_LOADFILE)
      return true;
    return wxEvtHandler::TryBefore(event);
  }

  void OnIsModifiedChanged(bool modified) override {
    AddEvent(
      std::string("{\"type\": \"modified\", \"isModified\": ")
      + (modified ? "true" : "false") + "}");
  }

public:
  // engine thread
  bool Save(std::string &error) {
    if (!p_organ) {
      error = "No organ loaded";
      return false;
    }
    if (!p_organ->Save()) {
      error = "Cannot save the organ settings";
      return false;
    }
    return true;
  }

private:
  void CloseOrgan() {
    m_MidiListener.SetCallback(nullptr);
    {
      GOMutexLocker locker(m_OrganLock);

      m_IsOrganReady = false;
    }
    if (p_organ) {
      // a console has nobody to ask: what was set on it is kept, as
      // GOAppWindow::CloseOrgan(isForce) does; always, since drawing a
      // stop does not count as a change but the registration is kept too
      {
        std::string error;

        if (!Save(error))
          AddMessage("error", "", error);
      }
      StopOrgan();
      for (unsigned n = p_organ->GetPanelCount(), i = 0; i < n; i++)
        p_organ->GetPanel(i)->SetListener(nullptr);
      mp_writer.reset();
      m_PanelIndices.clear();
      p_organ->SetModificationListener(nullptr);

      GOOrganController *pOrgan = p_organ;

      {
        GOMutexLocker locker(m_OrganLock);

        p_organ = nullptr;
      }
      delete pOrgan;
    }

    std::lock_guard<std::mutex> lock(m_EventMutex);

    m_ChangedElements.clear();
  }

  // engine thread
  bool Init(std::string &error) {
    wxAppConsole::GetInstance()->SetAppName(wxT("GrandOrgue"));
    wxAppConsole::GetInstance()->SetClassName(wxT("GrandOrgue"));
    wxAppConsole::GetInstance()->SetVendorName(wxT("Our Organ"));
    delete wxLog::SetActiveTarget(new Log(*this));
    wxFileSystem::AddHandler(new wxZipFSHandler);
    wxImage::AddHandler(new wxJPEGHandler);
    wxImage::AddHandler(new wxGIFHandler);
    wxImage::AddHandler(new wxPNGHandler);
    wxImage::AddHandler(new wxBMPHandler);
    wxImage::AddHandler(new wxICOHandler);
    GOSetAppEventHandler(this);

    // GrandOrgue finds its resources (sounds, translations) next to its
    // executable; here it is installed with this library: <prefix>/lib
    Dl_info libInfo;

    if (
      dladdr(reinterpret_cast<void *>(&go_engine_new), &libInfo)
      && libInfo.dli_fname) {
      const wxFileName libFile(wxString::FromUTF8(libInfo.dli_fname));
      wxFileName prefix(libFile.GetPath(), wxEmptyString);

      prefix.RemoveLastDir();
      GOStdPath::SetBaseDir(prefix.GetPath());
    }
    // as in a fresh process: GOStdPath::InitLocaleDir() below switches
    // wxStandardPaths (a process-wide singleton) to the XDG layout only
    // after the settings file is located
#if wxCHECK_VERSION(3, 1, 1)
    wxStandardPaths::Get().SetFileLayout(wxStandardPaths::FileLayout_Classic);
#endif
    try {
      mp_config = std::make_unique<GOConfig>(
        m_InstanceName.empty() ? std::string() : "-" + m_InstanceName,
        m_ConfigFile);
      mp_config->Load();
      // MIDI through ALSA only: a JACK server (PipeWire's included) bridges
      // every ALSA port, so each keyboard would come twice and each note
      // would play twice
      GOPortsConfig midiPorts(mp_config->GetMidiPortsConfig());

      midiPorts.SetConfigEnabled(
        GOMidiRtPortFactory::PORT_NAME,
        wxString::FromUTF8(RtMidi::getApiName(RtMidi::UNIX_JACK)),
        false);
      mp_config->SetMidiPortsConfig(midiPorts);
      GOStdPath::InitLocaleDir();
      // as GOAppWindow does on start: the packages in the resource and
      // user package folders join the organ list (an organ package dropped
      // into "Organ packages" shows up)
      {
        GOArchiveManager manager(*mp_config, mp_config->OrganCachePath());

        manager.RegisterPackageDirectory(mp_config->GetPackageDirectory());
        manager.RegisterPackageDirectory(mp_config->OrganPackagePath());
        mp_config->AddOrgansFromArchives();
        mp_config->RemoveInvalidTmpOrgans();
      }
      mp_sound = std::make_unique<GOSoundSystem>(*mp_config);
      mp_sound->SetCloseListener(this);
      m_MidiListener.Register(&mp_sound->GetMidi());
    } catch (const std::exception &e) {
      error = e.what();
      return false;
    } catch (const wxString &e) {
      error = to_utf8(e);
      return false;
    }
    return true;
  }

  // engine thread
  void Cleanup() {
    CloseOrgan();
    m_MidiListener.Unregister();
    if (mp_sound) {
      mp_sound->AssureSoundIsClosed();
      mp_sound->SetCloseListener(nullptr);
    }
    mp_sound.reset();
    if (mp_config)
      mp_config->Flush();
    mp_config.reset();
    GOSetAppEventHandler(nullptr);
  }

  void ThreadMain(std::promise<std::string> &started) {
    std::string error;
    int argc = 1;
    char arg0[] = "goengine";
    char *argv[] = {arg0, nullptr};

    wxAppConsole::SetInstance(new GOEngineApp());
    if (!wxEntryStart(argc, argv)) {
      started.set_value("Cannot initialize wxWidgets");
      return;
    }
    if (!wxAppConsole::GetInstance()->CallOnInit())
      error = "Cannot initialize the application";
    else if (Init(error)) {
      started.set_value(std::string());
      wxAppConsole::GetInstance()->OnRun();
    }
    Cleanup();
    if (!error.empty())
      started.set_value(error);
    wxAppConsole::GetInstance()->OnExit();
    wxEntryCleanup();
  }

public:
  go_engine(const char *instanceName, const char *configFile)
    : m_EventFd(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)),
      m_InstanceName(instanceName ? instanceName : ""),
      m_ConfigFile(configFile ? configFile : ""),
      m_WithSound(false),
      p_organ(nullptr),
      m_IsOrganReady(false) {}

  ~go_engine() {
    if (m_EventFd >= 0)
      close(m_EventFd);
  }

  int GetEventFd() const { return m_EventFd; }
  GOLoadProgress &GetLoadProgress() { return m_LoadProgress; }

  bool Start(std::string &error) {
    if (m_EventFd < 0) {
      error = "Cannot create the event file descriptor";
      return false;
    }

    std::promise<std::string> started;
    std::future<std::string> result = started.get_future();

    m_thread = std::thread([this, &started]() { ThreadMain(started); });
    error = result.get();
    if (!error.empty()) {
      m_thread.join();
      return false;
    }
    return true;
  }

  void Stop() {
    CallAfter([]() { wxAppConsole::GetInstance()->ExitMainLoop(); });
    m_thread.join();
  }

  // runs f on the engine thread and returns its result
  template <typename F> auto RunSync(F f) -> decltype(f()) {
    std::packaged_task<decltype(f())()> task(std::move(f));
    auto future = task.get_future();

    CallAfter([&task]() { task(); });
    return future.get();
  }

  bool Load(const std::string &path, bool withSound, std::string &error) {
    CloseOrgan();
    m_WithSound = withSound;

    const wxString fileName = wxString::FromUTF8(path.c_str());
    std::unique_ptr<GOOrgan> organ;

    // as GOAppWindow::SendLoadFile: a package is installed, then its organ
    // is the last used one
    if (wxFileName(fileName).GetExt() == wxT("orgue")) {
      GOArchiveManager manager(*mp_config, mp_config->OrganCachePath());
      const wxString installError = manager.InstallPackage(fileName);

      if (!installError.IsEmpty()) {
        error = to_utf8(installError);
        return false;
      }

      const std::vector<const GOOrgan *> organs = mp_config->GetLRUOrganList();

      if (organs.empty()) {
        error = "The package contains no organ";
        return false;
      }
      organ = std::make_unique<GOOrgan>(*organs[0]);
    } else
      organ = std::make_unique<GOOrgan>(fileName);
    return LoadOrgan(*organ, withSound, error);
  }

  // the organs GrandOrgue knows (installed packages, organs loaded before)
  std::string Organs() {
    const ptr_vector<GOOrgan> &organs = mp_config->GetOrganList();
    std::string res = "[";
    // the same organ registered twice (one package in two folders: the
    // system's and ours) is listed once: the usable entry used last
    std::map<std::string, unsigned> best;

    for (unsigned n = organs.size(), i = 0; i < n; i++) {
      const GOOrgan &organ = *organs[i];
      const std::string key
        = to_utf8(organ.GetArchiveID() + wxT("|") + organ.GetODFPath());
      auto found = best.find(key);

      if (found == best.end())
        best[key] = i;
      else {
        const GOOrgan &other = *organs[found->second];
        const bool isUsable = organ.IsUsable(*mp_config),
                   isOtherUsable = other.IsUsable(*mp_config);

        if (
          (isUsable && !isOtherUsable)
          || (isUsable == isOtherUsable && organ.GetLastUse() > other.GetLastUse()))
          found->second = i;
      }
    }

    bool isFirst = true;

    for (unsigned n = organs.size(), i = 0; i < n; i++) {
      const GOOrgan &organ = *organs[i];
      const std::string key
        = to_utf8(organ.GetArchiveID() + wxT("|") + organ.GetODFPath());

      if (best[key] != i)
        continue;
      const bool isLoaded = p_organ
        && to_utf8(
             p_organ->GetOrganInfo().GetArchiveID() + wxT("|")
             + p_organ->GetOrganInfo().GetODFPath())
          == key;

      res += isFirst ? "\n" : ",\n";
      isFirst = false;
      res += "{\"index\": " + std::to_string(i)
        + ", \"churchName\": " + json_quote(to_utf8(organ.GetChurchName()))
        + ", \"organBuilder\": " + json_quote(to_utf8(organ.GetOrganBuilder()))
        + ", \"recordingDetail\": "
        + json_quote(to_utf8(organ.GetRecordingDetail()))
        + ", \"path\": " + json_quote(to_utf8(organ.GetPath()))
        + ", \"odfPath\": " + json_quote(to_utf8(organ.GetODFPath()))
        + ", \"archiveId\": " + json_quote(to_utf8(organ.GetArchiveID()))
        + ", \"lastUse\": " + std::to_string(organ.GetLastUse())
        + ", \"isUsable\": " + (organ.IsUsable(*mp_config) ? "true" : "false")
        + ", \"isLoaded\": " + (isLoaded ? "true" : "false") + "}";
    }
    return res + "]";
  }

  bool LoadRegistered(unsigned index, bool withSound, std::string &error) {
    const ptr_vector<GOOrgan> &organs = mp_config->GetOrganList();

    if (index >= organs.size()) {
      error = "No such organ";
      return false;
    }
    // the list changes while loading (AddOrgan): load a copy
    const GOOrgan organ(*organs[index]);

    CloseOrgan();
    m_WithSound = withSound;
    return LoadOrgan(organ, withSound, error);
  }

  bool LoadOrgan(const GOOrgan &organ, bool withSound, std::string &error) {
    GOOrganController *pOrgan = new GOOrganController(*mp_config, true);
    // a budget of the memory free now, less a reserve for the rest of the
    // system: past it GrandOrgue's pool refuses and loading stops cleanly,
    // instead of the kernel killing the console (GrandOrgue's default is
    // all the RAM less 200 MB)
    // (GrandOrgue's own MemoryLimit setting is not used: it is the RAM of
    // the machine when its settings were first written, and a VM given
    // more memory since would keep the old figure)
    const size_t budget = MemoryBudget();

    if (budget)
      pOrgan->GetMemoryPool().SetMemoryLimit(budget);
    m_LoadProgress.Start();

    const wxString loadError
      = pOrgan->Load(organ, wxEmptyString, !withSound, m_LoadProgress);

    m_LoadProgress.Stop();
    // cancelled, GrandOrgue keeps what it loaded: a part of the organ
    if (m_LoadProgress.IsCancelled() && loadError.IsEmpty()) {
      delete pOrgan;
      error = "Loading cancelled";
      return false;
    }
    // out of memory, GrandOrgue keeps what it loaded: an organ with pipes
    // missing, which is not one to play
    if (
      loadError.IsEmpty() && withSound && !IsComplete(*pOrgan)
      && IsOverBudget(pOrgan->GetMemoryPool())) {
      const size_t limit = pOrgan->GetMemoryPool().GetMemoryLimit();

      delete pOrgan;
      error = "Not enough memory for this organ (" + FormatGB(limit)
        + " could be used): load it at 16-bit, with compression on, "
          "or give the console more memory";
      return false;
    }

    if (!loadError.IsEmpty()) {
      error = loadError == wxT("!") ? "Loading cancelled" : to_utf8(loadError);
      delete pOrgan;
      return false;
    }
    mp_config->AddOrgan(pOrgan->GetOrganInfo());
    mp_config->Flush();
    mp_writer
      = std::make_unique<GOGUISceneWriter>(pOrgan->GetImageCache(), false);
    for (unsigned n = pOrgan->GetPanelCount(), i = 0; i < n; i++) {
      GOGUIPanel *pPanel = pOrgan->GetPanel(i);

      m_PanelIndices[pPanel] = i;
      pPanel->SetListener(this);
    }
    {
      GOMutexLocker locker(m_OrganLock);

      p_organ = pOrgan;
      m_IsOrganReady = true;
    }
    pOrgan->SetModificationListener(this);
    m_MidiListener.SetCallback(this);
    if (withSound && !mp_sound->AssureSoundIsOpen())
      AddMessage("error", "", to_utf8(mp_sound->getLastErrorMessage()));
    // the keyboards play the controls without sound too (the audio opens
    // them with it)
    if (!withSound || !mp_sound->IsOpen())
      mp_sound->GetMidi().Open();
    StartOrganIfReady();
    return true;
  }

  // the memory a load may use: what the system can give now, less a
  // reserve (512 MB and a tenth), or 0 when unknown
  static size_t MemoryBudget() {
    // a fixed budget, for tests
    if (const char *mb = getenv("GO_ENGINE_MEMORY_MB"))
      return (size_t)strtoull(mb, nullptr, 10) << 20;

    FILE *f = fopen("/proc/meminfo", "r");
    unsigned long long kb = 0;
    char line[256];

    if (!f)
      return 0;
    while (fgets(line, sizeof(line), f))
      if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1)
        break;
    fclose(f);

    const unsigned long long bytes = kb * 1024, reserve = 512ull << 20;

    if (bytes <= reserve)
      return 1;
    return (size_t)((bytes - reserve) * 9 / 10);
  }

  static std::string FormatGB(size_t bytes) {
    char buf[32];

    snprintf(buf, sizeof(buf), "%.1f GB", bytes / (1024.0 * 1024 * 1024));
    return buf;
  }

  // the pool reached its limit (GOMemoryPool::Alloc then refuses)
  static bool IsOverBudget(GOMemoryPool &pool) {
    const size_t limit = pool.GetMemoryLimit();

    return limit && pool.GetAllocSize() + pool.GetMappedSize() >= limit;
  }

  // every pipe and noise loaded (not after running out of memory)
  static bool IsComplete(GOOrganController &organ) {
    for (GOCacheObject *pObj : organ.GetCacheObjects())
      if (!pObj->IsReady())
        return false;
    return true;
  }

  std::string Scene() {
    return p_organ ? to_utf8(mp_writer->BuildScene(*p_organ)) : std::string();
  }

  bool Image(unsigned id, int *width, int *height, uint8_t **rgba) {
    const wxImage *pImage = mp_writer ? mp_writer->GetImage(id) : nullptr;

    if (!pImage || !pImage->IsOk())
      return false;

    const int w = pImage->GetWidth(), h = pImage->GetHeight();
    const unsigned char *rgb = pImage->GetData();
    const unsigned char *alpha = pImage->HasAlpha() ? pImage->GetAlpha() : 0;
    const bool hasMask = pImage->HasMask();
    const unsigned char maskR = hasMask ? pImage->GetMaskRed() : 0;
    const unsigned char maskG = hasMask ? pImage->GetMaskGreen() : 0;
    const unsigned char maskB = hasMask ? pImage->GetMaskBlue() : 0;
    uint8_t *out = static_cast<uint8_t *>(malloc((size_t)w * h * 4));

    if (!out)
      return false;
    for (size_t n = (size_t)w * h, i = 0; i < n; i++) {
      const unsigned char r = rgb[i * 3], g = rgb[i * 3 + 1],
                          b = rgb[i * 3 + 2];

      out[i * 4] = r;
      out[i * 4 + 1] = g;
      out[i * 4 + 2] = b;
      if (alpha)
        out[i * 4 + 3] = alpha[i];
      else if (hasMask && r == maskR && g == maskG && b == maskB)
        out[i * 4 + 3] = 0;
      else
        out[i * 4 + 3] = 255;
    }
    *width = w;
    *height = h;
    *rgba = out;
    return true;
  }

  void Mouse(unsigned panelIndex, int kind, int x, int y, int amount) {
    if (!p_organ || panelIndex >= p_organ->GetPanelCount())
      return;

    GOGUIPanel *pPanel = p_organ->GetPanel(panelIndex);

    switch (kind) {
    case GO_ENGINE_MOUSE_PRESS:
      pPanel->HandleMouseRelease(false);
      pPanel->HandleMousePress(x, y, false);
      break;
    case GO_ENGINE_MOUSE_DRAG:
      pPanel->HandleMousePress(x, y, false);
      break;
    case GO_ENGINE_MOUSE_RELEASE:
      pPanel->HandleMouseRelease(false);
      break;
    case GO_ENGINE_MOUSE_RIGHT_PRESS:
      pPanel->HandleMousePress(x, y, true);
      break;
    case GO_ENGINE_MOUSE_SCROLL:
      pPanel->HandleMouseScroll(x, y, amount);
      break;
    }
  }

  void SignalSettingsChanged() {
    {
      std::lock_guard<std::mutex> lock(m_EventMutex);

      m_IsSettingsChanged = true;
    }
    Signal();
  }

  std::string Meters() {
    std::string res = "[";
    bool isFirst = true;

    if (p_organ)
      for (float value : p_organ->GetMeterInfo()) {
        char buf[32];

        snprintf(buf, sizeof(buf), "%.4f", value);
        res += isFirst ? "" : ", ";
        res += buf;
        isFirst = false;
      }
    return res + "]";
  }

  const std::vector<GOSoundDevInfo> &AudioDevices(bool isRefresh) {
    if (isRefresh || m_AudioDevices.empty())
      m_AudioDevices
        = mp_sound->GetAudioDevices(mp_config->GetSoundPortsConfig());
    return m_AudioDevices;
  }

  // the audio device of the settings, as the index in AudioDevices(), or -1
  // for the default device (or one that is not there)
  int CurrentAudioDevice() {
    const std::vector<GOAudioDeviceConfig> &configs
      = mp_config->GetAudioDeviceConfig();

    if (configs.empty() || !configs[0].IsFilled())
      return -1;

    const std::vector<GOSoundDevInfo> &devices = AudioDevices(false);

    for (unsigned n = devices.size(), i = 0; i < n; i++)
      if (configs[0].DoesMatch(devices[i].GetFullName()))
        return i;
    return -1;
  }

  std::string Settings(bool isRefreshDevices) {
    std::string res = "{";
    GOTemperamentList &temperaments = mp_config->GetTemperaments();
    const std::vector<GOSoundDevInfo> &devices = AudioDevices(isRefreshDevices);

    res += "\"isLoaded\": " + std::string(p_organ ? "true" : "false");
    if (p_organ) {
      res += ", \"volume\": " + std::to_string(p_organ->GetVolume());
      res
        += ", \"releaseLength\": " + std::to_string(p_organ->GetReleaseTail());
      res += ", \"temperament\": "
        + json_quote(to_utf8(p_organ->GetTemperament()));
      res += ", \"setterPosition\": "
        + std::to_string(p_organ->GetSetter()->GetPosition());
      res += ", \"isModified\": "
        + std::string(p_organ->IsOrganModified() ? "true" : "false");
    }
    res += ", \"transpose\": " + std::to_string(mp_config->Transpose());
    res += ", \"polyphony\": " + std::to_string(mp_config->PolyphonyLimit());
    res += ", \"bitsPerSample\": " + std::to_string(mp_config->BitsPerSample());
    res += ", \"losslessCompression\": "
      + std::string(mp_config->LosslessCompression() ? "true" : "false");
    res += ", \"temperaments\": [";
    for (unsigned n = temperaments.GetTemperamentCount(), i = 0; i < n; i++) {
      const GOTemperament &t = temperaments.GetTemperament(i);

      res += i ? ", " : "";
      res += "{\"name\": " + json_quote(to_utf8(t.GetName()))
        + ", \"title\": " + json_quote(to_utf8(t.GetTitle()))
        + ", \"group\": " + json_quote(to_utf8(t.GetGroupTitle())) + "}";
    }
    res += "]";
    res += ", \"withSound\": " + std::string(m_WithSound ? "true" : "false");
    res += ", \"isAudioOpen\": "
      + std::string(mp_sound->IsOpen() ? "true" : "false");
    res += ", \"isPlaying\": "
      + std::string(p_organ && p_organ->IsOrganStarted() ? "true" : "false");
    res += ", \"audioError\": "
      + json_quote(to_utf8(mp_sound->getLastErrorMessage()));
    res += ", \"sampleRate\": " + std::to_string(mp_config->SampleRate());
    res += ", \"samplesPerBuffer\": "
      + std::to_string(mp_config->SamplesPerBuffer());
    res += ", \"audioDevice\": " + std::to_string(CurrentAudioDevice());
    res += ", \"audioDevices\": [";
    for (unsigned n = devices.size(), i = 0; i < n; i++) {
      const GOSoundDevInfo &d = devices[i];

      res += i ? ", " : "";
      res += "{\"index\": " + std::to_string(i)
        + ", \"name\": " + json_quote(to_utf8(d.GetName()))
        + ", \"fullName\": " + json_quote(to_utf8(d.GetFullName()))
        + ", \"port\": " + json_quote(to_utf8(d.GetPortName()))
        + ", \"api\": " + json_quote(to_utf8(d.GetApiName()))
        + ", \"channels\": " + std::to_string(d.GetChannels())
        + ", \"isDefault\": " + (d.IsDefault() ? "true" : "false") + "}";
    }
    res += "]";
    res += ", \"midiInputs\": " + MidiInputs();
    res += ", \"manuals\": " + Manuals();
    res += ", \"learningManual\": " + std::to_string(m_LearningManual.load());
    return res + "}";
  }

  // the MIDI inputs: every port GrandOrgue sees, with the logical name the
  // organ settings refer to
  std::string MidiInputs() {
    std::string res = "[";
    bool isFirst = true;
    GOMidiSystem &midi = mp_sound->GetMidi();

    midi.UpdateDevices(mp_config->GetMidiPortsConfig());
    for (const GOMidiPort *pPort : midi.GetInDevices()) {
      const GOMidiDeviceConfig *pConf = mp_config->m_MidiIn.FindByPhysicalName(
        pPort->GetName(), pPort->GetPortName(), pPort->GetApiName());

      res += isFirst ? "" : ", ";
      res += "{\"name\": "
        + json_quote(
               to_utf8(pConf ? pConf->GetLogicalName() : pPort->GetName()))
        + ", \"physicalName\": " + json_quote(to_utf8(pPort->GetName()))
        + ", \"isEnabled\": " + (pConf && pConf->m_IsEnabled ? "true" : "false")
        + ", \"isActive\": " + (pPort->IsActive() ? "true" : "false") + "}";
      isFirst = false;
    }
    return res + "]";
  }

  // the manuals and the keyboards (MIDI device and channel) that play them
  std::string Manuals() {
    std::string res = "[";
    bool isFirst = true;

    if (p_organ)
      for (unsigned n = p_organ->GetManualAndPedalCount(),
                    i = p_organ->GetFirstManualIndex();
           i <= n;
           i++) {
        GOManual *pManual = p_organ->GetManual(i);
        const GOMidiReceiver *pReceiver = pManual->GetMidiReceiver();
        std::string keyboards = "[";

        for (unsigned nEvents = pReceiver ? pReceiver->GetEventCount() : 0,
                      k = 0;
             k < nEvents;
             k++) {
          const GOMidiReceiverEventPattern &e = pReceiver->GetEvent(k);

          keyboards += k ? ", " : "";
          keyboards += "{\"device\": "
            + json_quote(to_utf8(
              e.deviceId
                ? mp_config->GetMidiMap().GetDeviceLogicalNameById(e.deviceId)
                : wxString(wxT("any"))))
            + ", \"channel\": " + std::to_string(e.channel) + "}";
        }
        res += isFirst ? "" : ", ";
        res += "{\"index\": " + std::to_string(i) + ", \"name\": "
          + json_quote(to_utf8(pManual->GetName())) + ", \"firstKey\": "
          + std::to_string(pManual->GetFirstAccessibleKeyMIDINoteNumber())
          + ", \"keys\": "
          + std::to_string(pManual->GetNumberOfAccessibleKeys())
          + ", \"keyboards\": " + keyboards + "]}";
        isFirst = false;
      }
    return res + "]";
  }

  GOManual *FindManual(long index) {
    if (
      !p_organ || index < (long)p_organ->GetFirstManualIndex()
      || index > (long)p_organ->GetManualAndPedalCount())
      return nullptr;
    return p_organ->GetManual(index);
  }

  // a keyboard plays one manual: its device and channel leave the others
  void UnassignKeyboard(unsigned deviceId, int channel) {
    for (unsigned n = p_organ->GetManualAndPedalCount(),
                  i = p_organ->GetFirstManualIndex();
         i <= n;
         i++) {
      GOMidiReceiver *pReceiver = p_organ->GetManual(i)->GetMidiReceiver();

      for (int k = (int)pReceiver->GetEventCount() - 1; k >= 0; k--) {
        const GOMidiReceiverEventPattern &e = pReceiver->GetEvent(k);

        if (e.deviceId == deviceId && e.channel == channel)
          pReceiver->DeleteEvent(k);
      }
    }
  }

  // the manual plays the notes of that device and channel, as the GUI's
  // MIDI event dialog sets it up when it listens (whole key range, the
  // organ's own key mapping)
  void AssignKeyboard(unsigned manualIndex, unsigned deviceId, int channel) {
    GOManual *pManual = FindManual(manualIndex);

    if (!pManual)
      return;
    UnassignKeyboard(deviceId, channel);

    GOMidiReceiver *pReceiver = pManual->GetMidiReceiver();
    GOMidiReceiverEventPattern &e
      = pReceiver->GetEvent(pReceiver->AddNewEvent());

    e.type = MIDI_M_NOTE;
    e.deviceId = deviceId;
    e.channel = channel;
    e.key = 0;
    e.low_key = 0;
    e.high_key = 127;
    e.low_value = 1;
    e.high_value = 127;
    e.debounce_time = 0;
    p_organ->SetOrganModified();
    AddEvent(
      "{\"type\": \"keyboardAssigned\", \"manual\": "
      + std::to_string(manualIndex) + ", \"device\": "
      + json_quote(
        to_utf8(mp_config->GetMidiMap().GetDeviceLogicalNameById(deviceId)))
      + ", \"channel\": " + std::to_string(channel) + "}");
    SignalSettingsChanged();
  }

  // reopens the audio with the settings, when the organ plays with sound
  void RestartAudio() {
    if (m_WithSound) {
      mp_sound->AssureSoundIsClosed();
      if (!mp_sound->AssureSoundIsOpen())
        AddMessage("error", "", to_utf8(mp_sound->getLastErrorMessage()));
      StartOrganIfReady();
    }
  }

  bool Set(
    const std::string &name, const std::string &value, std::string &error) {
    long number = 0;
    const bool isNumber = wxString::FromUTF8(value.c_str()).ToLong(&number);
    const bool needsOrgan = name == "volume" || name == "releaseLength"
      || name == "temperament" || name == "setterPosition"
      || name == "learnKeyboard" || name == "clearKeyboards"
      || name == "generalCancel";

    if (needsOrgan && !p_organ) {
      error = "No organ loaded";
      return false;
    }
    if (name != "temperament" && !isNumber) {
      error = name + ": not a number: " + value;
      return false;
    }
    if (name == "volume") {
      if (number < -120 || number > 20) {
        error = "volume: -120 to 20 dB";
        return false;
      }
      p_organ->SetVolume(number);
      p_organ->SetOrganModified();
    } else if (name == "releaseLength") {
      if (number < 0 || number > 3000 || number % 50) {
        error = "releaseLength: 0 (max) to 3000 ms, in steps of 50";
        return false;
      }
      p_organ->SetReleaseTail(number);
      p_organ->SetOrganModified();
    } else if (name == "temperament") {
      GOTemperamentList &temperaments = mp_config->GetTemperaments();
      const wxString wxName = wxString::FromUTF8(value.c_str());
      bool isFound = false;

      for (unsigned n = temperaments.GetTemperamentCount(), i = 0; i < n; i++)
        isFound = isFound || temperaments.GetTemperament(i).GetName() == wxName;
      if (!isFound) {
        error = "No such temperament: " + value;
        return false;
      }
      p_organ->SetTemperament(wxName);
      p_organ->SetOrganModified();
    } else if (name == "setterPosition") {
      if (number < 0 || number > 999) {
        error = "setterPosition: 0 to 999";
        return false;
      }
      p_organ->GetSetter()->SetPosition(number);
    } else if (name == "transpose") {
      if (number < -11 || number > 11) {
        error = "transpose: -11 to 11";
        return false;
      }
      if (p_organ)
        p_organ->GetSetter()->SetTranspose(number);
      else
        mp_config->Transpose(number);
      mp_config->Flush();
    } else if (name == "polyphony") {
      if (number < 1 || number > MAX_POLYPHONY) {
        error = "polyphony: 1 to " + std::to_string(MAX_POLYPHONY);
        return false;
      }
      mp_config->PolyphonyLimit(number);
      if (p_organ)
        p_organ->SetHardPolyphony(number);
      mp_config->Flush();
    } else if (name == "bitsPerSample") {
      // the next load: samples are kept at this depth in memory
      if (number < 8 || number > 24 || number % 4) {
        error = "bitsPerSample: 8, 12, 16, 20 or 24";
        return false;
      }
      mp_config->BitsPerSample(number);
      mp_config->Flush();
    } else if (name == "losslessCompression") {
      // the next load: samples compressed in memory (about half)
      mp_config->LosslessCompression(number != 0);
      mp_config->Flush();
    } else if (name == "audioDevice") {
      const std::vector<GOSoundDevInfo> &devices = AudioDevices(false);

      if (number < -1 || number >= (long)devices.size()) {
        error = "No such audio device";
        return false;
      }

      GOAudioDeviceConfig deviceConfig(mp_config->GetAudioGroups());

      // -1: the default device, which the settings do not name
      if (number >= 0)
        GOSoundSystem::FillDeviceNamePattern(devices[number], deviceConfig);
      mp_config->SetAudioDeviceConfig({deviceConfig});
      mp_config->Flush();
      RestartAudio();
    } else if (name == "sampleRate" || name == "samplesPerBuffer") {
      if (number <= 0) {
        error = name + ": must be positive";
        return false;
      }
      if (name == "sampleRate")
        mp_config->SampleRate(number);
      else
        mp_config->SamplesPerBuffer(number);
      mp_config->Flush();
      RestartAudio();
    } else if (name == "meters") {
      m_IsMetering = number != 0;
      return true;
    } else if (name == "learnKeyboard") {
      if (number >= 0 && !FindManual(number)) {
        error = "No such manual";
        return false;
      }
      m_LearningManual = number < 0 ? -1 : (int)number;
    } else if (name == "clearKeyboards") {
      GOManual *pManual = FindManual(number);

      if (!pManual) {
        error = "No such manual";
        return false;
      }
      pManual->GetMidiReceiver()->ClearEvents();
      p_organ->SetOrganModified();
    } else if (name == "generalCancel") {
      // as the G.C. piston: every control to its general cancel state
      p_organ->Reset();
    } else if (name == "audioPanic") {
      RestartAudio();
    } else {
      error = "Unknown setting: " + name;
      return false;
    }
    SignalSettingsChanged();
    return true;
  }

  std::string Events() {
    uint64_t counter;
    std::set<std::pair<unsigned, unsigned>> changed;
    std::vector<std::string> others;
    std::set<std::pair<unsigned, int>> played;
    bool isSettingsChanged, areMetersDue;

    if (read(m_EventFd, &counter, sizeof(counter)) < 0) {
      // nothing signalled: the queues may still hold events
    }
    {
      std::lock_guard<std::mutex> lock(m_EventMutex);

      changed.swap(m_ChangedElements);
      others.swap(m_OtherEvents);
      played.swap(m_PlayedKeyboards);
      isSettingsChanged = m_IsSettingsChanged;
      areMetersDue = m_AreMetersDue;
      m_IsSettingsChanged = m_AreMetersDue = false;
    }

    std::string res = "[";
    bool isFirst = true;

    for (const std::string &event : others) {
      res += isFirst ? "\n" : ",\n";
      res += event;
      isFirst = false;
    }
    for (const auto &keyboard : played) {
      res += isFirst ? "\n" : ",\n";
      res += "{\"type\": \"keyPlayed\", \"device\": "
        + json_quote(to_utf8(
          mp_config->GetMidiMap().GetDeviceLogicalNameById(keyboard.first)))
        + ", \"channel\": " + std::to_string(keyboard.second) + "}";
      isFirst = false;
    }
    if (isSettingsChanged) {
      res += isFirst ? "\n" : ",\n";
      res += "{\"type\": \"settings\"}";
      isFirst = false;
    }
    if (areMetersDue && p_organ) {
      res += isFirst ? "\n" : ",\n";
      res += "{\"type\": \"meters\", \"values\": " + Meters() + "}";
      isFirst = false;
    }
    if (p_organ && mp_writer)
      for (const auto &element : changed)
        if (element.first < p_organ->GetPanelCount()) {
          GOGUIPanel &panel = *p_organ->GetPanel(element.first);

          if (element.second < panel.GetControlCount()) {
            std::string json = to_utf8(
              mp_writer->BuildElement(panel, element.first, element.second));

            // {"panel": ... -> {"type": "element", "panel": ...
            json.insert(1, "\"type\": \"element\",");
            res += isFirst ? "\n" : ",\n";
            res += json;
            isFirst = false;
          }
        }
    res += "]";
    return res;
  }
};

extern "C" {

go_engine *go_engine_new(
  const char *instance_name, const char *config_file, char **error) {
  go_engine *engine = new go_engine(instance_name, config_file);
  std::string msg;

  if (!engine->Start(msg)) {
    set_error(error, msg);
    delete engine;
    return nullptr;
  }
  return engine;
}

void go_engine_destroy(go_engine *engine) {
  if (engine) {
    engine->Stop();
    delete engine;
  }
}

int go_engine_event_fd(go_engine *engine) { return engine->GetEventFd(); }

int go_engine_load(
  go_engine *engine, const char *organ_path, int with_sound, char **error) {
  std::string msg;
  const std::string path(organ_path ? organ_path : "");
  const bool isOk = engine->RunSync(
    [&]() { return engine->Load(path, with_sound != 0, msg); });

  if (!isOk)
    set_error(error, msg);
  return isOk;
}

char *go_engine_scene(go_engine *engine) {
  const std::string scene = engine->RunSync([&]() { return engine->Scene(); });

  return scene.empty() ? nullptr : dup_string(scene);
}

char *go_engine_organs(go_engine *engine) {
  return dup_string(engine->RunSync([&]() { return engine->Organs(); }));
}

int go_engine_load_organ(
  go_engine *engine, unsigned index, int with_sound, char **error) {
  std::string msg;
  const bool isOk = engine->RunSync(
    [&]() { return engine->LoadRegistered(index, with_sound != 0, msg); });

  if (!isOk)
    set_error(error, msg);
  return isOk;
}

char *go_engine_settings(go_engine *engine, int refresh_devices) {
  return dup_string(
    engine->RunSync([&]() { return engine->Settings(refresh_devices != 0); }));
}

int go_engine_set(
  go_engine *engine, const char *name, const char *value, char **error) {
  std::string msg;
  const std::string sName(name ? name : ""), sValue(value ? value : "");
  const bool isOk
    = engine->RunSync([&]() { return engine->Set(sName, sValue, msg); });

  if (!isOk)
    set_error(error, msg);
  return isOk;
}

int go_engine_save(go_engine *engine, char **error) {
  std::string msg;
  const bool isOk = engine->RunSync([&]() { return engine->Save(msg); });

  if (!isOk)
    set_error(error, msg);
  return isOk;
}

int go_engine_image(
  go_engine *engine, unsigned id, int *width, int *height, uint8_t **rgba) {
  return engine->RunSync(
    [&]() { return engine->Image(id, width, height, rgba); });
}

void go_engine_mouse(
  go_engine *engine, unsigned panel, int kind, int x, int y, int amount) {
  engine->CallAfter([=]() { engine->Mouse(panel, kind, x, y, amount); });
}

char *go_engine_events(go_engine *engine) {
  return dup_string(engine->RunSync([&]() { return engine->Events(); }));
}

int go_engine_load_progress(
  go_engine *engine, long *value, long *max, char **text) {
  long v, m;
  std::string t;
  GOLoadProgress &progress = engine->GetLoadProgress();

  progress.Get(v, m, t);
  if (value)
    *value = v;
  if (max)
    *max = m;
  if (text)
    *text = dup_string(t);
  return progress.IsLoading();
}

void go_engine_cancel_load(go_engine *engine) {
  engine->GetLoadProgress().Cancel();
}

void go_engine_free(void *ptr) { free(ptr); }
}
