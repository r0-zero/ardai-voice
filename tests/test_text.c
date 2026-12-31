#include <stdlib.h>

#include "conf.h"
#include "t.h"
#include "text.h"

static void
fold(void)
{
	char o[128];

	text_fold("ARDAI, Işık İstanbul'da!", o, sizeof o);
	CHECK_STR(o, "ardaı ışık istanbul da");
	text_fold("  “Merhaba”…  dünya  ", o, sizeof o);
	CHECK_STR(o, "merhaba dünya");
	text_fold("ÇĞÖŞÜ", o, sizeof o);
	CHECK_STR(o, "çğöşü");
}

static void
wake(void)
{
	struct conf c;
	const char *t;
	int off;

	conf_defaults(&c);
	t = "Ardai, ekranı kilitle.";
	off = text_wake(t, c.wake_words, c.nwake_words);
	CHECK(off > 0 && !strcmp(t + off, "ekranı kilitle."));
	t = "Hey ardai saat kaç?";
	off = text_wake(t, c.wake_words, c.nwake_words);
	CHECK(off > 0 && !strcmp(t + off, "saat kaç?"));
	t = "Ar dai, bak";
	off = text_wake(t, c.wake_words, c.nwake_words);
	CHECK(off > 0 && !strcmp(t + off, "bak"));
	CHECK(text_wake("ARDAI", c.wake_words, c.nwake_words) == 5);
	/* the person's own name and words around it do not wake it */
	CHECK(text_wake("Arda, yemeğe gel.", c.wake_words, c.nwake_words) < 0);
	CHECK(text_wake("Arda'yı gördün mü?", c.wake_words, c.nwake_words) < 0);
	CHECK(text_wake("bugün çok güzel bir gün ardai", c.wake_words, c.nwake_words) < 0);
	CHECK(text_is_stop("Dur!", c.stop_words, c.nstop_words));
	CHECK(text_is_stop(" sessiz ol. ", c.stop_words, c.nstop_words));
	CHECK(!text_is_stop("dur bakalım şunu bir aç", c.stop_words, c.nstop_words));
}

static void
lang(void)
{
	CHECK_STR(text_lang("Bugün hava çok güzel.", "en"), "tr");
	CHECK_STR(text_lang("The build passed and all tests are green.", "tr"), "en");
	CHECK_STR(text_lang("pdwm restart", "tr"), "tr");
	CHECK_STR(text_lang("Tamam, bakıyorum.", "en"), "tr");
}

static void
numbers(void)
{
	char o[256];

	text_tr_number(0, o, sizeof o);
	CHECK_STR(o, "sıfır");
	text_tr_number(1000, o, sizeof o);
	CHECK_STR(o, "bin");
	text_tr_number(2026, o, sizeof o);
	CHECK_STR(o, "iki bin yirmi altı");
	text_tr_number(1100, o, sizeof o);
	CHECK_STR(o, "bin yüz");
	text_tr_number(1000000, o, sizeof o);
	CHECK_STR(o, "bir milyon");
	text_tr_number(345678, o, sizeof o);
	CHECK_STR(o, "üç yüz kırk beş bin altı yüz yetmiş sekiz");
	text_tr_number(-7, o, sizeof o);
	CHECK_STR(o, "eksi yedi");
}

static void
speakable(void)
{
	char o[512];

	text_speakable("**Tamam.** `pdwm` yeniden başladı.", "tr", o, sizeof o);
	CHECK_STR(o, "Tamam. pdwm yeniden başladı.");
	text_speakable("- Disk %87 dolu\n- RAM 3,5 GB", "tr", o, sizeof o);
	CHECK_STR(o, "Disk yüzde seksen yedi dolu, RAM üç virgül beş GB");
	text_speakable("Toplantı 18:30'da, 1.250 kişi.", "tr", o, sizeof o);
	CHECK_STR(o, "Toplantı on sekiz otuzda, bin iki yüz elli kişi.");
	text_speakable("Bak: [rapor](https://x.y/z) ve https://a.b/c", "tr", o, sizeof o);
	CHECK_STR(o, "Bak: rapor ve bağlantı");
	text_speakable("Version 1.2.3 is 87% done.", "en", o, sizeof o);
	CHECK_STR(o, "Version one point two point three is eighty seven percent done.");
	text_speakable("## Özet ✅ 🎉", "tr", o, sizeof o);
	CHECK_STR(o, "Özet");
	text_speakable("0,05 saniye", "tr", o, sizeof o);
	CHECK_STR(o, "sıfır virgül sıfır beş saniye");
}

static void
split(void)
{
	struct text_split s;
	char o[512];

	text_split_init(&s, "tr");
	text_split_feed(&s, "Tamam. Şimdi ");
	CHECK(text_split_next(&s, o, sizeof o) && !strcmp(o, "Tamam."));
	CHECK(!text_split_next(&s, o, sizeof o));
	text_split_feed(&s, "bakıyorum, vb. şeyler de var. Sonra");
	CHECK(text_split_next(&s, o, sizeof o) && !strcmp(o, "Şimdi bakıyorum, vb. şeyler de var."));
	text_split_feed(&s, " kod:\n```c\nint x;\n```\nBitti.");
	CHECK(text_split_next(&s, o, sizeof o) && !strcmp(o, "Sonra kod:"));
	CHECK(text_split_next(&s, o, sizeof o) && !strcmp(o, "Kodu ekranda gösteriyorum."));
	CHECK(!text_split_next(&s, o, sizeof o));
	CHECK(text_split_flush(&s, o, sizeof o) && !strcmp(o, "Bitti."));
	CHECK(!text_split_flush(&s, o, sizeof o));

	/* a long first sentence goes out at a comma */
	text_split_init(&s, "tr");
	text_split_feed(&s, "Disk doluluğuna baktım ve şu an kök bölüm yüzde seksen yedi, /data ise "
			    "yüzde kırk");
	CHECK(text_split_next(&s, o, sizeof o) &&
	      !strcmp(o, "Disk doluluğuna baktım ve şu an kök bölüm yüzde seksen yedi,"));
	/* 3.5 is not a sentence end */
	text_split_init(&s, "en");
	text_split_feed(&s, "It is 3.5 GB");
	CHECK(!text_split_next(&s, o, sizeof o));
	CHECK(text_split_flush(&s, o, sizeof o) && !strcmp(o, "It is 3.5 GB"));
}

int
main(void)
{
	RUN(fold);
	RUN(wake);
	RUN(lang);
	RUN(numbers);
	RUN(speakable);
	RUN(split);
	DONE();
}
