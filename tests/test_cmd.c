/* the command grammar (cmd.c) and the action parser (act.c, without running anything) */
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "act.h"
#include "cmd.h"
#include "t.h"
#include "vapprove.h"

static struct cmds C;

static const char *
m(const char *heard, int dict)
{
	static char act[CMD_ACT];

	if (!cmds_match(&C, heard, dict, act, sizeof act))
		return "(none)";
	return act;
}

static void
numbers(void)
{
	char *t1[] = {"on", "dört"}, *t2[] = {"üç", "dört"}, *t3[] = {"iki", "yüz", "elli", "bir"},
	     *t4[] = {"fourteen"}, *t5[] = {"twenty", "one"}, *t6[] = {"bin", "dokuz", "yüz"},
	     *t7[] = {"14"}, *t8[] = {"two", "hundred", "and", "five"}, *t9[] = {"merhaba"};
	int u;
	long v;

	CHECK(cmd_number(t1, 2, &u, &v) && u == 2 && v == 14);
	CHECK(cmd_number(t2, 2, &u, &v) && u == 1 && v == 3);
	CHECK(cmd_number(t3, 4, &u, &v) && u == 4 && v == 251);
	CHECK(cmd_number(t4, 1, &u, &v) && v == 14);
	CHECK(cmd_number(t5, 2, &u, &v) && u == 2 && v == 21);
	CHECK(cmd_number(t6, 3, &u, &v) && u == 3 && v == 1900);
	CHECK(cmd_number(t7, 1, &u, &v) && v == 14);
	CHECK(cmd_number(t8, 4, &u, &v) && u == 4 && v == 205);
	CHECK(!cmd_number(t9, 1, &u, &v));
}

static void
builtins(void)
{
	CHECK_STR(m("Tag 3.", 0), "pdwm view tag=3");
	CHECK_STR(m("tag üç", 0), "pdwm view tag=3");
	CHECK_STR(m("workspace two", 0), "pdwm view tag=2");
	CHECK_STR(m("Kapat.", 0), "pdwm killclient");
	CHECK_STR(m("tam ekran", 0), "pdwm togglefullscreen");
	CHECK_STR(m("Firefox aç", 0), "app firefox");
	CHECK_STR(m("open telegram", 0), "app telegram");
	CHECK_STR(m("terminal aç", 0), "spawn st");
	CHECK_STR(m("tuş kontrol shift te", 0), "key ctrl+shift+t");
	CHECK_STR(m("press ctrl c", 0), "key ctrl+c");
	CHECK_STR(m("bas süper enter", 0), "key super+Return");
	CHECK_STR(m("tuş F5", 0), "key F5");
	CHECK_STR(m("aşağı kaydır on", 0), "scroll down 10");
	CHECK_STR(m("aşağı kaydır", 0), "scroll down 5");
	CHECK_STR(m("Yaz merhaba dünya", 0), "type merhaba dünya");
	CHECK_STR(m("ardai komut modu", 0), "(none)"); /* the name is taken off before */
	CHECK_STR(m("komut modu", 0), "mode command");
	/* the whole utterance: no command inside a sentence */
	CHECK_STR(m("tag üç lütfen", 0), "(none)");
	CHECK_STR(m("bugün hava nasıl", 0), "(none)");
	/* a key chord ends with one key */
	CHECK_STR(m("tuş kontrol shift", 0), "(none)");
	/* dictation rules only in dictation, and the other way round */
	CHECK_STR(m("yazı bitti", 1), "mode command");
	CHECK_STR(m("yazı bitti", 0), "(none)");
	CHECK_STR(m("kapat", 1), "(none)");
	CHECK_STR(m("yeni satır", 1), "key Return");
}

