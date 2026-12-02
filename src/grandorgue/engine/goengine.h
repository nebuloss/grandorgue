/*
 * Copyright 2006 Milan Digital Audio LLC
 * Copyright 2009-2026 GrandOrgue contributors (see AUTHORS)
 * License GPL-2.0 or later
 * (https://www.gnu.org/licenses/old-licenses/gpl-2.0.html).
 */

/*
 * The GrandOrgue engine as a library, for applications that draw the organ
 * console themselves.
 *
 * The engine runs wx's event loop in a thread of its own and never opens a
 * window or a display connection. Every function below may be called from
 * any thread except that one; they are serialized onto it. Panels are
 * exported as scenes (docs/scene.md in the organ project, the same format as
 * GrandOrgue --dump-scene, but texts are not measured: the application lays
 * them out with the font name, size and break width given).
 *
 * Strings returned are UTF-8 JSON, owned by the caller: release them with
 * go_engine_free(), like image buffers.
 */

#ifndef GOENGINE_H
#define GOENGINE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__GNUC__)
#define GO_ENGINE_API __attribute__((visibility("default")))
#else
#define GO_ENGINE_API
#endif

typedef struct go_engine go_engine;

enum go_engine_mouse {
  /* left button down: ends the previous gesture and starts a new one */
  GO_ENGINE_MOUSE_PRESS = 0,
  /* the pointer moves with the left button down */
  GO_ENGINE_MOUSE_DRAG = 1,
  GO_ENGINE_MOUSE_RELEASE = 2,
  GO_ENGINE_MOUSE_RIGHT_PRESS = 3,
  /* wheel: amount as wxMouseEvent::GetWheelRotation() */
  GO_ENGINE_MOUSE_SCROLL = 4,
};

/*
 * Starts the engine. instance_name is GrandOrgue's --instance (settings and
 * cache kept apart from other instances, may be NULL or empty), config_file
 * its --config (may be NULL or empty for the default).
 * @return NULL on failure, with *error set (when error is not NULL)
 */
GO_ENGINE_API go_engine *go_engine_new(
  const char *instance_name, const char *config_file, char **error);

/* Stops sound, closes the organ and stops the engine thread. */
GO_ENGINE_API void go_engine_destroy(go_engine *engine);

/*
 * An eventfd that becomes readable when go_engine_events() has something to
 * return. The engine owns and resets it.
 */
GO_ENGINE_API int go_engine_event_fd(go_engine *engine);

/*
 * Loads an organ (.organ file or .orgue package), closing the current one.
 * Without sound only the panels are loaded (no samples): controls still
 * work, nothing plays. With sound the audio and MIDI devices of the settings
 * are opened.
 * @return 1 on success, 0 on failure with *error set
 */
GO_ENGINE_API int go_engine_load(
  go_engine *engine, const char *organ_path, int with_sound, char **error);

/*
 * @return a JSON array of the organs GrandOrgue knows (installed packages,
 *   organs loaded before): {index, churchName, organBuilder,
 *   recordingDetail, path, odfPath, archiveId, lastUse (seconds since the
 *   epoch), isUsable, isLoaded}
 */
GO_ENGINE_API char *go_engine_organs(go_engine *engine);

/*
 * Loads the organ of that index in go_engine_organs(), as go_engine_load.
 */
GO_ENGINE_API int go_engine_load_organ(
  go_engine *engine, unsigned index, int with_sound, char **error);

/*
 * Saves the settings of the loaded organ (combinations, stop states,
 * volume...). Closing the organ, loading another or destroying the engine
 * saves them too when they changed.
 * @return 1 on success, 0 on failure with *error set
 */
GO_ENGINE_API int go_engine_save(go_engine *engine, char **error);

