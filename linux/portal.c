#include "cast.h"
#include "kde-script.h"
#include <dbus/dbus.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define SERVICE "org.freedesktop.portal.Desktop"
#define OBJECT "/org/freedesktop/portal/desktop"
#define SCREEN "org.freedesktop.portal.ScreenCast"
static DBusConnection *bus;
static char *active_session;

static void option(DBusMessageIter *dict, const char *key, int type, const void *value)
{
    DBusMessageIter entry, variant;
    char signature[2] = {type, 0};
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, signature, &variant);
    dbus_message_iter_append_basic(&variant, type, value);
    dbus_message_iter_close_container(&entry, &variant);
    dbus_message_iter_close_container(dict, &entry);
}

static DBusMessage *call(const char *method, const char *session, unsigned type, bool response)
{
    DBusMessage *message = dbus_message_new_method_call(SERVICE, OBJECT, SCREEN, method);
    DBusMessageIter args, options;
    dbus_message_iter_init_append(message, &args);
    if (session) dbus_message_iter_append_basic(&args, DBUS_TYPE_OBJECT_PATH, &session);
    if (!strcmp(method, "Start")) {
        const char *parent = "";
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &parent);
    }
    dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &options);
    if (!session) {
        const char *name = "epass_screen";
        option(&options, "session_handle_token", DBUS_TYPE_STRING, &name);
    }
    if (type) {
        unsigned cursor = 2;
        option(&options, "types", DBUS_TYPE_UINT32, &type);
        option(&options, "cursor_mode", DBUS_TYPE_UINT32, &cursor);
    }
    dbus_message_iter_close_container(&args, &options);
    DBusError err = DBUS_ERROR_INIT;
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, message, 30000, &err);
    dbus_message_unref(message);
    if (!reply) {
        fprintf(stderr, "%s: %s\n", method, err.message);
        dbus_error_free(&err);
        return NULL;
    }
    if (!response) return reply;
    const char *path;
    DBusMessage *result = NULL;
    if (!dbus_message_get_args(reply, NULL, DBUS_TYPE_OBJECT_PATH, &path, DBUS_TYPE_INVALID))
        goto done;
    while (!stopping() && heartbeat() && dbus_connection_read_write(bus, 100)) {
        DBusMessage *signal;
        while ((signal = dbus_connection_pop_message(bus))) {
            if (dbus_message_is_signal(signal, "org.freedesktop.portal.Request", "Response") &&
                dbus_message_has_path(signal, path)) {
                DBusMessageIter it;
                unsigned code = 2;
                if (dbus_message_iter_init(signal, &it) && dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32)
                    dbus_message_iter_get_basic(&it, &code);
                if (!code) result = signal;
                else { fprintf(stderr, "%s: 共享取消或失败 (%u)\n", method, code); dbus_message_unref(signal); }
                goto done;
            }
            dbus_message_unref(signal);
        }
    }
done:
    dbus_message_unref(reply);
    return result;
}

static bool field(DBusMessage *reply, const char *key, DBusMessageIter *value)
{
    DBusMessageIter args, entries;
    if (!dbus_message_iter_init(reply, &args) || !dbus_message_iter_next(&args) ||
        dbus_message_iter_get_arg_type(&args) != DBUS_TYPE_ARRAY) return false;
    dbus_message_iter_recurse(&args, &entries);
    while (dbus_message_iter_get_arg_type(&entries) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry;
        const char *name;
        dbus_message_iter_recurse(&entries, &entry);
        dbus_message_iter_get_basic(&entry, &name);
        if (!strcmp(name, key) && dbus_message_iter_next(&entry)) {
            dbus_message_iter_recurse(&entry, value);
            return true;
        }
        dbus_message_iter_next(&entries);
    }
    return false;
}

static int kde(FILE *snapshot, bool before, bool landscape)
{
    rewind(snapshot);
    pid_t pid = fork();
    if (!pid) {
        if (dup2(fileno(snapshot), before ? STDOUT_FILENO : STDIN_FILENO) < 0) _exit(1);
        char script[sizeof(kde_script)+1] = {0};
        memcpy(script, kde_script, sizeof(kde_script));
        execl("/bin/sh", "sh", "-c", script, "epass-kde-mode", before ? "snapshot" : landscape ? "1280" : "720",
              landscape ? "720" : "1280", (char *)NULL);
        _exit(127);
    }
    int status;
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return -1;
    return WIFEXITED(status) && WEXITSTATUS(status)==0 ? 0 : -1;
}

