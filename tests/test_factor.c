/* approve_factor: the outside check's JSON lines, exit codes, timeouts */
#include <poll.h>
#include <string.h>
#include <time.h>

#include "factor.h"
#include "t.h"

static char said[4][128];
static int nsaid;

static void
say(const char *s, void *ud)
{
	if (nsaid < 4)
		snprintf(said[nsaid++], sizeof said[0], "%s", s);
}

static enum factor_result
run(const char *cmd, int wait_ms, struct factor *f)
{
	char err[200];
	enum factor_result r = FACTOR_RUNNING;
	int waited = 0;

	nsaid = 0;
	if (factor_start(f, cmd, err, sizeof err) < 0)
		return FACTOR_FAIL;
	while (r == FACTOR_RUNNING && waited < wait_ms) {
		struct pollfd p = {factor_fd(f), POLLIN, 0};

		poll(&p, 1, 50);
		waited += 50;
		r = factor_poll(f, say, NULL);
	}
	if (r == FACTOR_RUNNING)
		factor_stop(f);
	return r;
}

static void
t_results(void)
{
	struct factor f;

	CHECK(run("printf '{\"say\":\"Look.\"}\\n'; sleep 0.1; printf '{\"say\":\"Left.\"}\\n"
		  "{\"ok\":true,\"reason\":\"ok\"}\\n'", 3000, &f) == FACTOR_OK);
	CHECK(nsaid == 2);
	CHECK_STR(said[0], "Look.");
	CHECK_STR(said[1], "Left.");
	/* ok:true but a non-zero exit: not passed */
	CHECK(run("echo '{\"ok\":true}'; exit 1", 3000, &f) == FACTOR_FAIL);
	/* exit 0 without a result line: not passed */
	CHECK(run("echo hello; exit 0", 3000, &f) == FACTOR_FAIL);
	CHECK(strstr(f.reason, "no result") != NULL);
	CHECK(run("echo '{\"ok\":false,\"reason\":\"no_turn\",\"say\":\"Nope.\"}'; exit 1", 3000,
		  &f) == FACTOR_FAIL);
	CHECK_STR(f.reason, "no_turn");
	CHECK_STR(f.last_say, "Nope.");
	CHECK(nsaid == 0); /* the last line's say is for the caller, not a prompt */
	CHECK(run("echo '{\"ok\":false,\"unavailable\":true,\"reason\":\"no_camera\"}'; exit 2",
		  3000, &f) == FACTOR_UNAVAILABLE);
	CHECK_STR(f.reason, "no_camera");
	CHECK(run("exit 2", 3000, &f) == FACTOR_UNAVAILABLE);
	/* exit 2 with a plain failure line is still a failure */
	CHECK(run("echo '{\"ok\":false,\"reason\":\"x\"}'; exit 2", 3000, &f) == FACTOR_FAIL);
	CHECK(run("/nonexistent/program", 3000, &f) == FACTOR_FAIL);
	/* the last line without a newline still counts */
	CHECK(run("printf '{\"ok\":true}'", 3000, &f) == FACTOR_OK);
}

static void
t_stop(void)
{
	struct factor f;
	struct timespec a, b;

	/* a check that hangs (and a child of it): stopped, the whole group */
	clock_gettime(CLOCK_MONOTONIC, &a);
	CHECK(run("sleep 30 & sleep 30", 200, &f) == FACTOR_RUNNING);
	clock_gettime(CLOCK_MONOTONIC, &b);
	CHECK(f.pid == 0 && f.fd == -1);
	CHECK(b.tv_sec - a.tv_sec < 5);
}

int
main(void)
{
	RUN(t_results);
	RUN(t_stop);
	DONE();
}