static void
user_file(void)
{
	char path[] = "/tmp/ardai-voice-cmd-XXXXXX", err[300];
	int fd = mkstemp(path);
	FILE *f = fd >= 0 ? fdopen(fd, "w") : NULL;
	struct cmds c;
	char act[CMD_ACT];

	CHECK(f != NULL);
	if (!f)
		return;
	fputs("# mine\n"
	      "Anybetter'ı aç | open anybetter = spawn anybetter\n"
	      "kapat = -\n"
	      "build al = ardai son build hatasını göster\n"
	      "[dictation]\n"
	      "imza = type Arda\n",
	      f);
	fclose(f);
	CHECK(cmds_load(&c, path, err, sizeof err) == 0);
	CHECK(cmds_match(&c, "Anybetter'ı aç.", 0, act, sizeof act) && !strcmp(act, "spawn anybetter"));
	CHECK(!cmds_match(&c, "kapat", 0, act, sizeof act)); /* turned off */
	CHECK(cmds_match(&c, "pencereyi kapat", 0, act, sizeof act)); /* the other spelling stays */
	CHECK(cmds_match(&c, "imza", 1, act, sizeof act) && !strcmp(act, "type Arda"));
	cmds_free(&c);

	f = fopen(path, "w");
	fputs("tag {x} = pdwm view tag={x}\n", f);
	fclose(f);
	CHECK(cmds_load(&c, path, err, sizeof err) < 0 && strstr(err, ":1:"));
	f = fopen(path, "w");
	fputs("yaz {text} sonra = type {text}\n", f);
	fclose(f);
	CHECK(cmds_load(&c, path, err, sizeof err) < 0);
	unlink(path);
}

static void
actions(void)
{
	struct act a;
	char json[1024];

	CHECK(act_parse("pdwm view tag=3", &a) == 0 && a.kind == ACT_PDWM);
	CHECK(act_pdwm_json(&a, json, sizeof json) == 0);
	CHECK_STR(json, "{\"cmd\":\"view\",\"tag\":3}");
	CHECK(act_parse("pdwm shiftview step=-1", &a) == 0 && act_pdwm_json(&a, json, sizeof json) == 0);
	CHECK_STR(json, "{\"cmd\":\"shiftview\",\"step\":-1}");
	CHECK(act_parse("spawn st -e \"htop\"", &a) == 0 && a.kind == ACT_SPAWN);
	CHECK(act_pdwm_json(&a, json, sizeof json) == 0);
	CHECK_STR(json, "{\"cmd\":\"spawn\",\"command\":\"st -e \\\"htop\\\"\"}");
	CHECK(act_parse("mode dictate", &a) == 0 && a.kind == ACT_MODE && a.mode == VMODE_DICTATE);
	CHECK(act_parse("mode nonsense", &a) < 0);
	CHECK(act_parse("key ctrl+shift+t", &a) == 0 && a.kind == ACT_KEY);
	CHECK(act_parse("scroll down 12", &a) == 0 && a.kind == ACT_SCROLL && a.n == 12 && a.dir == 'd');
	CHECK(act_parse("scroll down 900", &a) == 0 && a.n == 50); /* capped */
	CHECK(act_parse("click double", &a) == 0 && a.kind == ACT_CLICK && a.button == 1 && a.n == 2);
	CHECK(act_parse("ardai son build hatasını göster", &a) == 0 && a.kind == ACT_ASK);
	CHECK_STR(a.arg, "son build hatasını göster");
	CHECK(act_parse("format c:", &a) < 0);
}

static void
apps(void)
{
	char dir[] = "/tmp/ardai-voice-apps-XXXXXX", p[600], exec[512];
	FILE *f;

	CHECK(mkdtemp(dir) != NULL);
	snprintf(p, sizeof p, "%s/applications", dir);
	mkdir(p, 0700);
	snprintf(p, sizeof p, "%s/applications/org.telegram.desktop.desktop", dir);
	f = fopen(p, "w");
	fputs("[Desktop Entry]\nType=Application\nName=Telegram Desktop\n"
	      "Exec=telegram-desktop -- %u\n[Desktop Action quit]\nExec=telegram-desktop -quit\n",
	      f);
	fclose(f);
	snprintf(p, sizeof p, "%s/applications/hidden.desktop", dir);
	f = fopen(p, "w");
	fputs("[Desktop Entry]\nType=Application\nName=Hidden\nExec=hidden\nNoDisplay=true\n", f);
	fclose(f);
	setenv("XDG_DATA_HOME", dir, 1);
	setenv("XDG_DATA_DIRS", "/nonexistent", 1);
	CHECK(act_find_app("telegram", exec, sizeof exec) == 0);
	CHECK_STR(exec, "telegram-desktop --");
	CHECK(act_find_app("Telegram", exec, sizeof exec) == 0);
	CHECK(act_find_app("hidden", exec, sizeof exec) < 0);
	CHECK(act_find_app("reboot", exec, sizeof exec) < 0);
}

