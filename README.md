# PS4-Homebrew (GoldHEN)

Zwei Apps für eine PS4 mit GoldHEN (geschrieben für Firmware 14.00), gebaut mit dem
OpenOrbis-Toolchain. Gemeinsamer Unterbau: `ps4kit/` (Grafik im PS4-Stil, Eingabe, HTTP,
Tastatur, Ton), mit einer PC-Version für Tests.

| App | Paket | Zweck |
| --- | --- | --- |
| PinLock | `pinlock/dist/PinLock-<Version>.pkg` | Spiele und Ordner mit PIN sperren |
| HiFlix | `dist/HiFlix-<Version>.pkg` | Filme und Serien aus HiDrive |
| HiStart | `dist/HiStart-<Version>.pkg` | Eigener Starter: Spiele als Raster/Coverflow, Ordner als Reiter |
| KbdTest | `dist/KbdTest-<Version>.pkg`, `dist/KbdTestN-<Version>.pkg` | Diagnose der Bildschirmtastatur |

Die Version (`PKG_VERSION` im Makefile der App) steht im Dateinamen, im Protokoll und bei HiFlix
unten in den Einstellungen; bei jeder Lieferung hochzählen.

Installieren: PKG per GoldHEN-FTP (Port 2121) nach `/data/pkg/` oder auf einen USB-Stick
(exFAT/FAT32), dann *Einstellungen → Debug-Einstellungen → Game → Package Installer*.
Jede App schreibt ein Protokoll nach `/data/<app>/log.txt`.

## Erkenntnisse von der echten Konsole (Slim, FW 14.00)

- Piglet (OpenGL ES) braucht `CATEGORY gde` + `FORMAT obs` in param.sfo, `--paid 0x3800000000000035`
  und die Piglet-authinfo; sonst liefert `eglGetDisplay` keine Anzeige.
- Mit diesen Rechten lädt das System Bibliotheken nicht von selbst: VideoOut, AudioOut, Pad,
  UserService, CommonDialog usw. mit `sceSysmoduleLoadModuleInternal` laden, sonst Absturz beim
  ersten Aufruf.
- `sceSystemServiceHideSplashScreen()` nach dem Grafikstart, sonst verdeckt der Startbildschirm die App.
- Beenden über `sceSystemServiceLoadExec("exit")`; Rückkehr aus `main()` gilt als Absturz.
- Offen: Die Bildschirmtastatur (sceImeDialog) bricht beim ersten Zeichen mit „abgebrochen“ ab,
  unabhängig von Typ, Benutzer, Puffer und Zeichenweg (KbdTest 1.00). KbdTest 1.01 prüft
  zusätzlich libSceIme/ImeBackend, KbdTestN dieselben Tests mit normalen App-Rechten
  (`PK_RIGHTS=normal`).

## PinLock

1. App starten, PIN festlegen (4–8 Ziffern).
2. *Einstellungen → Plugin einrichten*: kopiert `pinlock.prx` nach
   `/data/GoldHEN/plugins/` und trägt es unter `[default]` in `plugins.ini` ein.
   Danach die Konsole neu starten (GoldHEN liest die Plugins beim Laden).
3. Unter *Spiele* einzelne Titel sperren, unter *Ordner* ganze Bibliotheksordner.
   Neue Spiele in einem gesperrten Ordner werden beim nächsten Öffnen von PinLock mitgesperrt.

Beim Start eines gesperrten Spiels fragt das Plugin die PIN ab. Bei falscher PIN oder Abbruch
wird das Spiel beendet. Nach zu vielen Fehlversuchen folgt eine Sperrzeit (einstellbar).

Grenzen: Die Sperre wirkt nur, solange GoldHEN mit Plugins geladen ist. Wer GoldHEN-Menü,
FTP oder Debug-Einstellungen bedienen kann, kann sie umgehen. Zusätzlich Sonys
Jugendschutz für das Kinderkonto nutzen.

## HiFlix

Liest wie PigFlix `/Pigflix/Filme` und `/Pigflix/Serien` aus HiDrive (WebDAV) und holt
Poster, Hintergründe und Beschreibungen von TMDB.

- Ordnerregeln: Film = Videodatei im Filmordner oder Unterordner mit genau einem Video.
  Serie = Ordner mit Staffelordnern (`Staffel 1`, `Season 01`, …) oder losen Folgen.
