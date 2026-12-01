/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ZTOS_SIM_STATE_H
#define ZTOS_SIM_STATE_H
#include <string.h>
#include <strings.h>
static inline const char *ztos_sim_from_cpin(const char *state)
{
	if (!strcasecmp(state, "READY")) return "ready";
	if (!strcasecmp(state, "SIM PIN")) return "pin";
	if (!strcasecmp(state, "SIM PUK")) return "puk";
	if (!strcasecmp(state, "SIM not inserted")) return "absent";
	/* PIN2 and network-personalization locks need different credentials. */
	return "error";
}
static inline const char *ztos_sim_label(const char *state)
{
	if (!strcmp(state, "ready")) return "SIM ready";
	if (!strcmp(state, "pin")) return "SIM PIN required";
	if (!strcmp(state, "puk")) return "SIM PUK required";
	if (!strcmp(state, "error")) return "SIM error";
	if (!state[0] || !strcmp(state, "checking")) return "Checking SIM";
	return "No SIM";
}
static inline int ztos_sim_pin_valid(const char *pin)
{
	size_t n = strlen(pin);
	return n >= 4 && n <= 8 && strspn(pin, "0123456789") == n;
}
static inline int ztos_at_contains_pin(const char *command)
{
	return !strncasecmp(command, "AT+CPIN=", 8);
}
static inline const char *ztos_at_log_label(const char *command)
{
	return ztos_at_contains_pin(command) ? "AT+CPIN=<redacted>" : command;
}
#endif
