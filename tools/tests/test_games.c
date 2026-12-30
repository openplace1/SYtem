/* Host test of the rules of the SYStore games Solitaire (klondike_rules.h), Sudoku
   (sudoku_rules.h) and Reversi (reversi_rules.h): deals and puzzles are the same for the same number, every card and digit
   is where it should be, the moves the rules allow, and many games played by a simple player
   that never loses a card. */
#include "klondike_rules.h"
#include "sudoku_rules.h"
#include "reversi_rules.h"
#include <stdio.h>
#include <string.h>

static int checks, failures;

static void check(bool ok, const char *what)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

/* Every card once, nowhere else */
static bool kl_complete(const klondike_t *g)
{
    int seen[52] = {0};
    int total = 0;
    for (int p = 0; p < KL_PILES; ++p)
        for (int i = 0; i < g->count[p]; ++i)
        {
            ++seen[KL_CARD(g->cards[p][i]) % 52];
            ++total;
        }
    for (int c = 0; c < 52; ++c)
        if (seen[c] != 1)
            return false;
    return total == 52;
}

/* Foundations hold one suit each, from the ace up */
static bool kl_homes_ordered(const klondike_t *g)
{
    for (int f = 0; f < 4; ++f)
    {
        int p = KL_HOME + f;
        for (int i = 0; i < g->count[p]; ++i)
            if (KL_RANK(g->cards[p][i]) != (unsigned)i || KL_SUIT(g->cards[p][i]) != KL_SUIT(g->cards[p][0]))
                return false;
    }
    return true;
}

/* Face-up runs of the columns go down by one and change colour */
static bool kl_runs_ordered(const klondike_t *g)
{
    for (int p = KL_COLUMN; p < KL_PILES; ++p)
        for (int i = 1; i < g->count[p]; ++i)
        {
            uint8_t a = g->cards[p][i - 1], b = g->cards[p][i];
            if ((a & KL_UP) && (b & KL_UP) && (KL_RED(a) == KL_RED(b) || KL_RANK(a) != KL_RANK(b) + 1u))
                return false;
            if ((a & KL_UP) && !(b & KL_UP))
                return false; /* face down under face up never happens */
        }
    return true;
}

/* A plain player: home when possible, then a move that turns a card over or empties a column
   for a king, else the stock; gives up after many rounds. Returns whether it won. */
static bool kl_play(klondike_t *g, bool three, bool *rules_kept)
{
    int idle = 0;
    for (int turn = 0; turn < 3000 && !kl_won(g); ++turn)
    {
        bool moved = false;
        for (int p = KL_WASTE; p < KL_PILES && !moved; ++p)
            if (g->count[p] && !kl_is_home(p))
                for (int f = 0; f < 4 && !moved; ++f)
                    if (kl_fits(g, p, g->count[p] - 1, KL_HOME + f))
                    {
                        kl_move(g, p, g->count[p] - 1, KL_HOME + f);
                        moved = true;
                    }
        for (int p = KL_COLUMN; p < KL_PILES && !moved; ++p)
        {
            /* the lowest face-up card of the column, moved only when that opens something */
            int index = 0;
            while (index < g->count[p] && !(g->cards[p][index] & KL_UP))
                ++index;
            if (index >= g->count[p] || (index == 0 && KL_RANK(g->cards[p][0]) == 12u))
                continue;
            for (int t = KL_COLUMN; t < KL_PILES && !moved; ++t)
                if (kl_fits(g, p, index, t))
                {
                    kl_move(g, p, index, t);
                    moved = true;
                }
        }
        if (!moved && g->count[KL_WASTE])
        {
            int t = kl_best_target(g, KL_WASTE, g->count[KL_WASTE] - 1);
            if (t >= 0)
            {
                kl_move(g, KL_WASTE, g->count[KL_WASTE] - 1, t);
                moved = true;
            }
        }
        if (moved)
            idle = 0;
        else
        {
            if (!g->count[KL_STOCK] && !g->count[KL_WASTE])
                break;
            kl_draw(g, three);
            if (++idle > 60)
                break;
        }
        if (!kl_complete(g) || !kl_homes_ordered(g) || !kl_runs_ordered(g))
        {
            *rules_kept = false;
            return false;
        }
    }
    return kl_won(g);
}

