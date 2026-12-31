// The system's sleep, taken as Android takes the app leaving the screen: the game is suspended before the system sleeps and continued after it wakes.
// Without this the game ran into the sleep and saw it on waking: its system tick is the CPU's counter (hle_os.c, the fast clock), which on these devices goes on counting
// while the system sleeps (cntvct_el0 beside CLOCK_BOOTTIME on an Odin 3: 3.9 s apart after 9 hours asleep; CLOCK_MONOTONIC stops). Star Fox's watchdog then ended the game
// ("System vgame_sim appears dead: last reported in 182576 ms ago", the 183 s the device slept). A suspended game's clock is frozen and set again on its return
// (nxhost_lifecycle: guest_clock_freeze_for), so it sees no time pass, as on the console.
// logind tells of the sleep on the system bus (the signal PrepareForSleep) and waits for whoever holds a delay lock (Inhibit, at most InhibitDelayMaxSec, 5 s by default)
// before it sleeps. libdbus is opened at run time, as libvulkan is: on a system without it, without logind or without the bus, nothing is watched and a sleep is as before.
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "android/input_android.h"
#define LOGIND "org.freedesktop.login1"
#define MANAGER LOGIND ".Manager"
#define BUS "org.freedesktop.DBus"
// What is used of libdbus-1.so.3 (dbus/dbus.h: DBUS_BUS_SYSTEM 1; the type codes are the signature's letters; dbus_bool_t is 32 bits)
#define DBUS_FNS(F) \
    F(void *, dbus_bus_get_private, (int, void *)) F(void, dbus_connection_set_exit_on_disconnect, (void *, uint32_t)) F(void, dbus_connection_close, (void *)) \
    F(void, dbus_connection_unref, (void *)) F(void *, dbus_message_new_method_call, (const char *, const char *, const char *, const char *)) \
    F(uint32_t, dbus_message_append_args_valist, (void *, int, va_list)) F(void *, dbus_connection_send_with_reply_and_block, (void *, void *, int, void *)) \
    F(uint32_t, dbus_message_get_args, (void *, void *, int, ...)) F(void, dbus_message_unref, (void *)) F(uint32_t, dbus_connection_read_write, (void *, int)) \
    F(void *, dbus_connection_pop_message, (void *)) F(uint32_t, dbus_message_is_signal, (void *, const char *, const char *)) \
    F(const char *, dbus_message_get_sender, (void *))
#define F(ret, name, args) static ret (*name) args;
DBUS_FNS(F)
#undef F
static int dbus_open(void) {
    void *lib = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
#define F(ret, name, args) if (lib && !(name = (ret (*) args)dlsym(lib, #name))) lib = NULL;
    DBUS_FNS(F)
#undef F
    return lib != NULL;
}

