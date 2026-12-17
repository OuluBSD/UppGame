#include "LegacyRunner.h"
#include "TexasHoldemLocalGame.h"
#include <Poker/LocalEngineFactory.h>
#include <Poker/DeepCfrDecider.h>
#include <DeepCfrLegacyBridge/DeepCfrLegacyBridge.h>
#include <GameRules/Game.h>
#include <GameRules/PlayerData.h>
#include <GameRules/HandInterface.h>
#include <GameRules/BeroInterface.h>
#include <GameRules/BoardInterface.h>
#include <GameRules/PlayerInterface.h>
#include <GameRules/GuiInterface.h>
#include <GameRules/EngineLog.h>
#include <EditorCommon/ConfigFile.h>
#include "PokerConfig.h"
#include <ByteVM/ByteVM.h>
#include <EditorCommon/ProjectPaths.h>

constexpr int LOCAL_GAME_DEFAULT_NUM_PLAYERS = 10;
constexpr int LOCAL_GAME_DEFAULT_START_CASH = 2000;
constexpr int LOCAL_GAME_DEFAULT_SPEED = 4;

using namespace Upp;

NAMESPACE_UPP

namespace {

struct ScriptLoopContext {
	std::shared_ptr<Game> game;
	LegacyRunnerHost* host = nullptr;
	bool verbose = false;
	bool auto_human_action = false;
	bool no_wait_between_actions = false;
	int64 next_action_due_ms = 0;
};

static ScriptLoopContext* g_loop_ctx = nullptr;

static std::shared_ptr<BeroInterface> GetCurrentBero(const std::shared_ptr<Game>& game) {
	if (!game)
		return nullptr;
	std::shared_ptr<HandInterface> hand = game->getCurrentHand();
	if (!hand)
		return nullptr;
	return hand->getCurrentBeRo();
}

// NOTE: GetHumanOnTurn/ApplyHumanFold/ApplyHumanCheckCall/ApplyHumanRaiseTo/
// ApplyHumanAllIn used to be defined here as file-local statics. They have
// been moved to TexasHoldemLocalGame.cpp (as TexasHoldemGetHumanOnTurn/
// TexasHoldemApplyHuman*) so StepTexasHoldemLocalGameAction's automated
// `--step-actions` driver can share the exact same proven check/call math
// instead of reimplementing it. See task 0106. All call sites below now use
// the TexasHoldem-prefixed shared versions.

static PyValue builtin_log(const Vector<PyValue>& args, void*) {
	if (g_loop_ctx && g_loop_ctx->verbose && args.GetCount() > 0)
		Cout() << "SCRIPT: " << args[0].ToString() << "\n";
	return PyValue::None();
}

static PyValue builtin_auto_human_enabled(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx)
		return PyValue(false);
	return PyValue(g_loop_ctx->auto_human_action);
}

static PyValue builtin_has_hand(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue(false);
	return PyValue((bool)g_loop_ctx->game->getCurrentHand());
}

static PyValue builtin_is_game_over(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue(true);
	return PyValue(g_loop_ctx->game->isGameOver());
}

static PyValue builtin_get_pot(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue((int64)0);
	std::shared_ptr<HandInterface> hand = g_loop_ctx->game->getCurrentHand();
	if (!hand)
		return PyValue((int64)0);
	std::shared_ptr<BoardInterface> board = hand->getBoard();
	if (!board)
		return PyValue((int64)0);
	return PyValue((int64)board->getPot());
}

static PyValue builtin_get_stack(const Vector<PyValue>& args, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game || args.GetCount() < 1)
		return PyValue((int64)0);
	int idx = (int)args[0].AsInt();
	std::shared_ptr<PlayerInterface> p = g_loop_ctx->game->getPlayerByNumber(idx);
	if (!p)
		return PyValue((int64)0);
	return PyValue((int64)p->getMyCash());
}

static PyValue builtin_get_round(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue((int64)-1);
	std::shared_ptr<HandInterface> hand = g_loop_ctx->game->getCurrentHand();
	if (!hand)
		return PyValue((int64)-1);
	return PyValue((int64)(int)hand->getCurrentRound());
}

static PyValue builtin_start_new_hand(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game || g_loop_ctx->game->isGameOver())
		return PyValue::None(); // no hand after game over: keeps hand_id stable (issue 6)
	try {
		g_loop_ctx->game->initHand();
		g_loop_ctx->game->startHand();
	}
	catch (const Exc&) {
		return PyValue::None();
	}
	return PyValue::None();
}