- Erster Start: HiDrive-Benutzername und -Passwort eingeben, *Anmeldung prüfen*.
- TMDB-Schlüssel: wird beim Bauen aus `hiflix/tmdb.key` oder `~/StreamX/secrets.json`
  übernommen, sonst in den Einstellungen eintragen. Ohne Schlüssel gibt es Titelkacheln statt Postern.
- Daten auf der Konsole: `/data/hiflix/` (config.json, library.json, progress.json, Bild-Cache).

Bedienung:

| Taste | Bibliothek | Wiedergabe |
| --- | --- | --- |
| ✕ | öffnen | Pause / Sprung bestätigen |
| △ | Raster ↔ Coverflow | Diagnosezeile |
| □ | Suchen | Ton- und Untertitelspur |
| L1/R1 | Filme ↔ Serien | −/+ 60 s |
| ←/→ | | −/+ 10 s |
| L2/R2 | | −/+ 5 min |
| OPTIONS | Sortierung, neu einlesen, Einstellungen | |
| ◯ | zurück / Suche löschen | beenden (Position wird gemerkt) |

Wiedergabe: H.264 (8 Bit) und HEVC (8/10 Bit) dekodiert der Hardware-Dekoder der PS4
(libSceVideodec2). Alles andere (AV1, VP9, MPEG-2, H.264 mit 10 Bit, 4:2:2 …) und jeder Fall, in
dem der Hardware-Dekoder nicht startet oder wiederholt Fehler meldet, läuft über FFmpeg auf der
CPU; die Umschaltung passiert automatisch. Welcher Weg gerade läuft, zeigt △ im Player
(„Hardware“ / „Software“) und das Log `/data/hiflix/log.txt` (Zeilen `hwdec:`). Mit einer leeren
Datei `/data/hiflix/software-video` lässt sich der Hardware-Dekoder abschalten. Die Umrechnung
in RGB macht weiter die CPU (etwa 5 ms je 1080p-Bild). Die Slim gibt höchstens 1080p aus.
Ungetestet auf echter Hardware. Untertitel: Text-Spuren (SRT/ASS) ja, Bild-Untertitel
(PGS/VobSub) noch nicht. Ton wird auf Stereo heruntergemischt.

## Bauen

```sh
source env.sh
make -C pinlock/plugin            # pinlock.prx
make -C pinlock/app pkg           # PinLock-Paket
make -C hiflix pkg                # HiFlix-Paket
make -C histart pkg               # HiStart-Paket
make -C hiflix host               # PC-Testversion (SDL2, System-FFmpeg)
make -C kbdtest pkg               # Tastatur-Test (Piglet-Rechte)
make -C kbdtest -f Makefile.normal pkg   # Tastatur-Test (normale Rechte)
```

FFmpeg für die PS4: `hiflix/tools/build-ffmpeg-ps4.sh` (einmalig, nach `~/opt/ps4deps/ffmpeg-ps4`).

### HiFlix am PC testen (ohne HiDrive und TMDB)

```sh
S=/tmp/hiflix-test; mkdir -p $S/hidrive/Pigflix/Filme $S/hidrive/Pigflix/Serien
cc -O2 hiflix/tools/make_testvideo.c -o $S/make_testvideo $(pkg-config --cflags --libs libavformat libavcodec libavutil) -lm
$S/make_testvideo $S/hidrive/Pigflix/Filme/Test.2024.mkv 60
python3 hiflix/tools/mock_webdav.py $S/hidrive 8765 test geheim &
python3 hiflix/tools/mock_tmdb.py 8766 &
mkdir -p $S/data && echo '{"user":"test","pass":"geheim","webdav":"http://127.0.0.1:8765/users"}' > $S/data/config.json
cd hiflix && TMDB_KEY=test make -B host
HIFLIX_TMDB_BASE=http://127.0.0.1:8766/3 HIFLIX_IMG_BASE=http://127.0.0.1:8766/t/p/ \
  PK_DATA=$S/data PK_ASSETS=../ps4kit/assets build_host/hiflix
```

Tasten am PC: Pfeile, Enter = ✕, Escape/Rücktaste = ◯, T = △, S = □, Q/E = L1/R1, 1/3 = L2/R2, O = OPTIONS.

## Lizenz

MIT, siehe [LICENSE](LICENSE). Fremdkomponenten (stb, SQLite, Schrift Inter, FFmpeg) behalten
ihre eigenen Lizenzen, aufgeführt in [THIRD-PARTY.md](THIRD-PARTY.md). Die Anbindung an libSceVideodec2 folgt
dem jaja-video-player (MIT) und den nachgebauten Strukturen von shadPS4.
