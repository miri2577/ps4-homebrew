// Gemeinsames Konfigurationsformat von Plugin und App.
//
// /data/pinlock/config.ini
//   pin = <sha256-hex von "pinlock:" + Salz + ":" + PIN>
//   salt = <zufällige Hex-Zeichen>
//   tries = 3            Fehlversuche bis zur Wartezeit
//   lockout = 5          Wartezeit in Minuten
//   [locked]
//   CUSA12345 = Spielname      (Name optional, nur zur Anzeige)
//   [folders]
//   <Ordnername>               von der App gepflegt, nur zur Anzeige
//
// /data/pinlock/state   Zähler der Fehlversuche: "<anzahl> <unix-zeit-bis>"
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define PINLOCK_DIR "/data/pinlock"
#define PINLOCK_CONFIG PINLOCK_DIR "/config.ini"
#define PINLOCK_STATE PINLOCK_DIR "/state"

#define PL_MAX_TITLES 512
#define PL_MAX_FOLDERS 64
#define PL_ID_LEN 16
#define PL_NAME_LEN 96

typedef struct {
    char id[PL_ID_LEN];
    char name[PL_NAME_LEN];
} pl_title;

typedef struct {
    char pin_hash[65];
    char salt[33];
    int tries;
    int lockout_min;
    int n_titles;
    pl_title titles[PL_MAX_TITLES];
    int n_folders;
    char folders[PL_MAX_FOLDERS][PL_NAME_LEN];
} pl_config;

void pl_config_defaults(pl_config *c);
// false, wenn die Datei fehlt oder nicht lesbar ist (c ist dann mit Defaults gefüllt).
bool pl_config_load(pl_config *c, const char *path);
bool pl_config_save(const pl_config *c, const char *path);

bool pl_is_locked(const pl_config *c, const char *title_id);
bool pl_lock(pl_config *c, const char *title_id, const char *name);
void pl_unlock(pl_config *c, const char *title_id);

void pl_hash_pin(const char *salt, const char *pin, char out[65]);
void pl_set_pin(pl_config *c, const char *pin, const char *salt);
bool pl_check_pin(const pl_config *c, const char *pin);
bool pl_has_pin(const pl_config *c);

// Fehlversuchszähler (überlebt Neustarts des Spiels).
typedef struct {
    int fails;
    int64_t until;  // Unix-Zeit, bis zu der keine Eingabe möglich ist (0 = keine Sperre)
} pl_state;

void pl_state_load(pl_state *s, const char *path);
void pl_state_save(const pl_state *s, const char *path);