static PyValue builtin_get_turn_id(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue((int64)-1);
	std::shared_ptr<BeroInterface> bero = GetCurrentBero(g_loop_ctx->game);
	if (!bero)
		return PyValue((int64)-1);
	return PyValue((int64)(int)bero->getCurrentPlayersTurnId());
}

static PyValue builtin_is_human_turn(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue(false);
	std::shared_ptr<BeroInterface> bero = GetCurrentBero(g_loop_ctx->game);
	if (!bero)
		return PyValue(false);
	int turn_id = (int)bero->getCurrentPlayersTurnId();
	if (turn_id < 0)
		return PyValue(false);
	std::shared_ptr<PlayerInterface> p = g_loop_ctx->game->getPlayerByUniqueId((unsigned)turn_id);
	if (!p)
		return PyValue(false);
	return PyValue(p->getMyType() == PLAYER_TYPE_HUMAN);
}

static PyValue builtin_set_human_action(const Vector<PyValue>& args, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game || args.GetCount() < 1)
		return PyValue::None();
	std::shared_ptr<BeroInterface> bero = GetCurrentBero(g_loop_ctx->game);
	if (!bero)
		return PyValue::None();
	int action_id = (int)args[0].AsInt();
	if (action_id == 0) TexasHoldemApplyHumanFold(g_loop_ctx->game, bero);
	else if (action_id == 1) TexasHoldemApplyHumanCheckCall(g_loop_ctx->game, bero);
	else if (action_id == 2) {
		int target_total = bero->getHighestSet() + max(bero->getMinimumRaise(), 1);
		TexasHoldemApplyHumanRaiseTo(g_loop_ctx->game, bero, target_total);
	}
	else if (action_id == 3) TexasHoldemApplyHumanAllIn(g_loop_ctx->game, bero);
	return PyValue::None();
}

static PyValue builtin_set_human_bet(const Vector<PyValue>& args, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game || args.GetCount() < 1)
		return PyValue::None();
	std::shared_ptr<BeroInterface> bero = GetCurrentBero(g_loop_ctx->game);
	if (!bero)
		return PyValue::None();
	int target_total = (int)args[0].AsInt();
	TexasHoldemApplyHumanRaiseTo(g_loop_ctx->game, bero, target_total);
	return PyValue::None();
}

static PyValue builtin_next_player(const Vector<PyValue>&, void*) {
	if (!g_loop_ctx || !g_loop_ctx->game)
		return PyValue::None();
	if (g_loop_ctx->host && g_loop_ctx->host->IsActionFlowPaused())
		return PyValue::None();
	if (!g_loop_ctx->no_wait_between_actions) {
		int delay_ms = g_loop_ctx->host ? g_loop_ctx->host->GetActionDelayMs() : 0;
		if (delay_ms > 0) {
			int64 now = msecs();
			if (now < g_loop_ctx->next_action_due_ms)
				return PyValue::None();
			g_loop_ctx->next_action_due_ms = now + delay_ms;
		}
	}
	std::shared_ptr<BeroInterface> bero = GetCurrentBero(g_loop_ctx->game);
	if (bero)
		bero->nextPlayer();
	return PyValue::None();
}

class LocalLoopScript {
	PyVM vm;
	Vector<PyIR> ir;
	String error;

public:
	LocalLoopScript() {
		vm.GetGlobalsRW().SetItem(PyValue("log"), PyValue::Function("log", builtin_log));
		vm.GetGlobalsRW().SetItem(PyValue("auto_human_enabled"), PyValue::Function("auto_human_enabled", builtin_auto_human_enabled));
		vm.GetGlobalsRW().SetItem(PyValue("has_hand"), PyValue::Function("has_hand", builtin_has_hand));
		vm.GetGlobalsRW().SetItem(PyValue("is_game_over"), PyValue::Function("is_game_over", builtin_is_game_over));
		vm.GetGlobalsRW().SetItem(PyValue("get_pot"), PyValue::Function("get_pot", builtin_get_pot));
		vm.GetGlobalsRW().SetItem(PyValue("get_stack"), PyValue::Function("get_stack", builtin_get_stack));
		vm.GetGlobalsRW().SetItem(PyValue("get_round"), PyValue::Function("get_round", builtin_get_round));
		vm.GetGlobalsRW().SetItem(PyValue("start_new_hand"), PyValue::Function("start_new_hand", builtin_start_new_hand));
		vm.GetGlobalsRW().SetItem(PyValue("get_turn_id"), PyValue::Function("get_turn_id", builtin_get_turn_id));
		vm.GetGlobalsRW().SetItem(PyValue("is_human_turn"), PyValue::Function("is_human_turn", builtin_is_human_turn));
		vm.GetGlobalsRW().SetItem(PyValue("set_human_action"), PyValue::Function("set_human_action", builtin_set_human_action));
		vm.GetGlobalsRW().SetItem(PyValue("set_human_bet"), PyValue::Function("set_human_bet", builtin_set_human_bet));
		vm.GetGlobalsRW().SetItem(PyValue("next_player"), PyValue::Function("next_player", builtin_next_player));
	}

