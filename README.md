# ardai-voice

ardai'nin sesi. "ardai" dediğinde dinler, Türkçe ya da İngilizce soruyu bilgisayarda yazıya
çevirir, ardaid'e sorar ve cevabı sesli okur. Ses bilgisayardan hiç çıkmaz: uyandırma
kelimesi, konuşma tanıma ve konuşma sentezi yerel modellerle çalışır, bulut servisi yok.

```
mikrofon → Silero VAD → uyandırma kelimesi → cümle sonu → Whisper → ardaid (ya da hızlı yol)
        → cümlelere bölme → Supertonic 3 / Piper → hoparlör
```

- **Uyandırma kelimesi:** openWakeWord'ün iki sabit modeli üstünde "ardai" için eğitilen küçük
  bir sınıflandırıcı (`tools/wakeword/train.py`, C'de `src/oww.c`). Model tetiklenince Whisper
  adı GPU'da hemen bir kez daha dinler; ardai ancak o da duyarsa bip çalar ya da konuşmasını
  keser (`wake_confirm=auto`). Yanlış uyanma fark edilmez, "Arda" demek ardai'yi uyandırmaz.
  Model yoksa Whisper her konuşmanın ilk 3 saniyesinde adı arar (`wake=asr`).
- **Konuşma tanıma:** whisper.cpp (CUDA) ile Whisper large-v3-turbo; whisper.cpp yoksa
  sherpa-onnx ile aynı model CPU'da.
- **Konuşma sentezi:** Supertonic 3 (Türkçe ve İngilizce tek modelde, 10 ses) ya da Piper.
  Cevap cümle cümle okunur: ilk cümle bitmeden ses başlar.
- **Hızlı yol:** sohbet sorularını yerel model (ardai-llm, araçsız) cevaplar; bilgisayara bakmak
  gereken her şey ardaid'e gider. Yerel model yüklü değilse soru doğrudan ardaid'e gider.
- **Sözü kesme:** ardai konuşurken "ardai" ya da "dur", "sus", "yeter" dersen susar.

## Güvenlik ve gizlilik

- Sesle hiçbir şey onaylanmaz. ardaid onay isterse ardai "Onayını bekliyorum: ... Ekrandan
  onaylayabilirsin." der; onay her zamanki gibi ekrandan verilir.
- Hızlı yoldaki model hiçbir araç kullanamaz, yalnızca konuşur.
- Ses kaydı tutulmaz; yalnızca uyandırma kelimesi klipleri (en çok 4 saniye) eğitim için
  `/data/ardai/voice/wake-heard` ve `false-wakes` altına kaydedilir. İstemezsen
  `keep_wake_clips=0`.
- Kontrol soketi (`$XDG_RUNTIME_DIR/ardai-voice.sock`) yalnızca senin kullanıcına açıktır.

## Kurulum (Arch)

Paketler:

```sh
sudo pacman -S --needed base-devel cmake git curl cjson libpulse espeak-ng python python-pip cuda
```

**sherpa-onnx (C API)**: resmi wheel'in içindeki kütüphane yeterli, Python kurulmaz:

```sh
mkdir -p /data/opt /tmp/sherpa-whl
python -m pip download sherpa-onnx-core==2.0.4 --no-deps -d /tmp/sherpa-whl
bsdtar -xf /tmp/sherpa-whl/sherpa_onnx_core-2.0.4-*.whl -C /data/opt sherpa_onnx/
```

**ONNX Runtime başlıkları** (kütüphane sherpa-onnx'inki, yalnızca başlıklar gerekir):

```sh
curl -L https://github.com/microsoft/onnxruntime/releases/download/v1.28.2/onnxruntime-linux-x64-1.28.2.tgz \
	| tar -xz -C /data/opt
```

**whisper.cpp (CUDA, RTX 5090 için mimari 120)**:

```sh
cd ~/.local/src && git clone https://github.com/ggml-org/whisper.cpp && cd whisper.cpp
cmake -B build -DGGML_CUDA=1 -DCMAKE_CUDA_ARCHITECTURES=120 -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_INSTALL_PREFIX=/data/opt/whisper.cpp
cmake --build build -j && cmake --install build
```

**ardai-voice**:

```sh
cd ~/.local/src/PHYX/DESKTOP
git clone git@github.com:r0-zero/ardai-voice.git && cd ardai-voice
make                      # /data/opt altındakileri kendisi bulur; bulduklarını yazar
make test
sudo make install         # /usr/bin/{ardai-voiced,ardai-voice}, systemd user unit
make install-scripts      # sudo'suz: ~/.local/bin/ardai-voice-{models,train}
ardai-voice-models --piper  # /data/models/voice (~2 GB: Supertonic, Whisper turbo, Piper)
```

Ayarlar `~/.config/phyos/ardai-voice/voice.conf`'ta; her satır isteğe bağlı, örnek dosyada
hepsi varsayılan değerleriyle var:

```sh
mkdir -p ~/.config/phyos/ardai-voice
cp voice.conf.example ~/.config/phyos/ardai-voice/voice.conf
systemctl --user daemon-reload
systemctl --user enable --now ardai-voice
ardai-voice status        # motorlar, durum, son ölçümler
ardai-voice say "Merhaba, ben ardai."
```

Sonra "Ardai, saat kaç?" de. Uyandırma modeli henüz yoksa (aşağıda) Whisper adı dinler;
çalışır ama Whisper GPU'da sürekli yüklü kalır ve her konuşmada biraz çalışır. Model varsa
Whisper yalnızca addan sonra çalışır ve 10 dakika soru gelmezse GPU'dan çıkar
(`asr_unload_after`); ondan sonraki ilk soru, model yeniden yüklenirken biraz gecikir.

## pdwm ve pdwmbar

- `ardai-voice toggle`: boştaysa dinlemeye başlar, dinliyor ya da konuşuyorsa durdurur. Bir
  tuşa bağla (Mod+A ardai popup'ında, örneğin Mod+Shift+A):
  `{ MODKEY|ShiftMask, XK_a, spawn, SHCMD("ardai-voice toggle") },`
- `ardai-voice listen`, `stop`, `mute`, `unmute` tek tek de var.
- `ardai-voice bar` sürekli çalışır ve her durum değişikliğinde pdwmbar için tek satır yazar
  (ikon ve "dinliyor", "düşünüyor", "konuşuyor"). `ardai-voice watch` aynısını JSON olarak verir.

## Uyandırma kelimesini eğitmek

Model `/data/ardai/voice/wakeword/ardai.onnx`'e yazılır ve `wake=auto` onu bulunca kullanır.
Yalnızca yerel veriyle, CPU'da eğitilir (ilk seferde sentez yüzünden uzun sürer, sonra önbellekten):

```sh
python -m venv /data/opt/voice-train
/data/opt/voice-train/bin/pip install numpy onnx onnxruntime sherpa-onnx soundfile
ardai-voice record ardai              # 50 klip: her klipte bir kez "ardai" de, sonra dur
ardai-voice record -n 30 speech       # 30 klip: normal konuş, adı söyleme
ardai-voice-train 2>&1 | tee /tmp/ardai-wake-train.log   # make install-scripts kurar
```

- Eğitim Supertonic'in 10 sesiyle ve Piper sesleriyle adı (ve "Arda", "arada", "aday" gibi
  yakın kelimeleri) sentezler, gürültü ve oda yankısı ekler; senin kliplerini fazla ağırlıkla
  katar. Kendi sesin olmadan da çalışır, kendi sesinle çok daha iyi olur.
- Sonunda bir eşik önerir: `wake_threshold=` satırını voice.conf'a yaz.
- ardai kullandıkça yanlış uyanmaları (`data/false-wakes`) ve doğru uyanmaları
  (`data/wake-heard`) saklar; arada bir yeniden eğitmek modeli sana alıştırır.
- `ardai-voice-train` eğitim sürerken ardai-voice'u durdurur (eğitim bütün çekirdekleri
  kullanır), bitince yeniden başlatır.
- Daha fazla olumsuz ses için `--negatives KLASÖR` (podcast, Common Voice Türkçe, video sesi).

## Hoparlörden geri gelen ses

ardai'nin kendi sesi mikrofona girerse kendini dinleyebilir. Kulaklıkta sorun yok. Hoparlörle:

- Konuşurken uyandırma eşiği yükselir (`wake_threshold_speaking=0.8`) ve yalnızca ad ya da
  durdurma kelimeleri sözü keser (`barge_in=wake`).
- PipeWire'ın yankı giderme modülü yardımcı olur, mikrofon ve hoparlör aynı cihazdaysa
  (örneğin bir webcam ve monitör hoparlörü değil, aynı ses kartı) daha iyi çalışır:

```sh
mkdir -p ~/.config/pipewire/pipewire.conf.d
cat > ~/.config/pipewire/pipewire.conf.d/echo-cancel.conf <<'EOF'
context.modules = [
  { name = libpipewire-module-echo-cancel
    args = {
      library.name = aec/libspa-aec-webrtc
      capture.props  = { node.name = "ec-capture" }
      source.props   = { node.name = "ec-source" node.description = "Mikrofon (yankısız)" }
      sink.props     = { node.name = "ec-sink" node.description = "Hoparlör (yankısız)" }
      playback.props = { node.name = "ec-playback" }
    }
  }
]
EOF
systemctl --user restart pipewire pipewire-pulse
```

Sonra voice.conf'a `input=ec-source` ve `output=ec-sink` yaz.

## Hız

Hedef: sen susunca bir saniyeden kısa sürede ilk ses. Her soru
`/data/ardai/voice/turns.jsonl`'a ölçümleriyle yazılır (`endpoint_ms`, `asr_ms`,
`to_first_audio_ms`, ...), `ardai-voice status` sonuncusunu gösterir. Bir WAV ile ölçmek için:

```sh
systemctl --user stop ardai-voice
ardai-voice bench /tmp/soru.wav /tmp/cevap.wav
```

Ayar düğmeleri: `end_silence` (cümle sonu için beklenen sessizlik, varsayılan 480 ms),
`tts_steps` (Supertonic kalitesi ve hızı), `fast_max_tokens`.

## Konuşma sentezini değiştirmek

`tts=command` ile kendi programın konuşur. ardai-voiced onu bir kez başlatır, her cümleyi bir
JSON satırı olarak stdin'ine yazar (`{"text": "...", "lang": "tr"}`). Program başlarken bir kez
`rate 24000` gibi bir satır yazar; sonra her cümle için bir ya da daha çok
`[u32 bayt sayısı][16 bit mono PCM]` parçası ve cümlenin sonunda `[u32 0]`.

## Testler

```sh
make test                                   # birim testleri; modeller varsa eğitim ile C akışının
                                            # aynı puanı verdiği ve uçtan uca test
VOICE_MODELS=/data/models/voice VOICE_TEST_WAV=/tmp/soru.wav VOICE_TEST_ASR=sherpa-onnx-whisper-turbo \
	sh tests/test_e2e.sh                     # sahte ardaid ve sahte yerel modelle beş senaryo
```
