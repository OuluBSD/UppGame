#ifndef _game_HeartsAI_HeartsAI_h_
#define _game_HeartsAI_HeartsAI_h_

#include <CardGame/CardGame.h>

NAMESPACE_UPP

class HeartsAI {
public:
	static Vector<Card> ChoosePassCards(const Vector<Card>& hand);
	static Card ChooseCard(int player_index, const Vector<Card>& hand, const Vector<TrickItem>& trick, const String& leading_suit, bool hearts_broken);
};

END_UPP_NAMESPACE

#endif
