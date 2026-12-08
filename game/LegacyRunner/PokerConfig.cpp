#include "PokerConfig.h"
#include <EditorCommon/ConfigFile.h>

NAMESPACE_UPP

const char* const kDeepCfrModelPathKey = "LocalDeepCfrModelPath";
const char* const kDeepCfrSha256Key = "LocalDeepCfrSha256";

String SeatBackendKey(int seat)
{
	return Format("LocalSeatBackend%d", seat);
}

static String& ConfigPathOverride()
{
	static String path;
	return path;
}

void SetPokerConfigPathOverride(const String& path)
{
	ConfigPathOverride() = TrimBoth(path);
}

Vector<String> ExtractPokerConfigArg(const Vector<String>& args)
{
	Vector<String> rest;
	for (int i = 0; i < args.GetCount(); i++) {
		if (args[i] == "--config" && i + 1 < args.GetCount()) {
			SetPokerConfigPathOverride(args[++i]);
			continue;
		}
		rest.Add(args[i]);
	}
	return rest;
}

String PokerConfigFilePath()
{
	if (!ConfigPathOverride().IsEmpty())
		return ConfigPathOverride();
#ifdef PLATFORM_WIN32
	String dir = AppendFileName(GetAppDataFolder(), "PokerApp");
#else
	String base = TrimBoth(GetEnv("XDG_CONFIG_HOME"));
	if (base.IsEmpty())
		base = GetHomeDirFile(".config");
	String dir = AppendFileName(base, "PokerApp");
#endif
	return AppendFileName(dir, "pkr.cfg");
}

String PreparePokerConfigFile()
{
	bool is_default = ConfigPathOverride().IsEmpty();
	String path = PokerConfigFilePath();
	RealizeDirectory(GetFileFolder(path));
	if (is_default && !FileExists(path) && FileExists("pkr.cfg"))
		FileCopy("pkr.cfg", path);
	return path;
}

DeepCfrConfig ReadDeepCfrConfig(const class ConfigFile& cfg)
{
	DeepCfrConfig c;
	c.model_path = TrimBoth(cfg.readConfigString(kDeepCfrModelPathKey));
	c.model_sha256 = TrimBoth(cfg.readConfigString(kDeepCfrSha256Key));
	for (int seat = 1; seat <= 9; seat++)
		if (cfg.readConfigInt(SeatBackendKey(seat)) == 1)
			c.seats.Add(seat);
	return c;
}

END_UPP_NAMESPACE
