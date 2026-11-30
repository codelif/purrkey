#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "../proto.h"
#include "loop.h"

#define BOARD_VID 0x234b
#define BOARD_PID 0x0000
#define BOARD_SERIAL "0A6A2EDBDA30B190"

extern cat_state_t st;
extern bool verbose;

void st_dirty(bool now);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
const char *run_path(const char *name);
const char *state_path(const char *name);
void flip_set(bool on);

// shared link in board.c, the os side finds the port and hands over the fd
void board_attach(int fd);
void board_detach(void);
bool board_attached(void);
int board_init(void);
void board_send(uint8_t type, const void *p, size_t n);
void ctl_broadcast(const uint8_t *p, size_t n);
int ctl_init(void);
int client_main(int argc, char **argv);
void csend(uint8_t type, const void *p, size_t n);
ssize_t crecv(uint8_t *b, size_t n, int ms);
int passkeys_cmd(int argc, char **argv);
int backup_cmd(int argc, char **argv);
int restore_cmd(int argc, char **argv);
int totp_cmd(int argc, char **argv);
void notice_prompt(const cat_prompt_evt_t *e);
void clip_code(const cat_to_value_t *v);
void notify_user(const char *body);
int usage(void);

int keys_init(void);

#ifdef __APPLE__
int audio_init(void);
void audio_capture(bool on);
int music_init(void);
int desk_init(void);
int power_init(void);
int cam_init(void);
#else
int pulse_init(void);
void pulse_capture(bool on);
int bus_init(void);
int hypr_init(void);
int sys_init(void);
int idle_init(void);
int osu_init(void);
int tab_open(void);
void tab_close(void);
void osu_pen(float u, float v, bool near);
bool hypr_osu(double *w, double *h);
#endif
