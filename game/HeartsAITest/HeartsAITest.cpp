#include <HeartsAI/HeartsAI.h>

using namespace Upp;

void TestAI() {
	CardGameState state;
	state.Deal();

	// AI plays when leading
	Vector<Card> hand;
	hand.Add(Card("hearts", "5"));
	hand.Add(Card("diamonds", "10"));
	hand.Add(Card("spades", "queen"));

	Vector<TrickItem> trick;
	Card chosen = HeartsAI::ChooseCard(0, hand, trick, "", false);
	ASSERT(chosen.suit == "diamonds"); // Cannot lead hearts, and should not lead Q-Spades if possible

	Cout() << "✓ TestAI passed\n";
}

CONSOLE_APP_MAIN {
	TestAI();
	Cout() << "All HeartsAI tests passed!\n";
}
