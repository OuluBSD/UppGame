#ifndef _GameCommon_Poker_DeepCfrDecider_h_
#define _GameCommon_Poker_DeepCfrDecider_h_

// Plain-type interface between the legacy engine (DeepCfrPlayer) and a loaded
// DeepCFR arch1 policy. This header deliberately includes neither GameRules nor
// DeepCFR/Cfr types: the implementation lives in its own package (PokerApp
// DeepCfrLegacyBridge), so the Cfr ActionVec typedef never meets the legacy
// GameRules ActionVec in one translation unit (see PokerEngineSession.h).

#include <Core/Core.h>
#include <functional>
#include <memory>
#include <vector>

NAMESPACE_UPP

// One public event of the virtualized two-party hand. Seat 0 is the hero that
// asks for the policy; seat 1 is the single virtual opponent that stands for
// every other player at the table.
struct DeepCfrVirtualEvent {
	enum Kind { HandStarted, BlindPosted, Action, BoardDealt };
	enum Act { Fold, CheckCall, RaiseTo, AllIn };
	Kind kind = HandStarted;
	int seat = 0;      // 0 = hero, 1 = virtual opponent
	int amount = 0;    // chips added by this event (blinds and actions)
	Act act = CheckCall;
};

// Arch1 raise-bucket centers (policy outputs 3..15, pot-relative sizing).
// Mirrors LlmPlayer/Arch1ActionMapping.h; the bridge refuses to install a model
// whose mapping header disagrees with these values.
constexpr int kDeepCfrRaiseBuckets = 13;
constexpr double kDeepCfrRaiseCenters[kDeepCfrRaiseBuckets] = {
	0.10, 0.20, 0.25, 0.35, 0.50, 0.75, 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 10.0
};

// Observation for one hero decision. Values are the virtualized two-party view.
struct DeepCfrQuery {
	int hole[2] = {-1, -1};     // PKR numbering: rank = card % 13, suit = card / 13
	int board[5] = {-1, -1, -1, -1, -1};
	int board_count = 0;
	int stack = 0;              // hero chips behind
	int street_committed = 0;   // hero total on this street
	int current_bet = 0;        // max(hero street, virtual opponent street)
	int to_call = 0;            // virtual: current_bet - street_committed
	int min_raise = 0;
	int max_target = 0;         // hero street total when all-in
	bool can_raise = false;
	int pot = 0;                // all chips in the pot, blinds included
	// Events since the previous query of this hand, in order.
	std::vector<DeepCfrVirtualEvent> events;
};

class DeepCfrDecider {
public:
	virtual ~DeepCfrDecider() {}
	// Feeds the new events, then returns the 16 arch1 policy probabilities for
	// the query (order: fold, call/check, all-in, 13 raise buckets). An empty
	// vector means the policy could not be queried; the caller then plays a
	// legal fallback.
	virtual std::vector<double> PolicyProbs(const DeepCfrQuery& query) = 0;
};

// Installed once by the application (before the table is created). Given the
// seat id it returns a decider for a DeepCFR seat, or nullptr for a seat the
// installed model does not cover (that seat keeps the PokerTh baseline).
using DeepCfrDeciderFactory = std::function<std::shared_ptr<DeepCfrDecider>(int seat)>;
void SetDeepCfrDeciderFactory(DeepCfrDeciderFactory factory);
void SetDeepCfrDecisionSampling(int mode, double temperature);
DeepCfrDeciderFactory GetDeepCfrDeciderFactory();

END_UPP_NAMESPACE

#endif
