/* drivers/include/drivers/launcher_view.h -- the launcher (RIBBON_WIN_LAUNCHER),
 * the home view: its Shortcuts face (drivers/shortcuts.h) and its Files
 * face (the mounted volumes and their directories). drivers/launcher_view.c
 * says how each works; doc/user/launcher.md is the user's side. */

#ifndef LUGALOS_DRIVERS_LAUNCHER_VIEW_H
#define LUGALOS_DRIVERS_LAUNCHER_VIEW_H

#include "drivers/canvas1.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void     launcher_init(void);
bool     launcher_open(void);
void     launcher_close(void);
bool     launcher_is_active(void);
uint8_t  launcher_get_slot_id(void);
void     launcher_update(void);
bool     launcher_tap(int client_x, int client_y);
/* Press feedback: the control under a finger that went down shows pressed
 * until launcher_release(). */
void     launcher_release(void);
/* A finger dragging over the launcher: the face's list or grid follows it, and
 * glides on when it lifts still moving (dy over its last ms). */
void     launcher_drag(int dy);
/* The control gallery in place of the launcher's content (`launcher
 * gallery`; its Done button ends it): every ugui control, by touch and keys. */
void     launcher_gallery(bool on);
/* An alert over the launcher (opened and focused for it): an icon by name
 * (drivers/icons.h, NULL none), its title and message, and buttons from
 * the right, the last the default (Enter), `cancel` Esc's; done(choice,
 * arg) once it is answered. One at a time: a new one replaces it. The
 * buttons must outlive it. On the views task. */
typedef void (*launcher_ask_fn)(int choice, void *arg);
void     launcher_ask(const char *icon, const char *title, const char *msg, const char *const *buttons, int count,
                      int cancel, launcher_ask_fn done, void *arg);
/* That alert taken away unanswered (what it asked about settled itself). */
void     launcher_ask_dismiss(launcher_ask_fn done, void *arg);
bool     launcher_poll_exec(char *out_cmd, size_t max_len);
void     launcher_report(void);
/* `uxbench`, on the views task: face shown (0 Shortcuts, 1 Files) and, when
 * dir is non-NULL, dir listed in the Files face from its top, without a
 * draw and without saving launcher.face. The face and directory shown
 * before go to was_face and was_dir (cap bytes), to be shown again the same
 * way. false: dir did not open, and nothing changed. */
bool     launcher_bench_show(int face, const char *dir, int *was_face, char *was_dir, unsigned cap);
/* `uxbench`, on the views task: the entries the Files face lists. */
int      launcher_bench_files(void);

#endif /* LUGALOS_DRIVERS_LAUNCHER_VIEW_H */
