#ifndef SYTEM_ENVIRONMENT_H
#define SYTEM_ENVIRONMENT_H
#include <stdbool.h>

#define ENVIRONMENT_LIMIT 32u
#define ENVIRONMENT_NAME_CAPACITY 24u
#define ENVIRONMENT_VALUE_CAPACITY 128u

typedef struct environment_variable environment_variable_t;

/* Variables of one process; a child starts with a copy of its parent's set. */
typedef struct
{
    environment_variable_t *first;
    unsigned count;
} environment_t;

bool environment_set(environment_t *environment, const char *name, const char *value);
bool environment_unset(environment_t *environment, const char *name);
const char *environment_get(const environment_t *environment, const char *name);
void environment_list(const environment_t *environment,
                      void (*visit)(const char *name, const char *value));
bool environment_copy(environment_t *target, const environment_t *source);
void environment_clear(environment_t *environment);

#endif