	bool Load(const String& code, ScriptLoopContext& ctx) {
		error.Clear();
		try {
			Tokenizer tokenizer;
			tokenizer.SkipPythonComments(true);
			if (!tokenizer.Process(code, "texas_holdem_loop.py")) {
				error = "tokenization failed";
				return false;
			}
			tokenizer.CombineTokens();
			ir.Clear();
			PyCompiler compiler(tokenizer.GetTokens());
			compiler.Compile(ir);
			vm.SetIR(ir);
			g_loop_ctx = &ctx;
			vm.Run();
			g_loop_ctx = nullptr;
			if (vm.GetGlobals().GetItem(PyValue("game_loop_tick")).IsNone()) {
				error = "missing function: game_loop_tick";
				return false;
			}
			return true;
		}
		catch (const Exc& e) {
			g_loop_ctx = nullptr;
			error = e;
			return false;
		}
	}

	bool Tick(ScriptLoopContext& ctx) {
		error.Clear();
		try {
			PyValue func = vm.GetGlobals().GetItem(PyValue("game_loop_tick"));
			if (func.IsNone()) {
				error = "missing function: game_loop_tick";
				return false;
			}
			g_loop_ctx = &ctx;
			vm.Call(func, Vector<PyValue>());
			g_loop_ctx = nullptr;
			return true;
		}
		catch (const Exc& e) {
			g_loop_ctx = nullptr;
			error = e;
			return false;
		}
	}

	const String& GetError() const { return error; }
};

static String GetDefaultLoopScript() {
	return
		"def game_loop_tick():\n"
		"    if is_game_over():\n"
		"        return\n"
		"    if not has_hand():\n"
		"        start_new_hand()\n"
		"        return\n"
		"    turn_id = get_turn_id()\n"
		"    if turn_id >= 0:\n"
		"        if not auto_human_enabled():\n"
		"            return\n"
		"        if is_human_turn():\n"
		"            # 0=fold, 1=check, 2=raise, 3=allin\n"
		"            set_human_action(1)\n"
		"        next_player()\n"
		"    elif not is_game_over():\n"
		"        start_new_hand()\n";
}

static String GetDefaultLoopScriptPath() {
	return AppendFileName(AppendFileName(GetCurrentDirectory(), "gamescreen/default/platforms"),
	                     "texas-holdem.local-loop.py");
}

struct LoopStateRecord : Moveable<LoopStateRecord> {
	int tick = 0;
	int hand_id = 0;
	int round = -1;
	int turn_id = -1;
	int pot = 0;
	int hero_stack = 0;
	int hero_bet = 0;
	bool hero_turn = false;

	void Jsonize(JsonIO& jio) {
		jio("tick", tick)
		   ("hand_id", hand_id)
		   ("round", round)
		   ("turn_id", turn_id)
		   ("pot", pot)
		   ("hero_stack", hero_stack)
		   ("hero_bet", hero_bet)
		   ("hero_turn", hero_turn);
	}
};

struct LoopStateDump : Moveable<LoopStateDump> {
	String project;
	String script_path;
	int seed = -1;
	int max_ticks = 0;
	Vector<LoopStateRecord> states;

	void Jsonize(JsonIO& jio) {
		jio("project", project)
		   ("script_path", script_path)
		   ("seed", seed)
		   ("max_ticks", max_ticks)
		   ("states", states);
	}
};

