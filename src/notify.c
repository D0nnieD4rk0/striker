#define _GNU_SOURCE
#include "native.h"
#include <glib.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>

#define SERVICE "org.freedesktop.Notifications"
#define PATH "/org/freedesktop/Notifications"

struct Reply { bool done, ok; char *plain_owner; };

static int capabilities(sd_bus_message *m, void *user, sd_bus_error *error)
{
    (void)error;
    struct Reply *reply = user;
    const char *cap;
    reply->done = true;
    if (sd_bus_message_has_signature(m, "as") <= 0 ||
        sd_bus_message_enter_container(m, 'a', "s") <= 0) return 1;
    for (int i = 0; i < 128; ++i) {
        int rc = sd_bus_message_read_basic(m, 's', &cap);
        if (rc <= 0) {
            const char *sender = sd_bus_message_get_sender(m);
            if (rc == 0 && sender && sender[0] == ':') reply->plain_owner = g_strdup(sender);
            break;
        }
        if (!strcmp(cap, "body-markup")) break;
    }
    return 1;
}

static int notified(sd_bus_message *m, void *user, sd_bus_error *error)
{
    (void)error;
    struct Reply *reply = user;
    reply->done = true;
    reply->ok = sd_bus_message_has_signature(m, "u") > 0;
    return 1;
}

/* Called only on Goose's notification worker. Bound the whole operation,
   including a bus that accepts a connection but never authenticates. */
static void call_until(sd_bus *bus, sd_bus_message *msg, sd_bus_message_handler_t callback,
                       struct Reply *reply, gint64 deadline)
{
    gint64 remaining = deadline - g_get_monotonic_time();
    sd_bus_slot *slot = NULL;
    if (remaining <= 0 || sd_bus_call_async(bus, &slot, msg, callback, reply, remaining) < 0) return;
    while (!reply->done && (remaining = deadline - g_get_monotonic_time()) > 0) {
        int r = sd_bus_process(bus, NULL);
        if (r < 0 || (r == 0 && sd_bus_wait(bus, remaining) < 0)) break;
    }
    sd_bus_slot_unref(slot);
}

int st_send_notice(const struct Notice *notice)
{
    /* Normal desktop session buses use Unix sockets. Do not allow transports
       such as unixexec (starts a process) or tcp (can block in DNS). If unset,
       sd-bus falls back to $XDG_RUNTIME_DIR/bus. */
    const char *address = secure_getenv("DBUS_SESSION_BUS_ADDRESS");
    for (const char *p = address; p;) {
        if (strncmp(p, "unix:", 5)) return 0;
        p = strchr(p, ';');
        if (p) ++p;
    }
    gint64 deadline = g_get_monotonic_time() + 1000000;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0) return 0;

    const char *body = notice->body;
    char *escaped = NULL;
    struct Reply caps = {0};
    sd_bus_message *msg = NULL;
    if (strpbrk(body, "<>&\"'")) {
        if (sd_bus_message_new_method_call(bus, &msg, SERVICE, PATH, SERVICE, "GetCapabilities") >= 0)
            call_until(bus, msg, capabilities, &caps, g_get_monotonic_time() + 250000);
        msg = sd_bus_message_unref(msg);
        /* Only the body permits markup. Unknown capabilities err on the
           safe side, including servers that do not implement the query. */
        if (!caps.plain_owner) body = escaped = g_markup_escape_text(body, -1);
    }

    struct Reply result = {0};
    /* Only the particular server that promised plain text gets raw body text,
       even if the owner of the well-known name changes between the two calls. */
    const char *recipient = caps.plain_owner ? caps.plain_owner : SERVICE;
    if (sd_bus_message_new_method_call(bus, &msg, recipient, PATH, SERVICE, "Notify") >= 0 &&
        sd_bus_message_append(msg, "susssasa{sv}i", "Striker", (uint32_t)0, "",
                              notice->title, body, 0, 0, (int32_t)-1) >= 0)
        call_until(bus, msg, notified, &result, deadline);
    sd_bus_message_unref(msg);
    sd_bus_close_unref(bus);
    g_free(escaped);
    g_free(caps.plain_owner);
    return result.ok;
}
