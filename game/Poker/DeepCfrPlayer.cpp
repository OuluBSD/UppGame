#include <Poker/DeepCfrPlayer.h>
#include <GameRules/HandInterface.h>
#include <GameRules/BeroInterface.h>
#include <GameRules/BoardInterface.h>
#include <GameRules/GuiInterface.h>

#include <cmath>

NAMESPACE_UPP

namespace {
DeepCfrDeciderFactory& DeciderFactoryRef()
{
	static DeepCfrDeciderFactory factory;
	return factory;
}

struct DecisionSamplingConfig { int mode = 0; double temperature = 1.0; };
DecisionSamplingConfig& DecisionSamplingRef()
{
	static DecisionSamplingConfig cfg;
	return cfg;
}
}

void SetDeepCfrDeciderFactory(DeepCfrDeciderFactory factory)
{
	DeciderFactoryRef() = std::move(factory);
}

void SetDeepCfrDecisionSampling(int mode, double temperature)
{
	DecisionSamplingRef().mode = mode;
	DecisionSamplingRef().temperature = temperature > 0.0 ? temperature : 1.0;
}

DeepCfrDeciderFactory GetDeepCfrDeciderFactory()
{
	return DeciderFactoryRef();
}

DeepCfrPlayer::DeepCfrPlayer(class ConfigFile* c, int id, unsigned uniqueId, String name, String avatar,
                             int sC, bool aS, bool sotS, int mB, std::shared_ptr<DeepCfrDecider> d)
	: PokerLocalPlayer(c, id, uniqueId, PLAYER_TYPE_COMPUTER, name, avatar, sC, aS, sotS, mB),
	  decider(std::move(d))
{
}

DeepCfrPlayer::~DeepCfrPlayer()
{
}

void DeepCfrPlayer::SyncVirtualEvents(HandInterface* hand, DeepCfrQuery& q)
{
	const Vector<HandInterface::SeatActionRecord>& log = hand->getSeatActionLog();
	unsigned serial = hand->getHandSerial();
	if (serial != seenHand || cursor > (size_t)log.GetCount()) {
		seenHand = serial;
		cursor = 0;
		emittedRound = 0;
		streetSeen.Clear();
		DeepCfrVirtualEvent e;
		e.kind = DeepCfrVirtualEvent::HandStarted;
		q.events.push_back(e);
	}

	// A new street resets every seat's street total; the policy history resets too.
	auto announceStreets = [&](int upto) {
		while (emittedRound < upto) {
			++emittedRound;
			for (int& s : streetSeen) s = 0;
			DeepCfrVirtualEvent e;
			e.kind = DeepCfrVirtualEvent::BoardDealt;
			q.events.push_back(e);
		}
	};

	for (; cursor < (size_t)log.GetCount(); ++cursor) {
		const HandInterface::SeatActionRecord& r = log[(int)cursor];
		announceStreets(r.round);
		if (r.seat < 0) continue;
		if (streetSeen.GetCount() <= r.seat) streetSeen.SetCount(r.seat + 1, 0);
		int delta = r.streetSet - streetSeen[r.seat];
		streetSeen[r.seat] = r.streetSet;
		int vseat = (r.seat == myID) ? 0 : 1; // every other player is the virtual opponent

		DeepCfrVirtualEvent e;
		e.seat = vseat;
		e.amount = delta;
		switch (r.action) {
		case PLAYER_ACTION_SMALL_BLIND:
		case PLAYER_ACTION_BIG_BLIND:
			e.kind = DeepCfrVirtualEvent::BlindPosted;
			q.events.push_back(e);
			break;
		case PLAYER_ACTION_FOLD:
			// A hero fold is a real event. An opponent fold is not represented:
			// the virtual opponent keeps its aggregate (documented approximation).
			if (vseat == 0) {
				e.kind = DeepCfrVirtualEvent::Action;
				e.act = DeepCfrVirtualEvent::Fold;
				q.events.push_back(e);
			}
			break;
		case PLAYER_ACTION_CHECK:
		case PLAYER_ACTION_CALL:
			e.kind = DeepCfrVirtualEvent::Action;
			e.act = DeepCfrVirtualEvent::CheckCall;
			q.events.push_back(e);
			break;
		case PLAYER_ACTION_BET:
		case PLAYER_ACTION_RAISE:
			e.kind = DeepCfrVirtualEvent::Action;
			e.act = DeepCfrVirtualEvent::RaiseTo;
			q.events.push_back(e);
			break;
		case PLAYER_ACTION_ALLIN:
			e.kind = DeepCfrVirtualEvent::Action;
			e.act = DeepCfrVirtualEvent::AllIn;
			q.events.push_back(e);
			break;
		default:
			break;
		}
	}
	announceStreets((int)hand->getCurrentRound());
}

