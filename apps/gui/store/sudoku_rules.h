#ifndef SYTEM_SUDOKU_RULES_H
#define SYTEM_SUDOKU_RULES_H
/* The rules and the puzzle maker of Sudoku without any drawing, so that tools/tests/test_games.c can
   check them on the host. A grid is 81 cells row by row, 0 for an empty one. Puzzles are
   numbered: the same number and level always make the same puzzle, and every puzzle has
   exactly one solution. Easy ones can be finished by singles alone (a cell with one possible
   digit, or a digit with one possible cell in a row, column or box). */
#include <stdbool.h>
#include <stdint.h>

#define SD_CELLS 81
#define SD_PUZZLES 999999u
#define SD_ALL 0x3FEu /* digits 1 .. 9 as bits 1 .. 9 */

enum
{
    SD_EASY,
    SD_MEDIUM,
    SD_HARD,
    SD_EXPERT,
    SD_LEVELS
};

/* how many digits a puzzle of each level keeps at most */
static const uint8_t sd_givens[SD_LEVELS] = {38, 32, 27, 24};

static inline int sd_row(int cell) { return cell / 9; }
static inline int sd_column(int cell) { return cell % 9; }
static inline int sd_box(int cell) { return cell / 27 * 3 + cell % 9 / 3; }

/* Whether two different cells share a row, a column or a box */
static inline bool sd_peers(int a, int b)
{
    return a != b && (sd_row(a) == sd_row(b) || sd_column(a) == sd_column(b) || sd_box(a) == sd_box(b));
}

/* The digits cell could hold given its row, column and box (as bits 1 .. 9) */
static inline uint16_t sd_candidates(const uint8_t *grid, int cell)
{
    uint16_t used = 0;
    for (int other = 0; other < SD_CELLS; ++other)
        if (grid[other] && sd_peers(cell, other))
            used |= (uint16_t)(1u << grid[other]);
    return (uint16_t)(SD_ALL & ~used);
}

/* Whether the digit of cell repeats among its peers */
static inline bool sd_conflict(const uint8_t *grid, int cell)
{
    if (!grid[cell])
        return false;
    for (int other = 0; other < SD_CELLS; ++other)
        if (grid[other] == grid[cell] && sd_peers(cell, other))
            return true;
    return false;
}

static inline int sd_bits(uint16_t mask)
{
    int n = 0;
    for (; mask; mask &= (uint16_t)(mask - 1))
        ++n;
    return n;
}

typedef struct
{
    uint16_t rows[9], columns[9], boxes[9]; /* the digits used in each */
    uint32_t state;                         /* random choices; 0: in order */
    unsigned found, limit;
    uint32_t steps, step_limit;
} sd_search_t;

static inline uint32_t sd_random(uint32_t *state)
{
    *state ^= *state << 13;
    *state ^= *state >> 17;
    *state ^= *state << 5;
    return *state;
}

/* Backtracking on the most constrained empty cell; stops at search->limit solutions. With
   solution given, the first one found stays there. */
static inline void sd_search(sd_search_t *search, uint8_t *grid, uint8_t *solution)
{
    if (search->found >= search->limit || ++search->steps > search->step_limit)
        return;
    int best = -1, best_count = 10;
    uint16_t best_mask = 0;
    for (int cell = 0; cell < SD_CELLS; ++cell)
    {
        if (grid[cell])
            continue;
        uint16_t mask = (uint16_t)(SD_ALL & ~(search->rows[sd_row(cell)] | search->columns[sd_column(cell)] |
                                              search->boxes[sd_box(cell)]));
        int count = sd_bits(mask);
        if (count < best_count)
        {
            best = cell, best_count = count, best_mask = mask;
            if (count <= 1)
                break;
        }
    }
    if (best < 0)
    {
        if (solution && !search->found)
            for (int cell = 0; cell < SD_CELLS; ++cell)
                solution[cell] = grid[cell];
        ++search->found;
        return;
    }
    if (!best_mask)
        return;
    uint8_t digits[9];
    int n = 0;
    for (int d = 1; d <= 9; ++d)
        if (best_mask & (1u << d))
            digits[n++] = (uint8_t)d;
    if (search->state)
        for (int i = n - 1; i > 0; --i)
        {
            int j = (int)(sd_random(&search->state) % (uint32_t)(i + 1));
            uint8_t t = digits[i];
            digits[i] = digits[j];
            digits[j] = t;
        }
    int r = sd_row(best), c = sd_column(best), b = sd_box(best);
    for (int i = 0; i < n && search->found < search->limit; ++i)
    {
        uint16_t bit = (uint16_t)(1u << digits[i]);
        grid[best] = digits[i];
        search->rows[r] |= bit, search->columns[c] |= bit, search->boxes[b] |= bit;
        sd_search(search, grid, solution);
        search->rows[r] &= (uint16_t)~bit, search->columns[c] &= (uint16_t)~bit, search->boxes[b] &= (uint16_t)~bit;
    }
    grid[best] = 0;
}

