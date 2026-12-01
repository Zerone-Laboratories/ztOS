/* Offline only: all production file opens and shell commands are wrapped. */
#define main networking_daemon_main
#include "../ztoscorenetworkingd.c"
#undef main
#include <assert.h>

static const char *manual_profile;
FILE *__wrap_fopen(const char *path, const char *mode)
{
	(void)mode;
	const char *contents = !strcmp(path, APNS_FILE) ? "22605 internet\n22610 net\n" :
		!strcmp(path, APN_FILE) ? manual_profile : NULL;
	if (!contents) { errno = ENOENT; return NULL; }
	FILE *file = tmpfile(); assert(file);
	fputs(contents, file); rewind(file); return file;
}
int __wrap_system(const char *command) { (void)command; return 0; }
int __wrap_open(const char *path, int flags, ...) { (void)path; (void)flags; errno = ENOENT; return -1; }

int main(void)
{
	now.cs_reg = 3; now.ps_reg = 1; now.eps_reg = 0;
	assert(registration_status() == 1); /* Packet registration is not hidden by CS denial. */
	now.eps_reg = 5; assert(registration_status() == 5);
	now.ps_reg = 0; now.eps_reg = 2; assert(registration_status() == 2);
	now.eps_reg = 0; assert(registration_status() == 3);
	int reg = 0, act = -1;
	parse_reg("2,1,\"0012\",\"00ABCDEF\",7", true, &reg, &act);
	assert(reg == 1 && act == 7);
	parse_reg("1,\"\",\"\",7", false, &reg, &act);
	assert(reg == 1 && act == 7);
	parse_cell("2,1,\"0012\",\"00ABCDEF\",7", true, &cell_eps);
	assert(!strcmp(cell_eps.area, "0012") && !strcmp(cell_eps.id, "00ABCDEF") && cell_eps.seen > 0);
	written_once = true;
	parse_cell("2,1,\"0012\",\"00ABCDEF\",7", true, &cell_eps);
	assert(!written_once); /* Repeated cell observations refresh their published age. */
	parse_cell("0", false, &cell_eps);
	assert(!cell_eps.id[0] && cell_eps.seen == 0);
	strcpy(sim_mccmnc, "226051");
	manual_profile = "apn=custom.one\nnetwork=22601\nuser=fixture-user\npassword=fixture-secret\n";
	apn_load(); assert(!strcmp(apn_cfg.apn, "internet") && !apn_cfg.user[0]);
	assert(!strcmp(effective_apn_source, "automatic") && !strcmp(effective_network, "22605"));
	manual_profile = "apn=custom.one\nnetwork=22605\n";
	apn_load(); assert(!strcmp(apn_cfg.apn, "custom.one") && !strcmp(effective_apn_source, "manual"));
	strcpy(sim_mccmnc, "226101");
	apn_load(); assert(!strcmp(apn_cfg.apn, "net") && !strcmp(effective_apn_source, "automatic"));
	strcpy(now.operator, "fixture-network"); now.bars = 4; now.eps_reg = 1;
	net_reset_for_sim();
	assert(!now.operator[0] && now.bars == -1 && !registration_status());
	assert(!effective_apn[0] && !effective_network[0] && !sim_mccmnc[0]);
	puts("SIM_REGISTRATION_CELL_FRESHNESS_AND_SCOPED_APN_PASSED");
	return 0;
}