class ScriptLoopGui : public GuiInterface {
public:
	virtual bool isTestMode() const override { return true; }
	virtual void initGui(int) override {}
	virtual void refreshGameLabels(TexasRound) const override {}
	virtual void nextRoundCleanGui() override {}
	virtual void logNewGameHandMsg(int, int) override {}
	virtual void flushLogAtGame(int) override {}
	virtual void logNewBlindsSetsMsg(int, int, String, String) override {}
	virtual void flushLogAtHand() override {}
	virtual void dealHoleCards() override {}
	virtual void refreshPot() override {}
	virtual void refreshSet() override {}
	virtual void nextPlayerAnimation() override {}
	virtual void flipHolecardsAllIn() override {}
	virtual void logDealBoardCardsMsg(int, int, int, int, int = -1, int = -1) override {}
	virtual void refreshGroupbox(int, int) override {}
	virtual void preflopAnimation1() override {}
	virtual void flopAnimation1() override {}
	virtual void turnAnimation1() override {}
	virtual void riverAnimation1() override {}
	virtual void postRiverAnimation1() override {}
	virtual void logPlayerActionMsg(String, int, int) override {}
	virtual void logFlipHoleCardsMsg(String, int, int, int = -1, String = "shows") override {}
	virtual void logWinningHandMsg(String, String, int) override {}
	virtual void dealBeRoCards(TexasRound) override {}
	virtual void beRoAnimation2(TexasRound) override {}
	virtual void meInAction() override {}
	virtual void postRiverRunAnimation1() override {}
	virtual void refreshCash() override {}
	virtual void refreshAction(int, int) override {}
	virtual void SignalNetClientError(int, int) override {}
};

}

// Scripted assertion: the pot a board reports must equal the chips committed in
// the hand (sum of roundStart - cash over the seats). Skipped before a hand exists
// and once winners are set: payouts move chips back to cash while the pot still
// holds the whole amount.
static bool PotMatchesCommitments(const std::shared_ptr<Game>& game, int& expected, int& actual)
{
	std::shared_ptr<HandInterface> hand = game->getCurrentHand();
	if (!hand)
		return true;
	std::shared_ptr<BoardInterface> board = hand->getBoard();
	PlayerList seats = hand->getSeatsList();
	if (!board || !seats || !board->getWinners().IsEmpty())
		return true;
	expected = 0;
	for (auto& p : *seats)
		expected += p->getMyRoundStartCash() - p->getMyCash();
	actual = board->getPot();
	return expected == actual;
}

