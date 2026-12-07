#ifndef _GameCommon_Poker_DeepCfrPlayer_h_
#define _GameCommon_Poker_DeepCfrPlayer_h_

#include <Poker/PokerLocalPlayer.h>
#include <Poker/DeepCfrDecider.h>

NAMESPACE_UPP

// Computer seat driven by a DeepCFR arch1 policy, inside the legacy engine.
//
// Table accounting is never changed: the player only reads the live hand and
// acts through the normal legacy calls (setMySet / setMyAction / setHighestSet
// / setMinimumRaise). Legality is checked against the real table (real to-call,
// real minimum raise, real all-in cap). The policy itself sees a two-party view:
// every other player is virtualized into one aggressive opponent whose street
// contribution is the sum of what all opponents have put in on the current
// street, each contribution counted once. With two seats this reduces exactly
// to the heads-up arch1 observation. Multiway play is an approximation for a
// heads-up-trained model (folded opponents stay in the virtual opponent's sum).
//
// Inference runs inline in action() on the GUI/engine thread, like the legacy bots.
class DeepCfrPlayer : public PokerLocalPlayer {
public:
	DeepCfrPlayer(class ConfigFile* c, int id, unsigned uniqueId, String name, String avatar,
	              int sC, bool aS, bool sotS, int mB, std::shared_ptr<DeepCfrDecider> decider);
	virtual ~DeepCfrPlayer();

	virtual void action() override;

private:
	// Appends virtual events for betting records not yet seen in this hand.
	void SyncVirtualEvents(HandInterface* hand, DeepCfrQuery& q);

	std::shared_ptr<DeepCfrDecider> decider;
	unsigned seenHand = 0;        // HandInterface::getHandSerial of the tracked hand
	size_t cursor = 0;            // next betting record to translate
	int emittedRound = 0;         // highest TexasRound index announced as dealt
	Vector<int> streetSeen;       // per real seat: street total already translated
};

END_UPP_NAMESPACE

#endif