/*
 * @return the console settings as JSON: volume (dB), releaseLength (ms, 0:
 *   max), temperament (name), setterPosition, isModified (with an organ
 *   loaded: isLoaded), transpose, polyphony, temperaments [{name, title,
 *   group}], withSound, isAudioOpen, isPlaying, audioError, sampleRate,
 *   samplesPerBuffer, bitsPerSample, losslessCompression, audioDevice
 *   (index in audioDevices, -1 for the default), audioDevices [{index,
 *   name, fullName, port, api, channels, isDefault}], midiInputs [{name
 *   (logical, with " usb-<port path>" for USB devices), physicalName,
 *   isEnabled, isActive}] (probed each time), manuals [{index, name,
 *   firstKey, keys, keyboards [{device, channel (1 to 16, -1: any)}]}],
 *   learningManual (-1: none). The device list is probed once;
 *   refresh_devices probes it again (a device was plugged in). MIDI is
 *   read through ALSA only: JACK MIDI is turned off, as a JACK server
 *   bridges the ALSA ports and every note would come twice.
 */
GO_ENGINE_API char *go_engine_settings(go_engine *engine, int refresh_devices);

/*
 * Changes a setting, the value written as text: volume, releaseLength,
 * temperament, setterPosition, transpose, polyphony, audioDevice (-1: the
 * default), sampleRate, samplesPerBuffer (these three reopen the audio),
 * audioPanic (reopens the audio), meters (1: send meter events, 0: stop),
 * bitsPerSample (8 to 24 by 4) and losslessCompression (1 or 0): how the
 * samples are kept in memory, from the next load,
 * learnKeyboard (a manual index: the next key played assigns its device and
 * channel to that manual, and no other; -1: stop waiting), clearKeyboards (a
 * manual index: remove its keyboards), generalCancel (any value: every
 * control to its general cancel state, as the G.C. piston). The settings that
 * belong to the organ are saved with it, the others at once.
 * @return 1 on success, 0 on failure with *error set
 */
GO_ENGINE_API int go_engine_set(
  go_engine *engine, const char *name, const char *value, char **error);

/* @return the scene of the loaded organ, or NULL when none is loaded */
GO_ENGINE_API char *go_engine_scene(go_engine *engine);

/*
 * Copies an image of the scene as non-premultiplied RGBA, 4 bytes per pixel,
 * row after row.
 * @return 1 on success, 0 for an unknown id
 */
GO_ENGINE_API int go_engine_image(
  go_engine *engine, unsigned id, int *width, int *height, uint8_t **rgba);

/*
 * Mouse or touch input on a panel, in unscaled panel coordinates. Returns at
 * once; the result shows in the events.
 */
GO_ENGINE_API void go_engine_mouse(
  go_engine *engine, unsigned panel, int kind, int x, int y, int amount);

/*
 * @return a JSON array of what happened since the last call, possibly empty:
 *   {"type": "element", "panel": N, "element": {...}}: an element to redraw,
 *     written as in the scene (its index and state included);
 *   {"type": "message", "level": "error"|"warning"|"info", "title": "...",
 *     "text": "..."}: what GrandOrgue would show in a message box or log;
 *   {"type": "command", "name": "exit"}: a control asked to quit;
 *   {"type": "modified", "isModified": true|false}: the organ settings
 *     changed, or were saved.
 *   {"type": "settings"}: a setting changed (go_engine_settings tells);
 *   {"type": "keyboardAssigned", "manual": N, "device": "...", "channel":
 *     N}: a key played while learning assigned its keyboard;
 *   {"type": "keyPlayed", "device": "...", "channel": N}: a keyboard played
 *     a note (once per device and channel between two calls);
 *   {"type": "meters", "values": [polyphony use, output levels...]}: about
 *     14 times a second while meters are on, values from 0 (1: full).
 */
GO_ENGINE_API char *go_engine_events(go_engine *engine);

/*
 * The progress of the load going on, from any thread (the load blocks the
 * engine's): *value out of *max, and *text what is loading (to free with
 * go_engine_free; any of them may be NULL).
 * @return 1 while a load goes on, 0 otherwise
 */
GO_ENGINE_API int go_engine_load_progress(
  go_engine *engine, long *value, long *max, char **text);

/*
 * Stops the load going on, from any thread: it fails with "Loading
 * cancelled", and no organ is loaded.
 */
GO_ENGINE_API void go_engine_cancel_load(go_engine *engine);

GO_ENGINE_API void go_engine_free(void *ptr);

#ifdef __cplusplus
}
#endif

#endif /* GOENGINE_H */