static void test_klondike(void)
{
    klondike_t a, b;
    kl_deal(&a, 1234);
    kl_deal(&b, 1234);
    check(memcmp(&a, &b, sizeof(a)) == 0, "the same number deals the same cards");
    kl_deal(&b, 1235);
    check(memcmp(&a, &b, sizeof(a)) != 0, "another number deals other cards");
    check(kl_complete(&a), "a deal holds every card once");
    check(a.count[KL_STOCK] == 24 && a.count[KL_WASTE] == 0, "24 cards in the stock");
    bool shape = true;
    for (int c = 0; c < 7; ++c)
    {
        shape &= a.count[KL_COLUMN + c] == c + 1;
        for (int i = 0; i <= c; ++i)
            shape &= ((a.cards[KL_COLUMN + c][i] & KL_UP) != 0) == (i == c);
    }
    check(shape, "columns of 1 .. 7 with only the last face up");

    /* the rules on a table laid out by hand */
    klondike_t g = {0};
    g.cards[KL_COLUMN][0] = (uint8_t)(12 | KL_UP);           /* king of hearts */
    g.cards[KL_COLUMN + 1][0] = (uint8_t)((13 * 2 + 11) | KL_UP); /* queen of clubs */
    g.cards[KL_COLUMN + 1][1] = (uint8_t)((13 + 10) | KL_UP);      /* jack of diamonds */
    g.count[KL_COLUMN] = 1, g.count[KL_COLUMN + 1] = 2;
    g.cards[KL_WASTE][0] = (uint8_t)(0 | KL_UP); /* ace of hearts */
    g.cards[KL_WASTE][1] = (uint8_t)((13 * 3 + 11) | KL_UP); /* queen of spades */
    g.count[KL_WASTE] = 2;
    g.cards[KL_COLUMN + 2][0] = 13 * 3 + 5; /* face down */
    g.count[KL_COLUMN + 2] = 1;
    check(kl_fits(&g, KL_COLUMN + 1, 0, KL_COLUMN), "a black queen with its run goes on a red king");
    check(!kl_fits(&g, KL_COLUMN + 1, 1, KL_COLUMN), "a jack does not go on a king");
    check(kl_fits(&g, KL_WASTE, 1, KL_COLUMN), "the waste's top card goes on a column");
    check(!kl_fits(&g, KL_WASTE, 0, KL_HOME), "only the waste's top card leaves it");
    check(!kl_fits(&g, KL_COLUMN + 1, 0, KL_HOME), "a run does not go home");
    check(!kl_fits(&g, KL_COLUMN + 2, 0, KL_COLUMN + 3), "a face-down card does not move");
    check(kl_fits(&g, KL_COLUMN, 0, KL_COLUMN + 3), "a king goes to an empty column");
    check(!kl_fits(&g, KL_COLUMN + 1, 1, KL_COLUMN + 3), "a jack does not go to an empty column");
    check(!kl_fits(&g, KL_COLUMN, 0, KL_COLUMN), "nothing goes on itself");
    check(!kl_fits(&g, KL_STOCK, 0, KL_COLUMN) && !kl_fits(&g, 99, 0, KL_COLUMN) && !kl_fits(&g, KL_WASTE, 5, KL_COLUMN),
          "the stock and places past the table are refused");
    kl_move(&g, KL_WASTE, 1, KL_COLUMN);
    check(kl_fits(&g, KL_WASTE, 0, KL_HOME + 2), "an ace goes to an empty home");
    kl_move(&g, KL_WASTE, 0, KL_HOME + 2);
    check(kl_top(&g, KL_HOME + 2) == (0 | KL_UP) && g.moves == 2, "moves are counted");
    kl_move(&g, KL_COLUMN + 2, 0, KL_COLUMN + 4);
    check(g.cards[KL_COLUMN + 4][0] & KL_UP, "a column's new top card turns face up");

    /* the stock: three at a time, then back */
    kl_deal(&g, 77);
    kl_draw(&g, true);
    check(g.count[KL_STOCK] == 21 && g.count[KL_WASTE] == 3, "three cards from the stock");
    for (int i = 0; i < 7; ++i)
        kl_draw(&g, true);
    check(g.count[KL_STOCK] == 0 && g.count[KL_WASTE] == 24, "the stock runs out");
    klondike_t before = g;
    kl_draw(&g, true);
    check(g.count[KL_STOCK] == 24 && g.count[KL_WASTE] == 0, "an empty stock takes the waste back");
    kl_draw(&g, true);
    check(KL_CARD(kl_top(&g, KL_WASTE)) == KL_CARD(before.cards[KL_WASTE][2]), "in the same order as before");

    /* the rest goes home by itself once all lies open */
    klondike_t open = {0};
    for (int s = 0; s < 4; ++s)
        for (int r = 12; r >= 0; --r)
            open.cards[KL_COLUMN + s][open.count[KL_COLUMN + s]++] = (uint8_t)((s * 13 + r) | KL_UP);
    check(kl_all_open(&open), "all cards open");
    int steps = 0;
    while (kl_home_once(&open))
        ++steps;
    check(steps == 52 && kl_won(&open) && kl_homes_ordered(&open), "every card goes home one by one");

    int won = 0;
    bool kept = true;
    for (uint32_t n = 1; n <= 400; ++n)
    {
        kl_deal(&g, n);
        won += kl_play(&g, n % 2 == 0, &kept);
        if (!kept)
            break;
    }
    check(kept, "400 games keep every card and the order of homes and runs");
    check(won > 0, "the simple player wins some games");
    printf("Solitaire: the simple player won %d of 400 games\n", won);
}

