// sleep_logind.c on the build machine, with a libdbus that follows a script: clang -Idm/host linux/host/sleep_logind_test.c -lpthread -o /tmp/t && /tmp/t
// A script is what the bus sends, one message a read: S / W PrepareForSleep(true / false) from logind, s / w the same from another sender, n a sleep from no sender, x another message,
// R logind started again (a new name, no message), ! the bus closes (straight after a letter: in the same read as that message; the end of the script closes it too),
// (…) messages that come while the next Inhibit call waits for its answer.
// As libdbus does, a read waits for the bus's next bytes even with messages queued: the mock counts a read with a message still queued as a watcher left waiting
#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static void *mock(const char *name);
static int g_locks;   // the delay locks open now: the watcher's close is counted
static int lock_close(int fd) { g_locks--; return close(fd); }
#define dlopen(name, flags) ((void *)1)
#define dlsym(lib, name) mock(name)
#define close(fd) lock_close(fd)
#include "sleep_logind.c"
#undef close

typedef struct { char kind; } msg;   // kind: a script letter; 'm' AddMatch, 'i' Inhibit, 'o' GetNameOwner, and 'M' 'I' 'O' their answers
static const char *g_script; static int g_bus, g_match, g_inhibit;   // the case: the script, whether there is a bus, whether AddMatch and Inhibit are answered
static int g_msgs, g_asked, g_owner_asked, g_closed, g_unref, g_stuck, g_gen; static char g_life[64], g_held[64], g_queue[16], g_conn, g_owner[8];
static msg *mk(char kind) { msg *m = calloc(1, sizeof *m); m->kind = kind; g_msgs++; return m; }
static void queue(char kind) { size_t n = strlen(g_queue); g_queue[n] = kind; g_queue[n + 1] = 0; }
void nxhost_lifecycle(int ev) { size_t n = strlen(g_life); g_life[n] = (char)('0' + ev); g_life[n + 1] = 0; }

static void *m_get(int bus, void *err) { (void)err; return bus == 1 && g_bus ? &g_conn : NULL; }
static void m_exit(void *c, uint32_t on) { (void)c; (void)on; }
static void m_close(void *c) { (void)c; g_closed++; }
static void m_unref_c(void *c) { (void)c; g_unref++; }
static void *m_new(const char *to, const char *path, const char *iface, const char *method) {
    (void)to; (void)path; (void)iface; return mk(!strcmp(method, "Inhibit") ? 'i' : !strcmp(method, "AddMatch") ? 'm' : !strcmp(method, "GetNameOwner") ? 'o' : '?');
}
static uint32_t m_append(void *m, int first, va_list ap) { (void)m; (void)first; (void)ap; return 1; }
static void *m_send(void *c, void *m, int ms, void *err) {
    (void)c; (void)ms; (void)err;
    switch (((msg *)m)->kind) {
    case 'm': return g_match ? mk('M') : NULL;
    case 'o': g_owner_asked++; return mk('O');
    case 'i':
        g_asked++;
        if (*g_script == '(') for (g_script++; *g_script && *g_script++ != ')';) queue(g_script[-1]);   // what comes while this call waits
        return g_inhibit ? mk('I') : NULL;
    }
    return NULL;
}
static uint32_t m_args(void *m, void *err, int type, ...) {
    (void)err; va_list ap; va_start(ap, type); char k = ((msg *)m)->kind;
    if (type == 'h') { *va_arg(ap, int *) = open("/dev/null", O_RDONLY); g_locks++; }
    else if (type == 's') *va_arg(ap, const char **) = g_owner;
    else *va_arg(ap, uint32_t *) = k == 'S' || k == 's' || k == 'n';
    va_end(ap); return 1;
}
static void m_unref(void *m) { free(m); g_msgs--; }
static uint32_t m_read(void *c, int ms) {
    (void)c; (void)ms;
    size_t n = strlen(g_held); g_held[n] = (char)('0' + g_locks); g_held[n + 1] = 0;   // (each read notes the locks held just before it)
    if (*g_queue) { g_stuck++; return 0; }   // (the real one would wait here; the run ends instead)
    while (*g_script == 'R') { g_script++; snprintf(g_owner, sizeof g_owner, ":1.%d", ++g_gen); }
    if (!*g_script || *g_script == '!') return 0;
    queue(*g_script++);
    if (*g_script == '!') { g_script++; return 0; }
    return 1;
}
static void *m_pop(void *c) { (void)c; if (!*g_queue) return NULL; msg *m = mk(*g_queue); memmove(g_queue, g_queue + 1, strlen(g_queue)); return m; }
static uint32_t m_signal(void *m, const char *iface, const char *name) { (void)iface; return !strcmp(name, "PrepareForSleep") && strchr("SWswn", ((msg *)m)->kind) != NULL; }
static const char *m_sender(void *m) { char k = ((msg *)m)->kind; return k == 'S' || k == 'W' ? g_owner : k == 'n' ? NULL : ":1.99"; }
static void *mock(const char *name) {
    static const struct { const char *name; void *fn; } f[] = {
        {"dbus_bus_get_private", m_get}, {"dbus_connection_set_exit_on_disconnect", m_exit}, {"dbus_connection_close", m_close}, {"dbus_connection_unref", m_unref_c},
        {"dbus_message_new_method_call", m_new}, {"dbus_message_append_args_valist", m_append}, {"dbus_connection_send_with_reply_and_block", m_send},
        {"dbus_message_get_args", m_args}, {"dbus_message_unref", m_unref}, {"dbus_connection_read_write", m_read}, {"dbus_connection_pop_message", m_pop},
        {"dbus_message_is_signal", m_signal}, {"dbus_message_get_sender", m_sender}};
    for (size_t i = 0; i < sizeof f / sizeof *f; i++) if (!strcmp(name, f[i].name)) return f[i].fn;
    return NULL;
}