void DeepCfrPlayer::action()
{
	if (!currentHand) { LocalPlayer::action(); return; }
	HandInterface* hand = currentHand;
	std::shared_ptr<BeroInterface> bero = hand->getCurrentBeRo();
	if (!bero) { LocalPlayer::action(); return; }

	// --- Virtualized policy query ------------------------------------------
	DeepCfrQuery q;
	SyncVirtualEvents(hand, q);

	Vector<int> cards = getMyCards();
	bool holeOk = cards.GetCount() >= 2 && cards[0] >= 0 && cards[1] >= 0;
	q.hole[0] = holeOk ? cards[0] : -1;
	q.hole[1] = holeOk ? cards[1] : -1;

	int round = (int)hand->getCurrentRound();
	q.board_count = round == GAME_STATE_FLOP ? 3 : round == GAME_STATE_TURN ? 4 : round == GAME_STATE_RIVER ? 5 : 0;
	const int* boardCards = hand->getBoard() ? hand->getBoard()->getMyCards() : nullptr;
	for (int i = 0; boardCards && i < q.board_count; ++i) q.board[i] = boardCards[i];

	// Real table state: legal decisions are judged against these numbers.
	const int mine = getMySet();
	const int cash = getMyCash();
	const int highest = bero->getHighestSet();
	const int minRaise = bero->getMinimumRaise();
	int opponents = 0;
	// Hand-total pot. BoardInterface::getPot() is not usable here: LocalBoard
	// only adds the blinds to it (collectSets runs at hand start), while the
	// engine pays out from roundStart - myCash (LocalBoard::distributePot).
	int pot = 0;
	int sumCash = 0;      // audit: chips still behind on the table
	int sumRoundStart = 0; // audit: chips each seat started the hand with
	PlayerList seats = hand->getSeatsList();
	if (seats) {
		for (auto& p : *seats) {
			pot += p->getMyRoundStartCash() - p->getMyCash();
			sumCash += p->getMyCash();
			sumRoundStart += p->getMyRoundStartCash();
			if (p->getMyID() != myID) opponents += p->getMySet();
		}
	}

	// Virtual two-party view handed to the policy.
	const int virtualBet = max(mine, opponents);
	q.stack = cash;
	q.street_committed = mine;
	q.current_bet = virtualBet;
	q.to_call = virtualBet - mine;
	q.min_raise = minRaise;
	q.max_target = mine + cash;
	q.can_raise = q.max_target > virtualBet;
	q.pot = pot;

	std::vector<double> probs;
	if (decider && holeOk) probs = decider->PolicyProbs(q);
	const bool usable = probs.size() == 16;

	// --- Legal masks on the real table (same rules as DeepCfrAgent) ----------
	const int toCall = max(0, highest - mine);
	bool legal[16] = {};
	int target[16] = {};
	legal[0] = toCall > 0;
	legal[1] = true;
	legal[2] = cash > 0;
	const bool raiseOpen = mine + cash > highest;
	for (int b = 0; b < kDeepCfrRaiseBuckets; ++b) {
		// Sizing follows the policy's view: to_call + pot * bucket center.
		long long t = (long long)mine + q.to_call
			+ (long long)std::llround(pot > 0 ? pot * kDeepCfrRaiseCenters[b] : 0.0);
		if (t > q.max_target) t = q.max_target;
		if (!raiseOpen || t <= highest) continue;
		int raiseSize = (int)(t - highest);
		if (raiseSize < minRaise && t != q.max_target) continue;
		legal[3 + b] = true;
		target[3 + b] = (int)t;
	}

	// Argmax with strict >, so ties keep the lowest index (as DeepCfrAgent does).
	int best = -1;
	double bestP = -1.0;
	if (usable) {
		if (DecisionSamplingRef().mode == 1) {
			// CFR average strategies are mixed: sample from the legal-renormalized
			// policy distribution (temperature-scaled) instead of collapsing to
			// argmax, so hands play out with the model's full per-state mixing.
			double mass = 0.0;
			for (int i = 0; i < 16; ++i)
				if (legal[i] && probs[i] > 0.0)
					mass += std::pow(probs[i], 1.0 / DecisionSamplingRef().temperature);
			if (mass > 0.0) {
				double r = Randomf();
				double acc = 0.0;
				for (int i = 0; i < 16; ++i) {
					if (!legal[i] || probs[i] <= 0.0) continue;
					acc += std::pow(probs[i], 1.0 / DecisionSamplingRef().temperature) / mass;
					if (r <= acc) { best = i; bestP = probs[i]; break; }
				}
				if (best < 0) { // numerical edge: take the legal argmax
					for (int i = 0; i < 16; ++i) {
						double p = probs[i];
						if (!legal[i] || p < 0.0) continue;
						if (p > bestP) { bestP = p; best = i; }
					}
				}
			}
		}
		if (best < 0) {
			for (int i = 0; i < 16; ++i) {
				double p = probs[i];
				if (!legal[i] || p < 0.0) continue;
				if (p > bestP) { bestP = p; best = i; }
			}
		}
	}
	const bool fallback = best < 0;
	if (fallback) best = 1; // legal check/call fallback (model unavailable or no legal output)

	// --- Apply through the legacy calls -------------------------------------
	const int highestBefore = highest;
	int addedChips = 0;
	if (best == 0) {
		setMyAction(PLAYER_ACTION_FOLD);
	} else if (best == 1) {
		if (toCall == 0) {
			setMyAction(PLAYER_ACTION_CHECK);
		} else {
			addedChips = min(toCall, cash);
			setMySet(addedChips);
			setMyAction(getMyCash() == 0 ? PLAYER_ACTION_ALLIN : PLAYER_ACTION_CALL);
		}
	} else if (best == 2) {
		addedChips = cash;
		setMySet(addedChips);
		if (getMySet() > highestBefore) {
			int raiseInc = getMySet() - highestBefore;
			bero->setHighestSet(getMySet());
			if (raiseInc >= minRaise) bero->setMinimumRaise(raiseInc);
		}
		setMyAction(PLAYER_ACTION_ALLIN);
	} else {
		int t = target[best];
		addedChips = t - mine;
		setMySet(addedChips);
		int newHighest = getMySet();
		if (newHighest > highestBefore) {
			int raiseInc = newHighest - highestBefore;
			bero->setHighestSet(newHighest);
			if (raiseInc >= minRaise) bero->setMinimumRaise(raiseInc);
		}
		PlayerAction act = getMyCash() == 0 ? PLAYER_ACTION_ALLIN
			: (highestBefore == 0 ? PLAYER_ACTION_BET : PLAYER_ACTION_RAISE);
		setMyAction(act);
	}

	if (hand->isVerbose()) {
		Cout() << Format("[DeepCFR] seat=%d round=%d stack=%d set=%d highest=%d to_call=%d pot=%d min_raise=%d "
		                 "virtual_to_call=%d action=%d%s added=%d best_p=%.4f sum_cash=%d sum_round_start=%d "
		                 "hole=%d,%d board=%d,%d,%d,%d,%d\n",
		                 myID, round, cash, mine, highestBefore, toCall, pot, minRaise, q.to_call,
		                 best, fallback ? " (fallback)" : "", addedChips, bestP, sumCash, sumRoundStart,
		                 q.hole[0], q.hole[1], q.board[0], q.board[1], q.board[2], q.board[3], q.board[4]);
	}

	myTurn = false;
	hand->setPreviousPlayerID(myID);
	int logValue = (myAction == PLAYER_ACTION_BET || myAction == PLAYER_ACTION_RAISE) ? mySet : myLastRelativeSet;
	if (GuiInterface* g = hand->getGuiInterface()) {
		g->logPlayerActionMsg(myName, (int)myAction, logValue);
		g->nextPlayerAnimation();
	}
}

END_UPP_NAMESPACE