static bool sd_valid_full(const uint8_t *grid)
{
    for (int cell = 0; cell < SD_CELLS; ++cell)
        if (grid[cell] < 1 || grid[cell] > 9 || sd_conflict(grid, cell))
            return false;
    return true;
}

static void test_sudoku(void)
{
    uint8_t puzzle[SD_CELLS], solution[SD_CELLS], again[SD_CELLS], again_solution[SD_CELLS];
    check(sd_box(0) == 0 && sd_box(80) == 8 && sd_box(30) == 4 && sd_box(8) == 2, "boxes");
    check(sd_peers(0, 8) && sd_peers(0, 72) && sd_peers(0, 20) && !sd_peers(0, 30) && !sd_peers(5, 5), "peers");
    uint8_t clash[SD_CELLS] = {0};
    clash[0] = 5, clash[40] = 5, clash[80] = 5;
    check(!sd_conflict(clash, 0) && !sd_conflict(clash, 40), "the same digit in other rows, columns and boxes");
    clash[10] = 5;
    check(sd_conflict(clash, 0) && sd_conflict(clash, 10) && !sd_conflict(clash, 40), "the same digit in one box");
    check(sd_solutions(clash, 2, 0, 0) == 0, "a clashing grid has no solution");
    check(sd_candidates(clash, 1) == (SD_ALL & ~(1u << 5)), "candidates leave out the digit of a peer");

    for (int level = 0; level < SD_LEVELS; ++level)
    {
        int givens_sum = 0, worst = 0;
        bool ok = true, singles = true, kept = true;
        for (uint32_t n = 1; n <= 40; ++n)
        {
            sd_make(n, level, puzzle, solution);
            int givens = 0;
            for (int cell = 0; cell < SD_CELLS; ++cell)
            {
                givens += puzzle[cell] != 0;
                kept &= !puzzle[cell] || puzzle[cell] == solution[cell];
            }
            givens_sum += givens;
            if (givens > worst)
                worst = givens;
            uint8_t found[SD_CELLS];
            ok &= sd_valid_full(solution) && sd_solutions(puzzle, 2, found, 0) == 1 &&
                  memcmp(found, solution, SD_CELLS) == 0;
            uint8_t work[SD_CELLS];
            if (level == SD_EASY)
                singles &= sd_singles_solve(puzzle, work) && memcmp(work, solution, SD_CELLS) == 0;
            else if (sd_singles_solve(puzzle, work))
                singles &= memcmp(work, solution, SD_CELLS) == 0;
            else
            {
                /* where singles stop, every digit they placed is still the solution's */
                for (int cell = 0; cell < SD_CELLS; ++cell)
                    singles &= !work[cell] || work[cell] == solution[cell];
            }
        }
        char what[128];
        snprintf(what, sizeof(what), "level %d: 40 puzzles with one solution each, a valid full grid", level);
        check(ok, what);
        snprintf(what, sizeof(what), "level %d: the given digits are those of the solution", level);
        check(kept, what);
        snprintf(what, sizeof(what), "level %d: singles place only digits of the solution%s", level,
                 level == SD_EASY ? " and finish easy puzzles" : "");
        check(singles, what);
        printf("Sudoku level %d: %d.%d digits given on average, at most %d (aim %d)\n", level, givens_sum / 40,
               givens_sum * 10 / 40 % 10, worst, sd_givens[level]);
        snprintf(what, sizeof(what), "level %d: close to its number of digits", level);
        check(givens_sum / 40 <= sd_givens[level] + 4, what);
    }
    sd_make(4321, SD_HARD, puzzle, solution);
    sd_make(4321, SD_HARD, again, again_solution);
    check(memcmp(puzzle, again, SD_CELLS) == 0 && memcmp(solution, again_solution, SD_CELLS) == 0,
          "the same number and level make the same puzzle");
    sd_make(4322, SD_HARD, again, again_solution);
    check(memcmp(puzzle, again, SD_CELLS) != 0, "another number makes another puzzle");
    sd_make(4321, 99, again, again_solution);
    sd_make(4321, SD_EASY, puzzle, solution);
    check(memcmp(puzzle, again, SD_CELLS) == 0, "a level past the last is easy");
    /* a grid with two solutions: two digits swapped in a rectangle left open */
    uint8_t two[SD_CELLS];
    memcpy(two, solution, SD_CELLS);
    int a = -1, b = -1, c = -1, d = -1;
    for (int x = 0; x < SD_CELLS && a < 0; ++x)
        for (int y = x + 1; y < 9 * (sd_row(x) + 1) && a < 0; ++y)
            if (sd_box(x) == sd_box(y))
                for (int z = (sd_row(x) / 3 + 1) * 27; z < SD_CELLS && a < 0; z += 9)
                {
                    int u = z + sd_column(x), v = z + sd_column(y);
                    if (u < SD_CELLS && v < SD_CELLS && solution[u] == solution[y] && solution[v] == solution[x])
                        a = x, b = y, c = u, d = v;
                }
    check(a >= 0, "a rectangle of two digits is found");
    if (a >= 0)
    {
        two[a] = two[b] = two[c] = two[d] = 0;
        check(sd_solutions(two, 5, 0, 0) == 2, "an open rectangle of two digits has two solutions");
    }
}

