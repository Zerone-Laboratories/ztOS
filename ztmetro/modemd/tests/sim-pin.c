/* Offline only: synthetic PIN, pipe transport, no modem/network or status file. */
#define main networking_daemon_main
#include "../ztoscorenetworkingd.c"
#undef main
#include <assert.h>
int main(void)
{
	int transport[2], logs[2];
	assert(!pipe(transport) && !pipe(logs));
	int saved = dup(STDERR_FILENO); assert(saved >= 0);
	assert(dup2(logs[1], STDERR_FILENO) >= 0); close(logs[1]);
	at_fd = transport[1]; strcpy(now.sim, "pin");
	char input[] = "pin 4826";
	command(input);
	assert(pin_pending && q_len == 1 && !input[0]);
	next_at();
	char wire[64] = {0}; assert(read(transport[0], wire, sizeof(wire)) > 0);
	assert(!strcmp(wire, "AT+CPIN=\"4826\"\r"));
	assert(q_len == 0 && !queue[0][0]);
	char rejected[] = "+CME ERROR: incorrect password";
	on_line(rejected);
	assert(!pin_pending && !strcmp(pin_result, "rejected") && !sent[0]);
	assert(q_len == 1); /* Query the state after failure; never resend a code. */
	q_len = q_head = 0;
	char bypass[] = "at AT+CPIN=\"4826\""; command(bypass);
	assert(!q_len && !bypass[0]);
	char injected[] = "pin 4826;ATD123"; command(injected);
	assert(!q_len && !injected[0]);
	strcpy(now.sim, "ready"); char stale[] = "pin 4826"; command(stale);
	assert(!q_len && !stale[0]);
	char change[] = "pin-change 4826 9371"; command(change);
	assert(pin_pending && q_len == 1 && !change[0]);
	next_at(); memset(wire, 0, sizeof(wire));
	assert(read(transport[0], wire, sizeof(wire)) > 0);
	assert(!strcmp(wire, "AT+CPWD=\"SC\",\"4826\",\"9371\"\r"));
	on_line(rejected); assert(!pin_pending && !sent[0]); q_len = q_head = 0;
	char disable[] = "pin-lock off 4826"; command(disable);
	next_at(); memset(wire, 0, sizeof(wire));
	assert(read(transport[0], wire, sizeof(wire)) > 0);
	assert(!strcmp(wire, "AT+CLCK=\"SC\",0,\"4826\"\r"));
	on_line(rejected); q_len = q_head = 0;
	char invalid[] = "pin-change 4826 9371 extra"; command(invalid);
	assert(!q_len && !invalid[0]);
	char bypass_change[] = "at AT+CPWD=\"SC\",\"4826\",\"9371\""; command(bypass_change);
	assert(!q_len && !bypass_change[0]);
	char bypass_lock[] = "at AT+CLCK=\"SC\",0,\"4826\""; command(bypass_lock);
	assert(!q_len && !bypass_lock[0]);
	char chained[] = "at AT+CFUN?;+CPWD = \"SC\",\"4826\",\"9371\""; command(chained);
	assert(!q_len && !chained[0]);
	assert(ztos_at_contains_pin(" at+cpin = 4826"));
	assert(!ztos_at_contains_pin(ZTOS_SIM_LOCK_QUERY));
	net_set = net_retried = true; strcpy(now.sim, "pin");
	char ready[] = "+CPIN: READY"; on_line(ready);
	assert(!net_set && !net_retried && select_after_profile);
	assert(q_len == 1); /* CIMI precedes network selection. */
	q_len = q_head = 0;
	assert(ztos_sim_pin_valid("4826") && ztos_sim_pin_valid("48261234"));
	assert(!ztos_sim_pin_valid("482") && !ztos_sim_pin_valid("482612345"));
	assert(strcmp(ztos_sim_label("pin"), "No SIM") && strcmp(ztos_sim_label("puk"), "No SIM"));
	assert(!strcmp(ztos_sim_from_cpin("READY"), "ready"));
	assert(!strcmp(ztos_sim_from_cpin("SIM PIN"), "pin"));
	assert(!strcmp(ztos_sim_from_cpin("SIM PUK"), "puk"));
	assert(!strcmp(ztos_sim_from_cpin("SIM not inserted"), "absent"));
	assert(!strcmp(ztos_sim_from_cpin("PH-NET PIN"), "error"));
	assert(!strcmp(ztos_sim_from_cpin("SIM PIN2"), "error"));
	char missing[] = "+CPIN: SIM not inserted"; on_line(missing);
	assert(!strcmp(now.sim, "absent"));
	fflush(stderr); assert(dup2(saved, STDERR_FILENO) >= 0); close(saved);
	char output[2048] = {0}; assert(read(logs[0], output, sizeof(output)-1) >= 0);
	assert(!strstr(output, "4826") && !strstr(output, "9371"));
	close(logs[0]);close(transport[0]);close(transport[1]);
	puts("SIM_PIN_ONE_ATTEMPT_VALIDATION_AND_LOG_REDACTION_PASSED");
	return 0;
}
