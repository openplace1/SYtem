#ifndef SYTEM_RUNTIME_H
#define SYTEM_RUNTIME_H
#include "app.h"

extern const app_api_t *app_api;
void app_bind(const app_api_t *api);

#endif
