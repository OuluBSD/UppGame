#include <LegacyRunner/LegacyRunner.h>
#include <LegacyRunner/PokerConfig.h>
#include <EditorCommon/ConfigFile.h>
#include <GameRules/EngineLog.h>

using namespace Upp;

// Console-only entry for the headless legacy runner. It never opens a GUI or
// needs an X display. GUI runs stay in PokerApp (--local-game-script without
// --headless attaches a GameTable there).
CONSOLE_APP_MAIN
{
	const Vector<String> args = ExtractPokerConfigArg(CommandLine());
	if (args.GetCount() > 0 && (args[0] == "--help" || args[0] == "-h" || args[0] == "-help")) {
		Cout() << "Usage: LegacyRunnerCli [--num-players N] [--start-cash N] [--game-speed N] [--ticks N]\n"
		       << "                       [--seed N] [--script path] [--project name] [--verbose]\n"
		       << "                       [--sleep-ms N] [--auto-human] [--no-wait] [--dump-loop-state-json path]\n"
		       << "                       [--deepcfr-model path --deepcfr-sha256 hex [--deepcfr-seats 1,2,...]]\n"
		       << "                       [--deepcfr-catalog json [--deepcfr-set name]] [--deepcfr-test-random]\n"
		       << "                       [--config path]\n"
		       << "DeepCFR model and seats default to the stored settings (see PokerConfigFilePath).\n"
		       << "Runs the headless scripted legacy game. --headless is implied.\n";
		Cout().Flush();
		std::_Exit(0);
	}

	Vector<String> script_args;
	script_args.Add("--local-game-script");
	script_args.Add("--headless");
	for (const String& a : args)
		script_args.Add(a);

	class ConfigFile config(nullptr, false, PreparePokerConfigFile());
	auto engineLog = std::make_shared<EngineLog>(&config);
	int rc = RunLocalGameScriptCli(script_args, config, *engineLog, nullptr);
	Cout().Flush();
	Cerr().Flush();
	std::_Exit(rc);
}
