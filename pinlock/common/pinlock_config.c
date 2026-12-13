#include "pinlock_config.h"
#include "sha256.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}

static void copy(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

void pl_config_defaults(pl_config *c) {
    memset(c, 0, sizeof(*c));
    c->tries = 3;
    c->lockout_min = 5;
}

bool pl_config_load(pl_config *c, const char *path) {
    pl_config_defaults(c);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[256];
    enum { S_MAIN, S_LOCKED, S_FOLDERS, S_OTHER } sec = S_MAIN;
    while (fgets(line, sizeof line, f)) {
        trim(line);
        if (!line[0] || line[0] == '#' || line[0] == ';') continue;
        if (line[0] == '[') {
            if (!strcmp(line, "[locked]")) sec = S_LOCKED;
            else if (!strcmp(line, "[folders]")) sec = S_FOLDERS;
            else sec = S_OTHER;
            continue;
        }
        char *eq = strchr(line, '=');
        char key[128] = {0}, val[160] = {0};
        if (eq) {
            *eq = 0;
            copy(key, sizeof key, line);
            copy(val, sizeof val, eq + 1);
            trim(key);
            trim(val);
        } else {
            copy(key, sizeof key, line);
        }
        switch (sec) {
        case S_MAIN:
            if (!strcmp(key, "pin")) copy(c->pin_hash, sizeof c->pin_hash, val);
            else if (!strcmp(key, "salt")) copy(c->salt, sizeof c->salt, val);
            else if (!strcmp(key, "tries")) c->tries = atoi(val);
            else if (!strcmp(key, "lockout")) c->lockout_min = atoi(val);
            break;
        case S_LOCKED:
            pl_lock(c, key, val);
            break;
        case S_FOLDERS:
            if (c->n_folders < PL_MAX_FOLDERS)
                copy(c->folders[c->n_folders++], PL_NAME_LEN, key);
            break;
        default:
            break;
        }
    }
    fclose(f);
    if (c->tries < 1) c->tries = 1;
    if (c->lockout_min < 0) c->lockout_min = 0;
    return true;
}

bool pl_config_save(const pl_config *c, const char *path) {
    char tmp[256];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "# PinLock - von der PinLock-App geschrieben\n");
    fprintf(f, "pin = %s\nsalt = %s\ntries = %d\nlockout = %d\n", c->pin_hash, c->salt, c->tries, c->lockout_min);
    fprintf(f, "\n[locked]\n");
    for (int i = 0; i < c->n_titles; i++) {
        if (c->titles[i].name[0]) fprintf(f, "%s = %s\n", c->titles[i].id, c->titles[i].name);
        else fprintf(f, "%s\n", c->titles[i].id);
    }
    fprintf(f, "\n[folders]\n");
    for (int i = 0; i < c->n_folders; i++) fprintf(f, "%s\n", c->folders[i]);
    if (fclose(f) != 0) return false;
    return rename(tmp, path) == 0;
}

bool pl_is_locked(const pl_config *c, const char *id) {
    for (int i = 0; i < c->n_titles; i++)
        if (!strcasecmp(c->titles[i].id, id)) return true;
    return false;
}

bool pl_lock(pl_config *c, const char *id, const char *name) {
    if (!id || !id[0] || pl_is_locked(c, id)) return true;
    if (c->n_titles >= PL_MAX_TITLES) return false;
    pl_title *t = &c->titles[c->n_titles++];
    copy(t->id, sizeof t->id, id);
    copy(t->name, sizeof t->name, name ? name : "");
    return true;
}

void pl_unlock(pl_config *c, const char *id) {
    for (int i = 0; i < c->n_titles; i++) {
        if (!strcasecmp(c->titles[i].id, id)) {
            memmove(&c->titles[i], &c->titles[i + 1], (size_t)(c->n_titles - i - 1) * sizeof(pl_title));
            c->n_titles--;
            return;
        }
    }
}

void pl_hash_pin(const char *salt, const char *pin, char out[65]) {
    char buf[128];
    int n = snprintf(buf, sizeof buf, "pinlock:%s:%s", salt, pin);
    sha256_hex(buf, (size_t)n, out);
}

void pl_set_pin(pl_config *c, const char *pin, const char *salt) {
    copy(c->salt, sizeof c->salt, salt);
    pl_hash_pin(c->salt, pin, c->pin_hash);
}

bool pl_has_pin(const pl_config *c) { return strlen(c->pin_hash) == 64; }

bool pl_check_pin(const pl_config *c, const char *pin) {
    if (!pl_has_pin(c)) return false;
    char h[65];
    pl_hash_pin(c->salt, pin, h);
    // konstante Laufzeit
    unsigned diff = 0;
    for (int i = 0; i < 64; i++) diff |= (unsigned)(h[i] ^ c->pin_hash[i]);
    return diff == 0;
}

void pl_state_load(pl_state *s, const char *path) {
    s->fails = 0;
    s->until = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    long long until = 0;
    if (fscanf(f, "%d %lld", &s->fails, &until) == 2) s->until = until;
    fclose(f);
}

void pl_state_save(const pl_state *s, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%d %lld\n", s->fails, (long long)s->until);
    fclose(f);
}
