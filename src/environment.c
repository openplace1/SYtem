#include "environment.h"
#include "heap.h"

struct environment_variable
{
    environment_variable_t *next;
    char name[ENVIRONMENT_NAME_CAPACITY];
    char value[ENVIRONMENT_VALUE_CAPACITY];
};

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
    {
        ++a;
        ++b;
    }
    return *a == *b;
}

static bool name_character(char c, bool first)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' ||
           (!first && c >= '0' && c <= '9');
}

static bool valid_name(const char *name)
{
    if (!name || !name_character(*name, true))
        return false;
    unsigned length = 0;
    while (name[length])
    {
        if (length + 1 >= ENVIRONMENT_NAME_CAPACITY || !name_character(name[length], length == 0))
            return false;
        ++length;
    }
    return true;
}

static bool valid_value(const char *value)
{
    if (!value)
        return false;
    unsigned length = 0;
    while (value[length])
    {
        if (length + 1 >= ENVIRONMENT_VALUE_CAPACITY || value[length] < 32 ||
            value[length] > 126)
            return false;
        ++length;
    }
    return true;
}

static void copy(char *target, const char *source)
{
    do
    {
        *target++ = *source;
    } while (*source++);
}

static environment_variable_t *find(const environment_t *environment, const char *name)
{
    for (environment_variable_t *variable = environment->first; variable; variable = variable->next)
        if (same(variable->name, name))
            return variable;
    return 0;
}

/* New variables go to the end so listings keep the order in which they were set. */
static bool append(environment_t *environment, const char *name, const char *value)
{
    if (environment->count == ENVIRONMENT_LIMIT)
        return false;
    environment_variable_t *variable = kmalloc(sizeof(*variable));
    if (!variable)
        return false;
    copy(variable->name, name);
    copy(variable->value, value);
    environment_variable_t **link = &environment->first;
    while (*link)
        link = &(*link)->next;
    *link = variable;
    ++environment->count;
    return true;
}

bool environment_set(environment_t *environment, const char *name, const char *value)
{
    if (!environment || !valid_name(name) || !valid_value(value))
        return false;
    environment_variable_t *variable = find(environment, name);
    if (variable)
    {
        copy(variable->value, value);
        return true;
    }
    return append(environment, name, value);
}

bool environment_unset(environment_t *environment, const char *name)
{
    if (!environment || !valid_name(name))
        return false;
    for (environment_variable_t **link = &environment->first; *link; link = &(*link)->next)
        if (same((*link)->name, name))
        {
            environment_variable_t *variable = *link;
            *link = variable->next;
            kfree(variable);
            --environment->count;
            return true;
        }
    return false;
}

const char *environment_get(const environment_t *environment, const char *name)
{
    if (!environment || !valid_name(name))
        return 0;
    environment_variable_t *variable = find(environment, name);
    return variable ? variable->value : 0;
}

void environment_list(const environment_t *environment,
                      void (*visit)(const char *name, const char *value))
{
    if (!environment || !visit)
        return;
    for (environment_variable_t *variable = environment->first; variable; variable = variable->next)
        visit(variable->name, variable->value);
}

bool environment_copy(environment_t *target, const environment_t *source)
{
    environment_t copy_of_source = {0};
    for (environment_variable_t *variable = source->first; variable; variable = variable->next)
        if (!append(&copy_of_source, variable->name, variable->value))
        {
            environment_clear(&copy_of_source);
            return false;
        }
    environment_clear(target);
    *target = copy_of_source;
    return true;
}

void environment_clear(environment_t *environment)
{
    environment_variable_t *variable = environment->first;
    while (variable)
    {
        environment_variable_t *next = variable->next;
        kfree(variable);
        variable = next;
    }
    environment->first = 0;
    environment->count = 0;
}
