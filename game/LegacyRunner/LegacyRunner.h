#ifndef _LegacyRunner_LegacyRunner_h_
#define _LegacyRunner_LegacyRunner_h_

// Headless scripted runner for the legacy engine (UppGame game/Poker).
// No CtrlLib or Form dependency: a GUI attaches through LegacyRunnerHost.

#include <Core/Core.h>
#include <memory>

NAMESPACE_UPP

class ConfigFile;
class EngineLog;
class Game;
class GuiInterface;

// Optional GUI attachment. Headless runs never call a host. PokerApp
// implements it on top of GameTable.
class LegacyRunnerHost {
public:
	virtual ~LegacyRunnerHost() {}
	virtual std::shared_ptr<GuiInterface> CreateGui() = 0;
	virtual void Attach(const std::shared_ptr<Game>& game, const String& project_name, bool script_controls_turns) = 0;
	virtual void Open() = 0;
	virtual bool IsOpen() const = 0;
	virtual void Close() = 0;
	virtual void Pump() = 0; // process pending UI events; must return
	virtual bool IsActionFlowPaused() const = 0;
	virtual int GetActionDelayMs() const = 0;
};

struct LegacyScriptOptions {
	int num_players = 10;
	int start_cash = 2000;
	int game_speed = 4;
	int max_ticks = 500;
	int sleep_ms = 5;
	int seed = -1;
	bool verbose = false;
	bool headless = false;
	bool auto_human_action = false;
	bool no_wait_between_actions = false;
	String project_name = "default";
	String script_path;
	String dump_loop_state_json;
};

// Runs a scripted local game and returns the process exit code.
int RunLocalGameScripted(const LegacyScriptOptions& options, class ConfigFile& config, EngineLog& engineLog,
                         LegacyRunnerHost* host);

// Parses the --local-game-script command line (args[0] is the mode flag),
// installs a verified DeepCFR decider when requested (fail closed), then runs
// the game. Returns the process exit code.
int RunLocalGameScriptCli(const Vector<String>& args, class ConfigFile& config, EngineLog& engineLog,
                          LegacyRunnerHost* host);

END_UPP_NAMESPACE

#endif
