#ifndef SYTEM_KLONDIKE_RULES_H
#define SYTEM_KLONDIKE_RULES_H
/* The rules of Solitaire (Klondike) without any drawing, so that tools/tests/test_games.c can play
   them on the host: the deal of a numbered game, which moves are allowed, dealing from the
   stock and sending cards home. KLONDIKE.BIN adds the board, the mouse and undo. */
#include <stdbool.h>
#include <stdint.h>

/* A card: suit * 13 + rank (0 the ace .. 12 the king); KL_UP marks one lying face up.
   Suits 0 and 1 (hearts, diamonds) are red, 2 and 3 (clubs, spades) black. */
#define KL_UP 0x80u
#define KL_CARD(c) ((c) & 0x3Fu)
#define KL_SUIT(c) (KL_CARD(c) / 13u)
#define KL_RANK(c) (KL_CARD(c) % 13u)
#define KL_RED(c) (KL_SUIT(c) < 2u)
#define KL_NONE 0xFFu
#define KL_GAMES 999999u /* deals are numbered 1 .. KL_GAMES */

enum
{
    KL_STOCK,
    KL_WASTE,
    KL_HOME,        /* four foundations: KL_HOME .. KL_HOME + 3 */
    KL_COLUMN = 6,  /* seven columns: KL_COLUMN .. KL_COLUMN + 6 */
    KL_PILES = 13
};

typedef struct
{
    uint8_t count[KL_PILES];
    uint8_t cards[KL_PILES][52];
    uint16_t moves;
} klondike_t;

static inline bool kl_is_home(int pile)
{
    return pile >= KL_HOME && pile < KL_COLUMN;
}

static inline bool kl_is_column(int pile)
{
    return pile >= KL_COLUMN && pile < KL_PILES;
}

static inline uint8_t kl_top(const klondike_t *g, int pile)
{
    return g->count[pile] ? g->cards[pile][g->count[pile] - 1] : KL_NONE;
}

/* Deals game number (1 .. KL_GAMES): the same number always deals the same cards. The
   columns get 1 .. 7 cards with the last face up, the stock the other 24 face down. */
static inline void kl_deal(klondike_t *g, uint32_t number)
{
    uint32_t seed = number * 2654435761u ^ 0x5EEDCAFEu;
    if (!seed)
        seed = 1;
    uint8_t deck[52];
    for (int i = 0; i < 52; ++i)
        deck[i] = (uint8_t)i;
    for (int i = 51; i > 0; --i)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        int j = (int)(seed % (uint32_t)(i + 1));
        uint8_t t = deck[i];
        deck[i] = deck[j];
        deck[j] = t;
    }
    *g = (klondike_t){0};
    int at = 0;
    for (int c = 0; c < 7; ++c)
        for (int k = 0; k <= c; ++k)
            g->cards[KL_COLUMN + c][g->count[KL_COLUMN + c]++] = (uint8_t)(deck[at++] | (k == c ? KL_UP : 0u));
    while (at < 52)
        g->cards[KL_STOCK][g->count[KL_STOCK]++] = deck[at++];
}

/* Whether the cards from index of pile may be laid on target: one card home on the next of
   its suit (an ace on an empty place), or a face-up run on a column, red on black and one
   lower (a king on an empty column). Only the waste's and a home's top card may leave. */
static inline bool kl_fits(const klondike_t *g, int pile, int index, int target)
{
    if (pile < 0 || pile >= KL_PILES || target < 0 || target >= KL_PILES || target == pile ||
        index < 0 || index >= g->count[pile] || pile == KL_STOCK)
        return false;
    uint8_t card = g->cards[pile][index];
    if (!(card & KL_UP))
        return false;
    int moving = g->count[pile] - index;
    if (!kl_is_column(pile) && moving != 1)
        return false;
    uint8_t top = kl_top(g, target);
    if (kl_is_home(target))
    {
        if (moving != 1)
            return false;
        if (top == KL_NONE)
            return KL_RANK(card) == 0u;
        return KL_SUIT(top) == KL_SUIT(card) && KL_RANK(card) == KL_RANK(top) + 1u;
    }
    if (kl_is_column(target))
    {
        if (top == KL_NONE)
            return KL_RANK(card) == 12u;
        return (top & KL_UP) && KL_RED(top) != KL_RED(card) && KL_RANK(card) + 1u == KL_RANK(top);
    }
    return false;
}