void notify_encoder(const char *body)
{
    DBusConnection *conn = bus ? bus : dbus_bus_get_private(DBUS_BUS_SESSION, NULL);
    if (!conn) return;
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    DBusMessage *msg = dbus_message_new_method_call("org.freedesktop.Notifications",
        "/org/freedesktop/Notifications", "org.freedesktop.Notifications", "Notify");
    if (msg) {
        const char *app = "ePass", *icon = "video-display", *title = "ePass 副屏";
        uint32_t id = 0;
        int32_t timeout = 4000;
        DBusMessageIter args, array;
        dbus_message_set_no_reply(msg, TRUE);
        dbus_message_iter_init_append(msg, &args);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &app);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &id);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &icon);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &title);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &body);
        dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "s", &array);
        dbus_message_iter_close_container(&args, &array);
        dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "{sv}", &array);
        dbus_message_iter_close_container(&args, &array);
        dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &timeout);
        dbus_connection_send(conn, msg, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(msg);
    }
    if (!bus) { dbus_connection_close(conn); dbus_connection_unref(conn); }
}

int open_remote(void)
{
    DBusMessage *reply = call("OpenPipeWireRemote", active_session, 0, false);
    if (!reply) return -1;
    int fd = -1;
    if (dbus_message_get_args(reply, NULL, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID) &&
        fcntl(fd, F_SETFD, 0) < 0) {
        close(fd);
        fd = -1;
    }
    dbus_message_unref(reply);
    return fd;
}

int open_portal(bool virtual_screen, bool landscape, uint32_t *node, bool *kwin_virtual)
{
    DBusError error = DBUS_ERROR_INIT;
    bus = dbus_bus_get_private(DBUS_BUS_SESSION, &error);
    if (!bus) {
        fprintf(stderr, "桌面会话: %s\n", error.message);
        dbus_error_free(&error);
        return -1;
    }
    dbus_connection_set_exit_on_disconnect(bus, FALSE);
    dbus_bus_add_match(bus, "type='signal',sender='" SERVICE "',interface='org.freedesktop.portal.Request',member='Response'", &error);
    if (dbus_error_is_set(&error)) { dbus_error_free(&error); return -1; }
    int fd = -1;
    DBusMessage *reply = call("CreateSession", NULL, 0, true);
    DBusMessageIter value, array, item;
    char *session = NULL;
    FILE *snapshot = NULL;
    if (!reply || !field(reply, "session_handle", &value)) goto done;
    const char *name;
    dbus_message_iter_get_basic(&value, &name);
    session = strdup(name);
    dbus_bus_add_match(bus, "type='signal',sender='" SERVICE "',interface='org.freedesktop.portal.Session',member='Closed'", NULL);
    dbus_message_unref(reply);
    reply = call("SelectSources", session, virtual_screen ? 4 : 1, true);
    if (!reply) goto done;
    if (virtual_screen && dbus_bus_name_has_owner(bus, "org.kde.KWin", NULL)) {
        snapshot = tmpfile();
        if (!snapshot || kde(snapshot, true, landscape)) goto done;
    }
    dbus_message_unref(reply);
    reply = call("Start", session, 0, true);
    if (!reply || !field(reply, "streams", &value)) goto done;
    dbus_message_iter_recurse(&value, &array);
    if (dbus_message_iter_get_arg_type(&array) != DBUS_TYPE_STRUCT) goto done;
    dbus_message_iter_recurse(&array, &item);
    dbus_message_iter_get_basic(&item, node);
    dbus_message_unref(reply);
    reply = NULL;
    active_session = session;
    fd = open_remote();
    if (fd >= 0 && snapshot && kde(snapshot, false, landscape)) {
        close(fd);
        fd = -1;
    }
    *kwin_virtual = snapshot != NULL && fd >= 0;
done:
    if (snapshot) fclose(snapshot);
    if (reply) dbus_message_unref(reply);
    if (fd < 0) { active_session = NULL; free(session); }
    return fd;
}

bool portal_closed(void)
{
    if (!active_session) return false;
    if (!dbus_connection_read_write(bus, 0)) return true;
    DBusMessage *msg;
    while ((msg = dbus_connection_pop_message(bus))) {
        bool closed = dbus_message_is_signal(msg, "org.freedesktop.portal.Session", "Closed") &&
                      dbus_message_has_path(msg, active_session);
        dbus_message_unref(msg);
        if (closed) return true;
    }
    return false;
}

void close_portal(void)
{
    free(active_session);
    if (bus) { dbus_connection_close(bus); dbus_connection_unref(bus); }
}