/* Plays a whole game of black at one level against white at another; the discs of black
   minus those of white */
static int rv_game(int black, int white, bool *legal)
{
    uint8_t board[RV_CELLS];
    rv_start(board);
    int who = RV_BLACK, turns = 0;
    while (who != RV_NONE && turns < 200)
    {
        int cell = rv_choose(board, who, who == RV_BLACK ? black : white);
        if (cell == RV_NONE || !rv_play(board, cell, who))
            *legal = false;
        who = rv_next(board, who);
        ++turns;
    }
    if (!rv_over(board) || rv_count(board, RV_BLACK) + rv_count(board, RV_WHITE) > RV_CELLS)
        *legal = false;
    return rv_count(board, RV_BLACK) - rv_count(board, RV_WHITE);
}

static void test_reversi(void)
{
    uint8_t board[RV_CELLS];
    rv_start(board);
    uint64_t moves = rv_moves(board, RV_BLACK);
    check(moves == ((1ull << 19) | (1ull << 26) | (1ull << 37) | (1ull << 44)), "reversi: black's four first moves");
    check(rv_flips(board, 19, RV_BLACK) == (1ull << 27) && !rv_flips(board, 0, RV_BLACK) && !rv_flips(board, 27, RV_BLACK),
          "reversi: a move turns the disc it closes in, and only a closing move counts");
    check(rv_play(board, 19, RV_BLACK) && board[19] == RV_BLACK && board[27] == RV_BLACK && rv_count(board, RV_BLACK) == 4 &&
              rv_count(board, RV_WHITE) == 1 && !rv_play(board, 0, RV_WHITE),
          "reversi: playing turns the discs; no move changes nothing");
    check(rv_next(board, RV_BLACK) == RV_WHITE, "reversi: white moves after black");
    /* a line closed in several directions at once */
    uint8_t star[RV_CELLS] = {0};
    for (int i = 0; i < RV_CELLS; ++i)
        star[i] = 0;
    star[18] = star[20] = star[34] = star[36] = star[19] = star[26] = star[35] = star[28] = 0;
    star[27 - 9] = star[27 - 8] = star[27 - 7] = star[27 - 1] = star[27 + 1] = star[27 + 7] = star[27 + 8] = star[27 + 9] = RV_WHITE;
    star[27 - 18] = star[27 - 16] = star[27 - 14] = star[27 - 2] = star[27 + 2] = star[27 + 14] = star[27 + 16] = star[27 + 18] = RV_BLACK;
    check(rv_bits(rv_flips(star, 27, RV_BLACK)) == 8, "reversi: all eight directions turn");
    /* a side with no move passes; a full board is over */
    uint8_t pass[RV_CELLS];
    for (int i = 0; i < RV_CELLS; ++i)
        pass[i] = RV_BLACK;
    pass[63] = 0;
    check(!rv_moves(pass, RV_WHITE) && !rv_moves(pass, RV_BLACK) && rv_over(pass) && rv_next(pass, RV_BLACK) == RV_NONE,
          "reversi: no move for either side ends the game");
    pass[62] = RV_WHITE;
    check(rv_moves(pass, RV_BLACK) == (1ull << 63) && !rv_moves(pass, RV_WHITE) && rv_next(pass, RV_BLACK) == RV_BLACK &&
              rv_next(pass, RV_WHITE) == RV_BLACK,
          "reversi: a side with no move passes");
    /* the computer: always a legal move, the same one each time, and the levels are stronger */
    rv_start(board);
    bool legal = true, same = true;
    for (int level = 0; level < RV_LEVELS; ++level)
    {
        int cell = rv_choose(board, RV_BLACK, level);
        legal = legal && (moves & (1ull << cell));
        same = same && cell == rv_choose(board, RV_BLACK, level);
    }
    check(legal && same, "reversi: the computer's first move is legal and always the same");
    check(rv_choose(pass, RV_WHITE, RV_HARD) == RV_NONE && rv_choose(pass, RV_BLACK, RV_EASY) == 63, "reversi: no move, no choice");
    uint8_t corner[RV_CELLS] = {0};
    corner[9] = RV_WHITE;
    corner[18] = RV_BLACK;
    corner[2] = RV_WHITE;
    corner[3] = RV_BLACK;
    check(rv_choose(corner, RV_BLACK, RV_MEDIUM) == 0 && rv_choose(corner, RV_BLACK, RV_HARD) == 0,
          "reversi: Medium and Hard take a corner");
    legal = true;
    int hard_black = rv_game(RV_HARD, RV_EASY, &legal), hard_white = rv_game(RV_EASY, RV_HARD, &legal);
    int medium_black = rv_game(RV_MEDIUM, RV_EASY, &legal), medium_white = rv_game(RV_EASY, RV_MEDIUM, &legal);
    int over_medium = rv_game(RV_HARD, RV_MEDIUM, &legal) - rv_game(RV_MEDIUM, RV_HARD, &legal);
    printf("reversi: Hard-Easy %+d and %+d, Medium-Easy %+d and %+d, Hard over Medium %+d\n", hard_black, -hard_white,
           medium_black, -medium_white, over_medium);
    check(legal, "reversi: whole games of the computer against itself are legal and end");
    check(hard_black > 0 && hard_white < 0, "reversi: Hard beats Easy with either colour");
    check(medium_black > 0 && medium_white < 0, "reversi: Medium beats Easy with either colour");
    check(over_medium > 0, "reversi: Hard beats Medium over a game with each colour");
}

int main(void)
{
    test_klondike();
    test_sudoku();
    test_reversi();
    printf("%s: %d checks, %d failed\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
