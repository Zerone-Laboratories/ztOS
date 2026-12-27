// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * org.freedesktop.impl.portal.FileChooser: "open a file", "save as", "choose a
 * folder" for every app that asks the desktop portal, by running
 * "ztfiles --pick". Started by D-Bus when it is needed; gone two minutes after.
 */
#ifndef ZTFILES_PORTAL_H
#define ZTFILES_PORTAL_H

#include <gio/gio.h>
#include <glib/gstdio.h>

static const char PORTAL_XML[] =
	"<node><interface name='org.freedesktop.impl.portal.FileChooser'>"
	"<method name='OpenFile'><arg type='o' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='s' direction='in'/><arg type='a{sv}' direction='in'/><arg type='u' direction='out'/><arg type='a{sv}' direction='out'/></method>"
	"<method name='SaveFile'><arg type='o' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='s' direction='in'/><arg type='a{sv}' direction='in'/><arg type='u' direction='out'/><arg type='a{sv}' direction='out'/></method>"
	"<method name='SaveFiles'><arg type='o' direction='in'/><arg type='s' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='s' direction='in'/><arg type='a{sv}' direction='in'/><arg type='u' direction='out'/><arg type='a{sv}' direction='out'/></method>"
	"</interface>"
	"<interface name='org.freedesktop.impl.portal.Request'><method name='Close'/></interface></node>";

struct portal_ask {
	GDBusMethodInvocation *call;
	GSubprocess *picker;
	GVariant *names;	/* SaveFiles: what the files are to be called */
	char *out;
	guint request;
};
static GMainLoop *portal_loop;
static guint portal_idle;
static int portal_open;

static gboolean portal_quit(gpointer data) {
	(void)data;
	portal_idle = 0;
	if (!portal_open) g_main_loop_quit(portal_loop);
	return G_SOURCE_REMOVE;
}

static void portal_rest(void) {
	if (portal_idle) g_source_remove(portal_idle);
	portal_idle = portal_open ? 0 : g_timeout_add_seconds(120, portal_quit, NULL);
}

static void portal_answered(GObject *source, GAsyncResult *result, gpointer data) {
	struct portal_ask *ask = data;
	g_subprocess_wait_finish(G_SUBPROCESS(source), result, NULL);
	char *text = NULL;
	gsize len = 0;
	GVariantBuilder uris, results;
	g_variant_builder_init(&uris, G_VARIANT_TYPE("as"));
	g_variant_builder_init(&results, G_VARIANT_TYPE("a{sv}"));
	int n = 0;
	if (g_file_get_contents(ask->out, &text, &len, NULL)) {
		for (const char *p = text; p < text + len; p += strlen(p) + 1) {
			if (p[0] != '/') continue;
			if (ask->names) {	/* a folder was chosen: each name in it, never over a file */
				GVariantIter it;
				GVariant *name;
				g_variant_iter_init(&it, ask->names);
				while ((name = g_variant_iter_next_value(&it))) {
					char path[FO_PATH];
					const char *base = fo_base(g_variant_get_bytestring(name));
					if (fo_name_ok(base) && fo_free_name(p, base, 1, path, NULL)) {
						char *uri = g_filename_to_uri(path, NULL, NULL);
						if (uri) { g_variant_builder_add(&uris, "s", uri); n++; }
						g_free(uri);
					}
					g_variant_unref(name);
				}
				break;
			}
			char *uri = g_filename_to_uri(p, NULL, NULL);
			if (uri) { g_variant_builder_add(&uris, "s", uri); n++; }
			g_free(uri);
		}
	}
	g_free(text);
	g_variant_builder_add(&results, "{sv}", "uris", g_variant_builder_end(&uris));
	if (n) g_variant_builder_add(&results, "{sv}", "writable", g_variant_new_boolean(TRUE));
	if (ask->request) g_dbus_connection_unregister_object(g_dbus_method_invocation_get_connection(ask->call), ask->request);
	g_dbus_method_invocation_return_value(ask->call, g_variant_new("(ua{sv})", n ? 0u : 1u, &results));
	g_unlink(ask->out);
	g_free(ask->out);
	if (ask->names) g_variant_unref(ask->names);
	g_object_unref(ask->picker);
	g_free(ask);
	portal_open--;
	portal_rest();
}

/* The app gave up asking. */
static void portal_close(GDBusConnection *bus, const gchar *sender, const gchar *path, const gchar *interface,
		const gchar *method, GVariant *args, GDBusMethodInvocation *call, gpointer data) {
	(void)bus; (void)sender; (void)path; (void)interface; (void)method; (void)args;
	struct portal_ask *ask = data;
	g_subprocess_send_signal(ask->picker, SIGTERM);
	g_dbus_method_invocation_return_value(call, NULL);
}

static const char *portal_bytes(GVariant *options, const char *key, GVariant **keep) {
	*keep = g_variant_lookup_value(options, key, G_VARIANT_TYPE_BYTESTRING);
	return *keep ? g_variant_get_bytestring(*keep) : "";
}