// A method call that waits for its answer (2 s); the arguments as dbus_message_append_args takes them. NULL = it failed
static void *call(void *c, const char *to, const char *path, const char *iface, const char *method, int first, ...) {
    void *m = dbus_message_new_method_call(to, path, iface, method), *r = NULL;
    va_list ap; va_start(ap, first);
    if (m && dbus_message_append_args_valist(m, first, ap)) r = dbus_connection_send_with_reply_and_block(c, m, 2000, NULL);
    va_end(ap);
    if (m) dbus_message_unref(m);
    return r;
}
// The delay lock: a descriptor that holds the sleep back while it is open; -1 = refused
static int delay_lock(void *c) {
    const char *what = "sleep", *who = "Banana Native", *why = "The game is suspended before the system sleeps", *mode = "delay";
    void *r = call(c, LOGIND, "/org/freedesktop/login1", MANAGER, "Inhibit", 's', &what, 's', &who, 's', &why, 's', &mode, 0);
    int fd = -1;
    if (!r || !dbus_message_get_args(r, NULL, 'h', &fd, 0)) fd = -1;
    if (r) dbus_message_unref(r);
    if (fd < 0) fprintf(stderr, "[RED] [front] logind gave no delay lock: the next sleep may not wait for the game to be suspended\n");
    return fd;
}
// Whether logind sent the message. The bus gives a signal its sender's own name (":1.5"), and any process may send a signal straight to this connection, so the
// interface and member alone say nothing: a made-up PrepareForSleep would suspend the game. logind's name is asked of the bus when the sender is not the one known
// (the first signal, or logind started again)
static int from_logind(void *c, void *m, char *owner, size_t n) {
    const char *who = dbus_message_get_sender(m), *name = LOGIND, *o;
    if (!who) return 0;
    if (strcmp(who, owner)) {
        void *r = call(c, BUS, "/org/freedesktop/DBus", BUS, "GetNameOwner", 's', &name, 0);
        if (r && dbus_message_get_args(r, NULL, 's', &o, 0)) snprintf(owner, n, "%s", o);
        if (r) dbus_message_unref(r);
    }
    return !strcmp(who, owner);
}
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void *watch(void *arg) {
    (void)arg;
    void *c = dbus_open() ? dbus_bus_get_private(1, NULL) : NULL;
    if (!c) { fprintf(stderr, "[front] no libdbus or no system bus: the game is not suspended when the system sleeps\n"); return NULL; }
    dbus_connection_set_exit_on_disconnect(c, 0);
    // The signal is asked for with a call that is answered, and before the lock: a lock held by a watcher that never hears of the sleep would only delay every sleep
    const char *rule = "type='signal',sender='" LOGIND "',interface='" MANAGER "',member='PrepareForSleep'";
    void *r = call(c, BUS, "/org/freedesktop/DBus", BUS, "AddMatch", 's', &rule, 0);
    int lock = -1, suspended = 0, heard = r != NULL;
    char logind[64] = "";
    if (heard) {
        dbus_message_unref(r);
        lock = delay_lock(c);
        fprintf(stderr, "[front] the game is suspended when the system sleeps (logind)\n");
        // What is queued is taken before each read: a read waits for the bus's next bytes also with messages queued, and a signal that came during one of the calls
        // above or below (they queue what is not their answer) would wait there for the next message, which may never come
        do
            for (void *m; (m = dbus_connection_pop_message(c)); dbus_message_unref(m)) {
                uint32_t sleeps;
                if (!dbus_message_is_signal(m, MANAGER, "PrepareForSleep") || !from_logind(c, m, logind, sizeof logind) ||
                    !dbus_message_get_args(m, NULL, 'b', &sleeps, 0) || !sleeps == !suspended) continue;
                suspended = !!sleeps;
                if (sleeps) {   // (onPause, onStop; then the system may sleep)
                    double t = now_s(); nxhost_lifecycle(0); nxhost_lifecycle(1);
                    fprintf(stderr, "[front] the system sleeps: the game was suspended in %.0f ms\n", (now_s() - t) * 1e3);
                    if (lock >= 0) close(lock);
                    lock = -1;
                } else { nxhost_lifecycle(2); nxhost_lifecycle(3); fprintf(stderr, "[front] the system woke: the game goes on\n"); lock = delay_lock(c); }   // (onStart, onResume; then the lock for the next sleep)
            }
        while (dbus_connection_read_write(c, -1));
    }
    // The bus closed, or gave no signals: nothing more is heard, so a game suspended for a sleep goes on now, as nobody would say when the system woke
    if (lock >= 0) close(lock);
    if (suspended) { nxhost_lifecycle(2); nxhost_lifecycle(3); }
    dbus_connection_close(c); dbus_connection_unref(c);
    fprintf(stderr, "[RED] [front] %s: the game is not suspended when the system sleeps%s\n", heard ? "the system bus closed" : "the system bus gave no sleep signals", suspended ? "; it goes on" : "");
    return NULL;
}
void nx_linux_sleep_watch(void) { pthread_t t; if (!pthread_create(&t, NULL, watch, NULL)) pthread_detach(t); }