int RunLocalGameScripted(const LegacyScriptOptions& o, class ConfigFile& config, EngineLog& engineLog, LegacyRunnerHost* host)
{
	const int numPlayers = o.num_players;
	const int startCash = o.start_cash;
	const int gameSpeed = o.game_speed;
	const String& project_name = o.project_name;
	const String& script_path = o.script_path;
	const int max_ticks = o.max_ticks;
	const int sleep_ms = o.sleep_ms;
	const int seed = o.seed;
	const bool verbose = o.verbose;
	const String& dump_loop_state_json = o.dump_loop_state_json;
	const bool headless = o.headless;
	const bool auto_human_action = o.auto_human_action;
	const bool no_wait_between_actions = o.no_wait_between_actions;
	PlayerDataList pdList;
	String humanNick = config.readConfigString("Nick");
	if (humanNick.IsEmpty())
		humanNick = "Player";
	pdList.push_back(std::make_shared<PlayerData>(0, 0, PLAYER_TYPE_HUMAN, PLAYER_RIGHTS_ADMIN, true));
	pdList.back()->SetName(humanNick);
	for (int i = 1; i < numPlayers; i++) {
		pdList.push_back(std::make_shared<PlayerData>(i, i, PLAYER_TYPE_COMPUTER, PLAYER_RIGHTS_NORMAL, false));
		pdList.back()->SetName(Format("Computer %d", i));
	}

	GameData gData;
	gData.maxNumberOfPlayers = numPlayers;
	gData.startMoney = startCash;
	gData.firstSmallBlind = 10;
	gData.guiSpeed = gameSpeed;
	StartData sData;
	sData.numberOfPlayers = numPlayers;
	sData.startDealerPlayerId = 0;

	// Headless runs never touch a GUI. A GUI run gets its table from the host.
	LegacyRunnerHost* gui_host = nullptr;
	std::shared_ptr<GuiInterface> gui;
	if (headless)
		gui = std::make_shared<ScriptLoopGui>();
	else {
		if (!host) {
			Cerr() << "error: a GUI run needs a LegacyRunnerHost\n";
			return 2;
		}
		gui = host->CreateGui();
		gui_host = host;
		if (!gui)
			return 2;
	}
	auto factory = std::make_shared<LocalEngineFactory>();
	auto game = std::make_shared<Game>(gui.get(), factory, pdList, gData, sData, 1, &engineLog, &config);
	if (seed >= 0)
		game->SetBaseSeed(seed);
	game->setVerbose(verbose);
	const bool script_controls_turns = headless || auto_human_action || no_wait_between_actions;
	if (gui_host)
		gui_host->Attach(game, project_name, script_controls_turns);

	String active_script_path = script_path;
	if (active_script_path.IsEmpty()) {
		String platform_loop = GetPlatformLocalLoopScriptPath(project_name, "texas-holdem");
		if (FileExists(platform_loop))
			active_script_path = platform_loop;
	}
	if (active_script_path.IsEmpty())
		active_script_path = ResolveProjectLocalLoopScriptPath(project_name);
	if (active_script_path.IsEmpty()) {
		String default_path = GetDefaultLoopScriptPath();
		if (FileExists(default_path))
			active_script_path = default_path;
	}

	String code;
	bool script_from_file = false;
	Time script_mtime;
	if (!active_script_path.IsEmpty()) {
		if (!FileExists(active_script_path)) {
			Cerr() << "error: loop script not found: " << active_script_path << "\n";
			return 2;
		}
		code = LoadFile(active_script_path);
		script_mtime = FileGetTime(active_script_path);
		script_from_file = true;
	}
	if (code.IsEmpty())
		code = GetDefaultLoopScript();

	ScriptLoopContext ctx;
	ctx.game = game;
	ctx.host = gui_host;
	ctx.verbose = verbose;
	ctx.auto_human_action = auto_human_action;
	ctx.no_wait_between_actions = no_wait_between_actions;
	std::unique_ptr<LocalLoopScript> loop = std::make_unique<LocalLoopScript>();
	if (!loop->Load(code, ctx)) {
		Cerr() << "error: failed to load loop script: " << loop->GetError() << "\n";
		return 3;
	}
	if (verbose && script_from_file)
		Cout() << "loop_script_loaded path=" << active_script_path << "\n";

	LoopStateDump dump;
	dump.project = project_name;
	dump.script_path = active_script_path;
	dump.seed = seed;
	dump.max_ticks = max_ticks;

	game->initHand();
	game->startHand();

	const bool unlimited_ticks = max_ticks < 0;
	int tick = 0;
	bool pot_violation = false;
	auto run_tick = [&]() -> bool {
		if (script_from_file) {
			Time now_mtime = FileGetTime(active_script_path);
			if (now_mtime != script_mtime) {
				String reloaded_code = LoadFile(active_script_path);
				if (!reloaded_code.IsEmpty()) {
					std::unique_ptr<LocalLoopScript> reloaded = std::make_unique<LocalLoopScript>();
					if (reloaded->Load(reloaded_code, ctx)) {
						loop = std::move(reloaded);
						script_mtime = now_mtime;
						if (verbose)
							Cout() << "loop_script_reloaded path=" << active_script_path << " tick=" << tick << "\n";
					}
					else {
						Cerr() << "warning: loop script reload failed at tick " << tick << ": " << reloaded->GetError() << "\n";
					}
				}
			}
		}
		// In GUI default mode we keep native C++ turn flow (manual hero actions, slider-paced bots).
		// Script turn-driving is only enabled for testing codepaths (headless/--auto-human/--no-wait).
		if (script_controls_turns) {
			if (!loop->Tick(ctx)) {
				Cerr() << "error: loop script tick failed at tick " << tick << ": " << loop->GetError() << "\n";
				return false;
			}
		}
		{
			int expected = 0, actual = 0;
			if (!PotMatchesCommitments(game, expected, actual)) {
				Cerr() << "error: pot invariant violated at tick " << tick << ": pot=" << actual
				       << " committed=" << expected << "\n";
				pot_violation = true;
				return false;
			}
		}
		{
			LoopStateRecord& rec = dump.states.Add();
			rec.tick = tick;
			rec.hand_id = game->getCurrentHandID();
			auto hand = game->getCurrentHand();
			if (hand) {
				rec.round = (int)hand->getCurrentRound();
				auto board = hand->getBoard();
				if (board)
					rec.pot = board->getPot();
				auto bero = hand->getCurrentBeRo();
				if (bero)
					rec.turn_id = (int)bero->getCurrentPlayersTurnId();
			}
			auto hero = game->getPlayerByNumber(0);
			if (hero) {
				rec.hero_stack = hero->getMyCash();
				rec.hero_bet = hero->getMySet();
				rec.hero_turn = hero->getMyTurn();
			}
		}
		if (gui_host)
			gui_host->Pump();
		if (sleep_ms > 0)
			Sleep(sleep_ms);
		tick++;
		return true;
	};

	if (gui_host) {
		gui_host->Open();
		while (gui_host->IsOpen()) {
			if (!unlimited_ticks && tick >= max(1, max_ticks))
				break;
			if (!run_tick())
				return pot_violation ? 5 : 4;
			if (game->isGameOver())
				break; // a finished game starts no more hands, whatever the tick limit
		}
		if (gui_host->IsOpen())
			gui_host->Close();
	}
	else {
		while (unlimited_ticks || tick < max(1, max_ticks)) {
			if (!run_tick())
				return pot_violation ? 5 : 4;
			if (game->isGameOver())
				break;
		}
	}

	if (!dump_loop_state_json.IsEmpty()) {
		RealizeDirectory(GetFileFolder(dump_loop_state_json));
		SaveFile(dump_loop_state_json, StoreAsJson(dump));
		if (verbose)
			Cout() << "loop_state_dump=" << dump_loop_state_json << "\n";
	}

	Cout() << Format("script_loop_done hand_id=%d game_over=%d\n", game->getCurrentHandID(), game->isGameOver() ? 1 : 0);
	return 0;
}

