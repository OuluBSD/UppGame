#ifndef _LegacyRunner_PokerConfig_h_
#define _LegacyRunner_PokerConfig_h_

// Per-user configuration shared by the GUI, the scripted runner and the engine window.
// The DeepCFR model settings live here, so they persist between launches instead of
// being passed on every command line. CLI flags still override the stored values.

#include <Core/Core.h>

NAMESPACE_UPP

class ConfigFile;

// Keys written by the New local game page (kept from the GUI, so existing files keep working).
extern const char* const kDeepCfrModelPathKey; // "LocalDeepCfrModelPath"
extern const char* const kDeepCfrSha256Key;    // "LocalDeepCfrSha256"
String SeatBackendKey(int seat);                // "LocalSeatBackend<seat>", 1 = DeepCFR, 0 = stock bot

// Replaces the default location for this process (the --config flag).
void SetPokerConfigPathOverride(const String& path);

// Removes "--config <file>" from the arguments (anywhere in the list), applies it as the
// override and returns the remaining arguments.
Vector<String> ExtractPokerConfigArg(const Vector<String>& args);

// The configuration file used when no override is set:
//   Windows: %APPDATA%\PokerApp\pkr.cfg
//   others:  $XDG_CONFIG_HOME/PokerApp/pkr.cfg, or ~/.config/PokerApp/pkr.cfg
String PokerConfigFilePath();

// Returns the path to use and creates its folder. With the default location, a
// pkr.cfg from the working directory (the old location) is copied once when the
// target does not exist yet.
String PreparePokerConfigFile();

struct DeepCfrConfig {
	String model_path;
	String model_sha256;
	Vector<int> seats; // seats 1..9 whose backend is DeepCFR
};

DeepCfrConfig ReadDeepCfrConfig(const class ConfigFile& cfg);

END_UPP_NAMESPACE

#endif
