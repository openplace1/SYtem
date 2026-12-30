#ifndef SYTEM_REVERSI_RULES_H
#define SYTEM_REVERSI_RULES_H
/* The rules of Reversi and the computer's play without any drawing, so that
   tools/tests/test_games.c can check them on the host. A board is 64 cells row by row: 0 empty,
   RV_BLACK or RV_WHITE. A move puts a disc where it closes at least one line of the other
   colour's discs between itself and a disc of its own colour; those discs turn. A side with no
   move passes; the game ends when neither side can move. Black moves first. The computer is
   deterministic: the same position and level always give the same move. */
#include <stdbool.h>
#include <stdint.h>

#define RV_CELLS 64
#define RV_BLACK 1
#define RV_WHITE 2
#define RV_NONE (-1)

enum
{
    RV_EASY,   /* the move that turns the most discs */
    RV_MEDIUM, /* the best position one move ahead: places, corners and moves left */
    RV_HARD,   /* four moves ahead: places, corners and the number of moves left to each side */
    RV_LEVELS
};

static inline int rv_other(int who) { return who == RV_BLACK ? RV_WHITE : RV_BLACK; }

static inline void rv_start(uint8_t *board)
{
    for (int i = 0; i < RV_CELLS; ++i)
        board[i] = 0;
    board[27] = board[36] = RV_WHITE;
    board[28] = board[35] = RV_BLACK;
}

/* The discs a move of who at cell would turn, as bits of cells; 0 when it is no move */
static inline uint64_t rv_flips(const uint8_t *board, int cell, int who)
{
    if (cell < 0 || cell >= RV_CELLS || board[cell])
        return 0;
    static const int steps[8][2] = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}};
    uint64_t all = 0;
    int column = cell % 8, row = cell / 8, other = rv_other(who);
    for (int d = 0; d < 8; ++d)
    {
        uint64_t line = 0;
        int x = column + steps[d][0], y = row + steps[d][1];
        while (x >= 0 && x < 8 && y >= 0 && y < 8 && board[y * 8 + x] == other)
        {
            line |= 1ull << (y * 8 + x);
            x += steps[d][0];
            y += steps[d][1];
        }
        if (line && x >= 0 && x < 8 && y >= 0 && y < 8 && board[y * 8 + x] == who)
            all |= line;
    }
    return all;
}

/* The cells where who may move, as bits */
static inline uint64_t rv_moves(const uint8_t *board, int who)
{
    uint64_t moves = 0;
    for (int cell = 0; cell < RV_CELLS; ++cell)
        if (rv_flips(board, cell, who))
            moves |= 1ull << cell;
    return moves;
}

static inline int rv_bits(uint64_t mask)
{
    int n = 0;
    for (; mask; mask &= mask - 1)
        ++n;
    return n;
}

/* Puts who's disc at cell and turns the discs; false (and nothing changes) when it is no move */
static inline bool rv_play(uint8_t *board, int cell, int who)
{
    uint64_t flips = rv_flips(board, cell, who);
    if (!flips)
        return false;
    board[cell] = (uint8_t)who;
    for (int i = 0; i < RV_CELLS; ++i)
        if (flips & (1ull << i))
            board[i] = (uint8_t)who;
    return true;
}

static inline int rv_count(const uint8_t *board, int who)
{
    int n = 0;
    for (int i = 0; i < RV_CELLS; ++i)
        n += board[i] == who;
    return n;
}

static inline bool rv_over(const uint8_t *board)
{
    return !rv_moves(board, RV_BLACK) && !rv_moves(board, RV_WHITE);
}

/* Who moves after who moved: the other side, or who again when the other cannot move, or
   RV_NONE when the game is over */
static inline int rv_next(const uint8_t *board, int who)
{
    if (rv_moves(board, rv_other(who)))
        return rv_other(who);
    return rv_moves(board, who) ? who : RV_NONE;
}

/* How good each cell is to hold: corners best, the cells beside an empty corner worst */
static const int8_t rv_places[RV_CELLS] = {
    100, -20, 10, 5, 5, 10, -20, 100, -20, -50, -2, -2, -2, -2, -50, -20, 10, -2, 1, 1, 1, 1, -2, 10,
    5,   -2,  1,  0, 0, 1,  -2,  5,   5,   -2,  1,  0,  0,  1,  -2,  5,   10, -2, 1, 1, 1, 1, -2, 10,
    -20, -50, -2, -2, -2, -2, -50, -20, 100, -20, 10, 5, 5, 10, -20, 100};

/* The worth of a position for who */
static inline int rv_worth(const uint8_t *board, int who)
{
    int other = rv_other(who);
    if (rv_over(board))
    {
        int mine = rv_count(board, who), theirs = rv_count(board, other);
        return mine > theirs ? 10000 + mine - theirs : mine < theirs ? -10000 + mine - theirs : 0;
    }
    int worth = 0;
    /* each corner and the three cells beside it */
    static const int corners[4][4] = {{0, 1, 8, 9}, {7, 6, 15, 14}, {56, 57, 48, 49}, {63, 62, 55, 54}};
    for (int i = 0; i < RV_CELLS; ++i)
    {
        int place = rv_places[i];
        /* beside a corner that is taken, a cell is no worse than any other edge cell */
        for (int c = 0; c < 4; ++c)
            if (board[corners[c][0]] && (i == corners[c][1] || i == corners[c][2] || i == corners[c][3]))
                place = 5;
        worth += board[i] == who ? place : board[i] == other ? -place : 0;
    }
    worth += 4 * (rv_bits(rv_moves(board, who)) - rv_bits(rv_moves(board, other)));
    return worth;
}

static inline int rv_search(const uint8_t *board, int who, int me, int depth, int alpha, int beta)
{
    uint64_t moves = rv_moves(board, who);
    if (!depth || rv_over(board))
        return rv_worth(board, me);
    if (!moves) /* a pass */
        return rv_search(board, rv_other(who), me, depth - 1, alpha, beta);
    bool mine = who == me;
    int best = mine ? -100000 : 100000;
    for (int cell = 0; cell < RV_CELLS; ++cell)
    {
        if (!(moves & (1ull << cell)))
            continue;
        uint8_t next[RV_CELLS];
        for (int i = 0; i < RV_CELLS; ++i)
            next[i] = board[i];
        (void)rv_play(next, cell, who);
        int worth = rv_search(next, rv_other(who), me, depth - 1, alpha, beta);
        if (mine ? worth > best : worth < best)
            best = worth;
        if (mine && best > alpha)
            alpha = best;
        if (!mine && best < beta)
            beta = best;
        if (alpha >= beta)
            break;
    }
    return best;
}

/* The computer's move for who at a level, RV_NONE when it has none */
static inline int rv_choose(const uint8_t *board, int who, int level)
{
    uint64_t moves = rv_moves(board, who);
    int best = RV_NONE, best_worth = -1000000;
    for (int cell = 0; cell < RV_CELLS; ++cell)
    {
        if (!(moves & (1ull << cell)))
            continue;
        int worth;
        if (level == RV_EASY)
            worth = rv_bits(rv_flips(board, cell, who));
        else
        {
            uint8_t next[RV_CELLS];
            for (int i = 0; i < RV_CELLS; ++i)
                next[i] = board[i];
            (void)rv_play(next, cell, who);
            worth = level == RV_MEDIUM ? rv_worth(next, who) : rv_search(next, rv_other(who), who, 3, -100000, 100000);
        }
        if (worth > best_worth)
        {
            best_worth = worth;
            best = cell;
        }
    }
    return best;
}

#endif