/* Moves the cards from index of pile onto target (kl_fits said yes) and turns the columns'
   new top cards face up */
static inline void kl_move(klondike_t *g, int pile, int index, int target)
{
    int moving = g->count[pile] - index;
    for (int i = 0; i < moving; ++i)
        g->cards[target][g->count[target]++] = g->cards[pile][index + i];
    g->count[pile] = (uint8_t)index;
    ++g->moves;
    for (int p = KL_COLUMN; p < KL_PILES; ++p)
        if (g->count[p])
            g->cards[p][g->count[p] - 1] |= KL_UP;
}

/* One or three cards from the stock to the waste; an empty stock takes the waste back */
static inline void kl_draw(klondike_t *g, bool three)
{
    if (!g->count[KL_STOCK])
    {
        for (int i = g->count[KL_WASTE] - 1; i >= 0; --i)
            g->cards[KL_STOCK][g->count[KL_STOCK]++] = (uint8_t)KL_CARD(g->cards[KL_WASTE][i]);
        g->count[KL_WASTE] = 0;
    }
    else
    {
        int n = three ? 3 : 1;
        for (int i = 0; i < n && g->count[KL_STOCK]; ++i)
            g->cards[KL_WASTE][g->count[KL_WASTE]++] = (uint8_t)(g->cards[KL_STOCK][--g->count[KL_STOCK]] | KL_UP);
    }
    ++g->moves;
}

/* Where the cards from index of pile go best: home first, then a column with cards, then an
   empty one; -1 if nowhere */
static inline int kl_best_target(const klondike_t *g, int pile, int index)
{
    for (int f = 0; f < 4; ++f)
        if (kl_fits(g, pile, index, KL_HOME + f))
            return KL_HOME + f;
    for (int empty = 0; empty < 2; ++empty)
        for (int p = KL_COLUMN; p < KL_PILES; ++p)
            if ((g->count[p] == 0) == (empty != 0) && kl_fits(g, pile, index, p))
                return p;
    return -1;
}

static inline bool kl_won(const klondike_t *g)
{
    return g->count[KL_HOME] + g->count[KL_HOME + 1] + g->count[KL_HOME + 2] + g->count[KL_HOME + 3] == 52;
}

/* Whether every card lies face up outside the stock and the waste: then the rest can go home */
static inline bool kl_all_open(const klondike_t *g)
{
    if (g->count[KL_STOCK] || g->count[KL_WASTE])
        return false;
    for (int p = KL_COLUMN; p < KL_PILES; ++p)
        for (int i = 0; i < g->count[p]; ++i)
            if (!(g->cards[p][i] & KL_UP))
                return false;
    return true;
}

/* Sends the lowest card that can go home there; false if none can */
static inline bool kl_home_once(klondike_t *g)
{
    int best_pile = -1, best_place = -1;
    unsigned best_rank = 99;
    for (int p = KL_WASTE; p < KL_PILES; ++p)
    {
        if (kl_is_home(p) || !g->count[p])
            continue;
        for (int f = 0; f < 4; ++f)
            if (kl_fits(g, p, g->count[p] - 1, KL_HOME + f) && KL_RANK(kl_top(g, p)) < best_rank)
                best_pile = p, best_place = KL_HOME + f, best_rank = KL_RANK(kl_top(g, p));
    }
    if (best_pile < 0)
        return false;
    kl_move(g, best_pile, g->count[best_pile] - 1, best_place);
    return true;
}

#endif