/* a stand-in for pdwm's socket: answers each line with the next canned reply */
static int srv = -1;
static char got[2][512];
static const char *replies[2] = {"{\"ok\":true}\n", "{\"ok\":false,\"error\":\"no focused window\"}\n"};

static void *
fake_pdwm(void *arg)
{
	for (int i = 0; i < 2; i++) {
		int c = accept(srv, NULL, NULL);
		ssize_t r;

		if (c < 0)
			break;
		r = read(c, got[i], sizeof got[i] - 1);
		got[i][r > 0 ? r : 0] = 0;
		if (write(c, replies[i], strlen(replies[i])) < 0) {
			/* the test sees it */
		}
		close(c);
	}
	return NULL;
}

static void
pdwm(void)
{
	struct sockaddr_un sa = {.sun_family = AF_UNIX};
	char path[] = "/tmp/ardai-voice-pdwm-XXXXXX", err[300];
	struct act a;
	pthread_t th;
	int fd = mkstemp(path);

	close(fd);
	unlink(path);
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
	srv = socket(AF_UNIX, SOCK_STREAM, 0);
	CHECK(bind(srv, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(srv, 2) == 0);
	setenv("PDWM_SOCKET", path, 1);
	pthread_create(&th, NULL, fake_pdwm, NULL);
	act_parse("pdwm view tag=3", &a);
	CHECK(act_run(&a, err, sizeof err) == 0);
	CHECK_STR(got[0], "{\"cmd\":\"view\",\"tag\":3}\n");
	act_parse("pdwm togglefullscreen", &a);
	CHECK(act_run(&a, err, sizeof err) < 0);
	CHECK_STR(err, "pdwm: no focused window");
	pthread_join(th, NULL);
	close(srv);
	unlink(path);
	setenv("PDWM_SOCKET", "/nonexistent/pdwm.sock", 1);
	act_parse("pdwm view tag=1", &a);
	CHECK(act_run(&a, err, sizeof err) < 0);
}

static void
approvals(void)
{
	long v = -1;
	char code[16];

	CHECK(va_parse("Onayla 42.", &v, code, sizeof code) == VA_APPROVE && v == 42);
	CHECK(va_parse("evet onayla kırk iki", &v, code, sizeof code) == VA_APPROVE && v == 42);
	CHECK(va_parse("approve seventeen", &v, code, sizeof code) == VA_APPROVE && v == 17);
	CHECK(va_parse("onayla", &v, code, sizeof code) == VA_NONE);
	CHECK(va_parse("onayla 42 ve sil", &v, code, sizeof code) == VA_NONE); /* the whole utterance */
	CHECK(va_parse("Reddet.", &v, code, sizeof code) == VA_DENY);
	CHECK(va_parse("hayır", &v, code, sizeof code) == VA_DENY);
	CHECK(va_parse("kod 1 2 3 4 5 6", &v, code, sizeof code) == VA_CODE && !strcmp(code, "123456"));
	CHECK(va_parse("Kod bir iki üç dört beş altı.", &v, code, sizeof code) == VA_CODE &&
	      !strcmp(code, "123456"));
	CHECK(va_parse("code 123 456", &v, code, sizeof code) == VA_CODE && !strcmp(code, "123456"));
	CHECK(va_parse("kod 12345", &v, code, sizeof code) == VA_NONE && !code[0]); /* five */
	CHECK(va_parse("kod 1234567", &v, code, sizeof code) == VA_NONE && !code[0]);
	CHECK(va_parse("kod on iki", &v, code, sizeof code) == VA_NONE && !code[0]);
	CHECK(va_parse("tag üç", &v, code, sizeof code) == VA_NONE);
}

int
main(void)
{
	char err[300];

	setenv("XDG_CONFIG_HOME", "/nonexistent", 1);
	if (cmds_load(&C, NULL, err, sizeof err) < 0) {
		fprintf(stderr, "built-ins: %s\n", err);
		return 1;
	}
	RUN(numbers);
	RUN(builtins);
	RUN(user_file);
	RUN(actions);
	RUN(apps);
	RUN(pdwm);
	RUN(approvals);
	cmds_free(&C);
	DONE();
}