/* How many solutions grid has, counting up to limit (0 also when its digits already clash);
   the first one goes to solution if given. random 0 tries digits in order. */
static inline unsigned sd_solutions(const uint8_t *grid, unsigned limit, uint8_t *solution, uint32_t random)
{
    sd_search_t search = {.state = random, .limit = limit, .step_limit = 2000000u};
    uint8_t work[SD_CELLS];
    for (int cell = 0; cell < SD_CELLS; ++cell)
    {
        work[cell] = grid[cell];
        if (grid[cell] > 9)
            return 0;
        if (!grid[cell])
            continue;
        uint16_t bit = (uint16_t)(1u << grid[cell]);
        if ((search.rows[sd_row(cell)] | search.columns[sd_column(cell)] | search.boxes[sd_box(cell)]) & bit)
            return 0;
        search.rows[sd_row(cell)] |= bit, search.columns[sd_column(cell)] |= bit, search.boxes[sd_box(cell)] |= bit;
    }
    sd_search(&search, work, solution);
    return search.found;
}

/* Whether singles alone finish grid; the finished grid is left in work */
static inline bool sd_singles_solve(const uint8_t *grid, uint8_t *work)
{
    for (int cell = 0; cell < SD_CELLS; ++cell)
        work[cell] = grid[cell];
    for (bool progress = true; progress;)
    {
        progress = false;
        uint16_t masks[SD_CELLS];
        int empty = 0;
        for (int cell = 0; cell < SD_CELLS; ++cell)
        {
            masks[cell] = work[cell] ? 0 : sd_candidates(work, cell);
            if (!work[cell])
            {
                ++empty;
                if (!masks[cell])
                    return false;
            }
        }
        if (!empty)
            return true;
        /* a cell with one digit */
        for (int cell = 0; cell < SD_CELLS; ++cell)
            if (!work[cell] && sd_bits(masks[cell]) == 1)
            {
                for (int d = 1; d <= 9; ++d)
                    if (masks[cell] == (1u << d))
                        work[cell] = (uint8_t)d;
                progress = true;
            }
        if (progress)
            continue;
        /* a digit with one cell in a unit: units 0-8 rows, 9-17 columns, 18-26 boxes */
        for (int unit = 0; unit < 27 && !progress; ++unit)
            for (int d = 1; d <= 9 && !progress; ++d)
            {
                int where = -1, count = 0;
                for (int cell = 0; cell < SD_CELLS; ++cell)
                {
                    bool inside = unit < 9 ? sd_row(cell) == unit : unit < 18 ? sd_column(cell) == unit - 9
                                                                              : sd_box(cell) == unit - 18;
                    if (inside && !work[cell] && (masks[cell] & (1u << d)))
                        where = cell, ++count;
                }
                if (count == 1)
                {
                    work[where] = (uint8_t)d;
                    progress = true;
                }
            }
    }
    return false;
}

/* Makes puzzle number (1 .. SD_PUZZLES) of level: a full grid filled at random, then digits
   taken away in a random order while the puzzle keeps one solution (and, when easy, stays
   solvable by singles), until at most sd_givens[level] are left or none more can go. */
static inline void sd_make(uint32_t number, int level, uint8_t *puzzle, uint8_t *solution)
{
    if (level < 0 || level >= SD_LEVELS)
        level = SD_EASY;
    uint32_t state = (number * 2246822519u) ^ ((uint32_t)level * 3266489917u) ^ 0x51D0C0DEu;
    if (!state)
        state = 1;
    uint8_t empty[SD_CELLS] = {0};
    (void)sd_solutions(empty, 1, solution, state);
    for (int cell = 0; cell < SD_CELLS; ++cell)
        puzzle[cell] = solution[cell];
    uint8_t order[SD_CELLS];
    for (int i = 0; i < SD_CELLS; ++i)
        order[i] = (uint8_t)i;
    for (int i = SD_CELLS - 1; i > 0; --i)
    {
        int j = (int)(sd_random(&state) % (uint32_t)(i + 1));
        uint8_t t = order[i];
        order[i] = order[j];
        order[j] = t;
    }
    int left = SD_CELLS;
    for (int i = 0; i < SD_CELLS && left > sd_givens[level]; ++i)
    {
        int cell = order[i];
        uint8_t keep = puzzle[cell];
        puzzle[cell] = 0;
        uint8_t work[SD_CELLS];
        bool fine = sd_solutions(puzzle, 2, 0, 0) == 1 && (level != SD_EASY || sd_singles_solve(puzzle, work));
        if (fine)
            --left;
        else
            puzzle[cell] = keep;
    }
}

#endif