static int bad;
// One run of the watcher: the lifecycle calls it made, the locks held before each read, how many locks it asked for and how often it asked for logind's name.
// Always: no read with a message queued, and no message, lock or connection left
static void run(const char *what, const char *script, int bus, int match, int inhibit, const char *life, const char *held, int asked, int owner_asked) {
    g_script = script; g_bus = bus; g_match = match; g_inhibit = inhibit;
    g_msgs = g_locks = g_asked = g_owner_asked = g_closed = g_unref = g_stuck = 0; g_life[0] = g_held[0] = g_queue[0] = 0; g_gen = 5; strcpy(g_owner, ":1.5");
    watch(NULL);
    int ok = !strcmp(g_life, life) && !strcmp(g_held, held) && g_asked == asked && g_owner_asked == owner_asked && !g_stuck && !g_msgs && !g_locks && g_closed == bus && g_unref == bus;
    if (!ok) bad++;
    printf("%s %s: lifecycle '%s', locks held at each read '%s', %d locks and %d names asked for, %d reads with a message queued, %d messages and %d locks left, connection closed %d, released %d\n",
           ok ? "ok  " : "FAIL", what, g_life, g_held, g_asked, g_owner_asked, g_stuck, g_msgs, g_locks, g_closed, g_unref);
}
int main(void) {
    freopen("/dev/null", "w", stderr);
    run("three sleeps", "SWSWSW", 1, 1, 1, "012301230123", "1010101", 4, 1);
    run("each signal twice", "SSWW", 1, 1, 1, "0123", "10011", 2, 1);
    run("a wake with no sleep before it", "WSW", 1, 1, 1, "0123", "1101", 2, 1);
    run("other messages between", "xSxWx", 1, 1, 1, "0123", "110011", 2, 1);
    run("the bus closes while the game is suspended", "S", 1, 1, 1, "0123", "10", 1, 1);
    run("the bus closes while the game runs", "SW", 1, 1, 1, "0123", "101", 2, 1);
    run("a sleep that comes while the first lock is asked for, then the bus closes", "(S)", 1, 1, 1, "0123", "0", 1, 1);
    run("a sleep that comes while the lock is asked for after a wake", "SW(S)W", 1, 1, 1, "01230123", "1001", 3, 1);
    run("a sleep and a wake that come while the first lock is asked for", "(SW)S", 1, 1, 1, "01230123", "10", 2, 1);
    run("a sleep in the same read as the bus's end", "S!", 1, 1, 1, "", "1", 1, 0);
    run("a wake in the same read as the bus's end", "SW!", 1, 1, 1, "0123", "10", 1, 1);
    run("signals from another sender, and from none", "swnsSwW", 1, 1, 1, "0123", "11111001", 2, 4);
    run("logind started again", "SWRSW", 1, 1, 1, "01230123", "10101", 3, 2);
    run("no answer to the signal's registration", "SW", 1, 0, 1, "", "", 0, 0);
    run("no delay lock", "SWSW", 1, 1, 0, "01230123", "00000", 3, 1);
    run("no bus", "SW", 0, 1, 1, "", "", 0, 0);
    printf("sleep_logind: %s\n", bad ? "FAILED" : "all cases ok");
    return bad != 0;
}