static GDBusNodeInfo *portal_info;

static void portal_call(GDBusConnection *bus, const gchar *sender, const gchar *object, const gchar *interface,
		const gchar *method, GVariant *args, GDBusMethodInvocation *call, gpointer data) {
	(void)sender; (void)object; (void)interface; (void)data;
	const char *handle, *app, *parent, *title, *name = "";
	GVariant *options, *folder_v = NULL, *file_v = NULL;
	g_variant_get(args, "(&o&s&s&s@a{sv})", &handle, &app, &parent, &title, &options);
	gboolean multiple = FALSE, directory = FALSE;
	g_variant_lookup(options, "multiple", "b", &multiple);
	g_variant_lookup(options, "directory", "b", &directory);
	g_variant_lookup(options, "current_name", "&s", &name);
	const char *start = portal_bytes(options, "current_folder", &folder_v);
	const char *file = portal_bytes(options, "current_file", &file_v);
	char *file_dir = NULL;
	if (file[0] == '/') {
		if (!name[0]) name = fo_base(file);
		if (!start[0]) start = file_dir = g_path_get_dirname(file);
	}
	/* the filter the app has chosen, or its first: (sa(us)), 0 a glob, 1 a type */
	GString *filter = g_string_new("");
	GVariant *chosen = g_variant_lookup_value(options, "current_filter", G_VARIANT_TYPE("(sa(us))"));
	if (!chosen) {
		GVariant *all = g_variant_lookup_value(options, "filters", G_VARIANT_TYPE("a(sa(us))"));
		if (all && g_variant_n_children(all)) chosen = g_variant_get_child_value(all, 0);
		if (all) g_variant_unref(all);
	}
	if (chosen) {
		GVariant *rules = g_variant_get_child_value(chosen, 1);
		GVariantIter it;
		guint32 kind;
		const char *rule;
		g_variant_iter_init(&it, rules);
		while (g_variant_iter_next(&it, "(u&s)", &kind, &rule)) {
			if (strchr(rule, '|')) continue;
			g_string_append_printf(filter, "%s%c:%s", filter->len ? "|" : "", kind ? 'm' : 'g', rule);
		}
		g_variant_unref(rules);
		g_variant_unref(chosen);
	}
	bool save = !strcmp(method, "SaveFile"), many = !strcmp(method, "SaveFiles");
	struct portal_ask *ask = g_new0(struct portal_ask, 1);
	ask->call = call;
	if (many) ask->names = g_variant_lookup_value(options, "files", G_VARIANT_TYPE("aay"));
	GError *error = NULL;
	int fd = g_file_open_tmp("ztfiles-pick-XXXXXX", &ask->out, &error);
	if (fd >= 0) {
		close(fd);
		ask->picker = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, "ztfiles", "--pick",
			save ? "save" : many || directory ? "folder" : multiple ? "open-multiple" : "open",
			ask->out, title, name, filter->str, start, NULL);
	}
	if (ask->picker) {
		static const GDBusInterfaceVTable closes = { .method_call = portal_close };
		ask->request = g_dbus_connection_register_object(bus, handle,
			g_dbus_node_info_lookup_interface(portal_info, "org.freedesktop.impl.portal.Request"), &closes, ask, NULL, NULL);
		portal_open++;
		portal_rest();
		g_subprocess_wait_async(ask->picker, NULL, portal_answered, ask);
	} else {
		g_dbus_method_invocation_return_gerror(call, error);
		g_clear_error(&error);
		if (ask->out) g_unlink(ask->out);
		g_free(ask->out);
		if (ask->names) g_variant_unref(ask->names);
		g_free(ask);
	}
	g_string_free(filter, TRUE);
	g_free(file_dir);
	if (folder_v) g_variant_unref(folder_v);
	if (file_v) g_variant_unref(file_v);
	g_variant_unref(options);
}

static void portal_bus(GDBusConnection *bus, const gchar *name, gpointer data) {
	(void)name; (void)data;
	static const GDBusInterfaceVTable calls = { .method_call = portal_call };
	g_dbus_connection_register_object(bus, "/org/freedesktop/portal/desktop",
		g_dbus_node_info_lookup_interface(portal_info, "org.freedesktop.impl.portal.FileChooser"), &calls, NULL, NULL, NULL);
}

static void portal_lost(GDBusConnection *bus, const gchar *name, gpointer data) {
	(void)bus; (void)name; (void)data;
	g_main_loop_quit(portal_loop);
}

static int portal_main(void) {
	portal_info = g_dbus_node_info_new_for_xml(PORTAL_XML, NULL);
	portal_loop = g_main_loop_new(NULL, FALSE);
	g_bus_own_name(G_BUS_TYPE_SESSION, "org.freedesktop.impl.portal.desktop.ztos", G_BUS_NAME_OWNER_FLAGS_NONE,
		portal_bus, NULL, portal_lost, NULL, NULL);
	portal_rest();
	g_main_loop_run(portal_loop);
	return 0;
}

#endif