// --- CLI: --local-game-script (argument parsing, DeepCFR seat install) ---------
int RunLocalGameScriptCli(const Vector<String>& args, class ConfigFile& config, EngineLog& engineLog, LegacyRunnerHost* host)
{
	int num_players = LOCAL_GAME_DEFAULT_NUM_PLAYERS;
	int start_cash = LOCAL_GAME_DEFAULT_START_CASH;
	int game_speed = LOCAL_GAME_DEFAULT_SPEED;
	int max_ticks = 500;
	int sleep_ms = 5;
	int seed = -1;
	bool verbose = false;
	bool headless = false;
	bool has_ticks = false;
	bool auto_human_action = false;
	bool no_wait_between_actions = false;
	bool has_auto_human_arg = false;
	bool has_no_wait_arg = false;
	String project_name = "default";
	String script_path;
	String dump_loop_state_json;
	String deepcfr_model;
	String deepcfr_sha256;
	String deepcfr_seats;
	String deepcfr_sampling;
	String deepcfr_temperature;
	String deepcfr_ensemble_dir;
	int deepcfr_iteration_from = 1;
	int deepcfr_iteration_to = 30;
	bool deepcfr_model_cli = false;
	String deepcfr_catalog;
	String deepcfr_set;
	bool deepcfr_test_random = false;
	for (int i = 1; i < args.GetCount(); i++) {
		String a = args[i];
		auto need = [&](const char* name)->String {
			if (i + 1 >= args.GetCount()) {
				Cerr() << "Missing value for " << name << "\n";
				return String();
			}
			return args[++i];
		};
		if (a == "--script") script_path = need("--script");
		else if (a == "--project") project_name = need("--project");
		else if (a == "--num-players") num_players = max(2, StrInt(need("--num-players")));
		else if (a == "--start-cash") start_cash = max(100, StrInt(need("--start-cash")));
		else if (a == "--game-speed") game_speed = max(1, StrInt(need("--game-speed")));
		else if (a == "--ticks") { max_ticks = max(1, StrInt(need("--ticks"))); has_ticks = true; }
		else if (a == "--sleep-ms") sleep_ms = max(0, StrInt(need("--sleep-ms")));
		else if (a == "--seed") seed = max(0, StrInt(need("--seed")));
		else if (a == "--dump-loop-state-json") dump_loop_state_json = need("--dump-loop-state-json");
		else if (a == "--verbose") verbose = true;
		else if (a == "--headless" || a == "--cli") headless = true;
		else if (a == "--auto-human") { auto_human_action = true; has_auto_human_arg = true; }
		else if (a == "--no-wait") { no_wait_between_actions = true; has_no_wait_arg = true; }
		else if (a == "--deepcfr-model") { deepcfr_model = need("--deepcfr-model"); deepcfr_model_cli = true; }
		else if (a == "--deepcfr-sha256") deepcfr_sha256 = need("--deepcfr-sha256");
		else if (a == "--deepcfr-seats") deepcfr_seats = need("--deepcfr-seats");
		else if (a == "--deepcfr-sampling") deepcfr_sampling = need("--deepcfr-sampling");
		else if (a == "--deepcfr-temperature") deepcfr_temperature = need("--deepcfr-temperature");
		else if (a == "--deepcfr-ensemble") deepcfr_ensemble_dir = need("--deepcfr-ensemble");
		else if (a == "--deepcfr-iteration-from") deepcfr_iteration_from = ScanInt(need("--deepcfr-iteration-from"));
		else if (a == "--deepcfr-iteration-to") deepcfr_iteration_to = ScanInt(need("--deepcfr-iteration-to"));
		else if (a == "--deepcfr-catalog") deepcfr_catalog = need("--deepcfr-catalog");
		else if (a == "--deepcfr-set") deepcfr_set = need("--deepcfr-set");
		else if (a == "--deepcfr-test-random") deepcfr_test_random = true;
		else if (a == "--fastcrash") { /* handled globally */ }
		else {				Cerr() << "Unknown arg: " << a << "\n";
			Cerr() << "Usage: --local-game-script [--project name] [--script path] [--num-players N] [--start-cash N] [--game-speed N] [--ticks N] [--sleep-ms N] [--seed N] [--dump-loop-state-json path] [--verbose] [--headless|--cli] [--auto-human] [--no-wait]\n";
			return 1;
		}
	}
	if (headless) {
		if (!has_auto_human_arg) auto_human_action = true;
		if (!has_no_wait_arg) no_wait_between_actions = true;
	}
	if (!has_ticks && !headless)
		max_ticks = -1; // GUI mode runs until window is closed by user.
	// DeepCFR seats persisted in the config (New local game page) apply when the CLI
	// gives no DeepCFR selection. CLI values override the stored ones, key by key.
	if (!deepcfr_test_random && deepcfr_catalog.IsEmpty() && deepcfr_ensemble_dir.IsEmpty() && deepcfr_model.IsEmpty()) {
		DeepCfrConfig stored = ReadDeepCfrConfig(config);
		Vector<int> stored_seats;
		for (int seat : stored.seats)
			if (seat < num_players)
				stored_seats.Add(seat);
		if (!stored_seats.IsEmpty()) {
			if (stored.model_path.IsEmpty()) {
				Cerr() << "DeepCFR seats are set in the config but no model path is configured ("
				       << PokerConfigFilePath() << ")\n";
				return 2;
			}
			deepcfr_model = stored.model_path;
			if (deepcfr_sha256.IsEmpty())
				deepcfr_sha256 = stored.model_sha256;
			if (deepcfr_seats.IsEmpty()) {
				for (int i = 0; i < stored_seats.GetCount(); i++)
					deepcfr_seats << (i ? "," : "") << stored_seats[i];
			}
			Cout() << "[deepcfr] model and seats from config " << PokerConfigFilePath() << "\n";
		}
	}
	if (deepcfr_test_random && !deepcfr_model.IsEmpty()) {
		Cerr() << "--deepcfr-test-random and --deepcfr-model are mutually exclusive\n";
		return 2;
	}
	if (!deepcfr_sampling.IsEmpty() && deepcfr_sampling != "sample" && deepcfr_sampling != "argmax") {
		Cerr() << "the deepcfr sampling mode must be argmax or sample";
		return 2;
	}
	if (!deepcfr_ensemble_dir.IsEmpty() && deepcfr_model_cli && !deepcfr_model.IsEmpty()) {
		Cerr() << "the deepcfr ensemble and model flags are mutually exclusive";
		return 2;
	}
	if (!deepcfr_catalog.IsEmpty() && !deepcfr_model.IsEmpty()) {
		Cerr() << "--deepcfr-catalog and --deepcfr-model are mutually exclusive\n";
		return 2;
	}
	if (deepcfr_test_random) {
		// TEST ONLY: exercises every legacy action branch with pseudo-random
		// probabilities. This is not a DeepCFR policy.
		SetDeepCfrDeciderFactory(MakeTestRandomDeciderFactory(seed < 0 ? 1u : (unsigned)seed));
		if (deepcfr_sampling == "sample")
			SetDeepCfrDecisionSampling(1, deepcfr_temperature.IsEmpty() ? 1.0 : ScanDouble(deepcfr_temperature));
		config.writeConfigInt("AI_BACKEND", AI_BACKEND_DEEPCFR);
		Cout() << "[deepcfr] TEST-ONLY random policy (no model) installed\n";
	}
	else if (!deepcfr_model.IsEmpty() || !deepcfr_ensemble_dir.IsEmpty()) {
		// Fail closed: the seats only get a DeepCFR decider when the verified
		// copy loads (or the ensemble directory provides the per-iteration
		// advantage nets); otherwise the run stops before any hand is dealt.
		Vector<int> seatIds;
		for (const String& part : Split(deepcfr_seats, ',')) {
			String t = TrimBoth(part);
			if (!t.IsEmpty()) seatIds.Add(StrInt(t));
		}
		DeepCfrDeciderFactory factory;
		String err;
		if (!deepcfr_ensemble_dir.IsEmpty()) {
			if (!MakeEnsembleTrajectorySamplingFactory(deepcfr_ensemble_dir, deepcfr_iteration_from,
			                                          deepcfr_iteration_to, seatIds, factory, err)) {
				Cerr() << "the deepcfr ensemble seat setup failed: " << err;
				std::_Exit(2);
			}
		} else if (!MakeVerifiedDeepCfrDeciderFactory(deepcfr_model, deepcfr_sha256, seatIds, factory, err)) {
			Cerr() << "DeepCFR seat setup failed: " << err << "\n";
			return 2;
		}
		SetDeepCfrDeciderFactory(factory);
		if (deepcfr_sampling == "sample")
			SetDeepCfrDecisionSampling(1, deepcfr_temperature.IsEmpty() ? 1.0 : ScanDouble(deepcfr_temperature));
		config.writeConfigInt("AI_BACKEND", AI_BACKEND_DEEPCFR);
		Cout() << "[deepcfr] verified policy installed (sha256 " << ToUpper(deepcfr_sha256) << "), seats: "
		       << (seatIds.IsEmpty() ? String("all computer seats") : deepcfr_seats) << "\n";
	}
	else if (!deepcfr_catalog.IsEmpty()) {
		// Catalog-driven selection: same fail-closed verification, with the
		// checkpoint metadata (hashes, arch, iteration, provenance, lineage)
		// carried by the catalog instead of individual flags.
		Vector<int> seatIds;
		for (const String& part : Split(deepcfr_seats, ',')) {
			String t = TrimBoth(part);
			if (!t.IsEmpty()) seatIds.Add(StrInt(t));
		}
		DeepCfrDeciderFactory factory;
		String err;
		if (!MakeVerifiedDeepCfrDeciderFactoryFromCatalog(deepcfr_catalog, deepcfr_set, seatIds, factory, err)) {
			Cerr() << "DeepCFR catalog seat setup failed: " << err << "\n";
			return 2;
		}
		SetDeepCfrDeciderFactory(factory);
		if (deepcfr_sampling == "sample")
			SetDeepCfrDecisionSampling(1, deepcfr_temperature.IsEmpty() ? 1.0 : ScanDouble(deepcfr_temperature));
		config.writeConfigInt("AI_BACKEND", AI_BACKEND_DEEPCFR);
		Cout() << "[deepcfr] verified policy installed from catalog " << deepcfr_catalog
		       << " (set: " << (deepcfr_set.IsEmpty() ? String("highest iteration") : deepcfr_set)
		       << "), seats: " << (seatIds.IsEmpty() ? String("all computer seats") : deepcfr_seats) << "\n";
	}
	LegacyScriptOptions options;
	options.num_players = num_players;
	options.start_cash = start_cash;
	options.game_speed = game_speed;
	options.max_ticks = max_ticks;
	options.sleep_ms = sleep_ms;
	options.seed = seed;
	options.verbose = verbose;
	options.headless = headless;
	options.auto_human_action = auto_human_action;
	options.no_wait_between_actions = no_wait_between_actions;
	options.project_name = project_name;
	options.script_path = script_path;
	options.dump_loop_state_json = dump_loop_state_json;
	return RunLocalGameScripted(options, config, engineLog, host);
}

END_UPP_NAMESPACE
