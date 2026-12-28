// SPDX-License-Identifier: GPL-2.0-only OR MIT
// SPDX-FileCopyrightText: Copyright (C) 2010 Julien Ammous
// SPDX-FileCopyrightText: Copyright (C) 2010 Florian Forster
// SPDX-FileCopyrightText: Copyright (C) 2016 Ruben Kerkhof
// SPDX-FileCopyrightText: Copyright (C) 2022-2024 Manuel Sanmartín
// SPDX-FileContributor: Julien Ammous
// SPDX-FileContributor: Florian Forster <octo at collectd.org>
// SPDX-FileContributor: Ruben Kerkhof <ruben at rubenkerkhof.com>
// SPDX-FileContributor: Manuel Sanmartín <manuel.luis at gmail.com>

#include "plugin.h"
#include "libutils/common.h"
#include "utils.h"

/* Include the Lua API header files. */
#include <lauxlib.h>
#include <lua.h>
#include <lualib.h>

#include "lmetric.h"
#include "lmetricfamily.h"
#include "lnotification.h"

#include <pthread.h>
#include <stdatomic.h>

typedef enum {
    LUA_CB_INIT,
    LUA_CB_READ,
    LUA_CB_WRITE,
    LUA_CB_SHUTDOWN,
    LUA_CB_CONFIG,
    LUA_CB_NOTIFICATION,
} clua_cb_type_t;

struct clua_script_s;
typedef struct clua_script_s clua_script_t;

struct clua_cb_data_s;
typedef struct clua_cb_data_s clua_cb_data_t;

struct clua_cb_data_s {
    lua_State *lua_state;
    int callback_id;
    int data_id;
    int thread_id;
    char *name;
    char *plugin_name;
    char *source;
    int line;
    clua_script_t *script;
    /* Unregistered while the list was being walked: freed after the walk. */
    bool removed;
    clua_cb_data_t *next;
};

struct clua_script_s {
    lua_State *lua_state;
    pthread_mutex_t lock;
    clua_cb_data_t *init_callbacks;
    clua_cb_data_t *shutdown_callbacks;
    clua_cb_data_t *config_callbacks;
    /* The lists of callbacks are being walked: entries cannot be freed. */
    int walking;
    clua_script_t *next;
};

typedef int (*clua_push_arg_t)(lua_State *L, const void *arg);
typedef struct {
    clua_cb_data_t *cb;
    clua_push_arg_t push;
    const void *arg;
    bool isnumber;
    lua_Integer ret;
} clua_call_t;

static char base_path[PATH_MAX];

static clua_script_t *scripts;

static config_item_t *config_block;
static atomic_bool clua_in_config;

static clua_script_t *clua_get_context(lua_State *L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, "ncollectd:context");
    clua_script_t *script = lua_touserdata(L, -1);
    lua_pop(L, 1);
    return script;
}

static void clua_cb_data_free(clua_cb_data_t *cb)
{
    if (cb == NULL)
        return;

    if ((cb->script != NULL) && (cb->script->lua_state != NULL)) {
        lua_State *L = cb->script->lua_state;
        luaL_unref(L, LUA_REGISTRYINDEX, cb->callback_id);
        luaL_unref(L, LUA_REGISTRYINDEX, cb->data_id);
        luaL_unref(L, LUA_REGISTRYINDEX, cb->thread_id);
    }

    free(cb->name);
    free(cb->plugin_name);
    free(cb->source);
    free(cb);
}

static void clua_cb_data_list_free(clua_cb_data_t *cb)
{
    while(cb != NULL) {
        clua_cb_data_t *next = cb->next;
        clua_cb_data_free(cb);
        cb = next;
    }
}

/* Free the callbacks that were unregistered while the list was walked. */
static void clua_cb_data_list_sweep(clua_cb_data_t **head)
{
    clua_cb_data_t *prev = NULL;
    clua_cb_data_t *cb = *head;
    while (cb != NULL) {
        clua_cb_data_t *next = cb->next;
        if (cb->removed) {
            if (prev == NULL)
                *head = next;
            else
                prev->next = next;
            clua_cb_data_free(cb);
        } else {
            prev = cb;
        }
        cb = next;
    }
}

static void clua_script_walk_begin(clua_script_t *script)
{
    script->walking++;
}

static void clua_script_walk_end(clua_script_t *script)
{
    script->walking--;
    if (script->walking > 0)
        return;

    clua_cb_data_list_sweep(&script->init_callbacks);
    clua_cb_data_list_sweep(&script->shutdown_callbacks);
    clua_cb_data_list_sweep(&script->config_callbacks);
}

static int clua_store_callback(lua_State *L, int idx)
{
    lua_pushvalue(L, idx);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

static int clua_store_thread(lua_State *L, int idx)
{
    if (!lua_isthread(L, idx))
        return LUA_NOREF;

    lua_pushvalue(L, idx);
    return luaL_ref(L, LUA_REGISTRYINDEX);
}

static int clua_call_protected(lua_State *L)
{
    clua_call_t *call = lua_touserdata(L, 1);
    lua_settop(L, 0);

    lua_rawgeti(L, LUA_REGISTRYINDEX, call->cb->callback_id);
    if (!lua_isfunction(L, -1))
        return luaL_error(L, "the callback is not a function");

    int argc = 0;

    if (call->push != NULL) {
        if (call->push(L, call->arg) != 0)
            return luaL_error(L, "unable to convert the callback argument");
        argc++;
    }

    if (call->cb->data_id >= 0) {
        lua_rawgeti(L, LUA_REGISTRYINDEX, call->cb->data_id);
        argc++;
    }

    lua_call(L, argc, 1);

    call->isnumber = lua_isnumber(L, -1);
    if (call->isnumber)
        call->ret = lua_tointeger(L, -1);

    return 0;
}

static int clua_cb_invoke_unlocked(clua_cb_data_t *cb, const char *type, clua_push_arg_t push,
                                   const void *arg)
{
    lua_State *L = cb->lua_state;

    int top = lua_gettop(L);
    clua_call_t call = { .cb = cb, .push = push, .arg = arg };

    /* The arguments are converted inside the protected call, so errors raised
     * by the Lua API (i.e. memory errors) do not end in the panic function. */
#if LUA_VERSION_NUM < 502
    int status = lua_cpcall(L, clua_call_protected, &call);
#else
    lua_pushcfunction(L, clua_call_protected);
    lua_pushlightuserdata(L, &call);
    int status = lua_pcall(L, 1, 0, 0);
#endif
    if (status != 0) {
        const char *errmsg = lua_tostring(L, -1);
        PLUGIN_ERROR("Calling the %s callback defined at '%s':%d failed: %s", type,
                     cb->source, cb->line, errmsg == NULL ? "unknown error" : errmsg);
        status = -1;
    } else if (!call.isnumber) {
        PLUGIN_ERROR("The %s callback defined at '%s':%d did not return a numeric status.",
                     type, cb->source, cb->line);
        status = -1;
    } else {
        status = (int)call.ret;
    }

    lua_settop(L, top);

    return status;
}

static int clua_cb_invoke(clua_cb_data_t *cb, const char *type, clua_push_arg_t push,
                          const void *arg)
{
    clua_script_t *script = cb->script;

    pthread_mutex_lock(&script->lock);
    int status = clua_cb_invoke_unlocked(cb, type, push, arg);
    pthread_mutex_unlock(&script->lock);

    return status;
}

static int clua_push_config_item(lua_State *L, const void *arg)
{
    return luac_push_config_item(L, arg);
}

static int clua_push_metric_family(lua_State *L, const void *arg)
{
    return luac_push_metric_family(L, arg);
}

static int clua_push_notification(lua_State *L, const void *arg)
{
    return luac_push_notification(L, arg);
}

static int clua_cb_config(clua_cb_data_t *cb, const config_item_t *ci)
{
    return clua_cb_invoke_unlocked(cb, "config", clua_push_config_item, ci);
}

static int clua_cb_call(clua_cb_data_t *cb, const char *type)
{
    return clua_cb_invoke_unlocked(cb, type, NULL, NULL);
}

static int clua_read(user_data_t *ud)
{
    return clua_cb_invoke(ud->data, "read", NULL, NULL);
}

static int clua_write(metric_family_t const *fam, user_data_t *ud)
{
    return clua_cb_invoke(ud->data, "write", clua_push_metric_family, fam);
}

static int clua_notification(const notification_t *notify, user_data_t *ud)
{
    return clua_cb_invoke(ud->data, "notification", clua_push_notification, notify);
}

static int clua_cb_log(lua_State *L, int level)
{
    const char *msg = luaL_checkstring(L, 1);

    lua_Debug ar = {0};

    if ((lua_getstack(L, 1, &ar) != 0) && (lua_getinfo(L, "nSl", &ar) != 0))
        plugin_log(level, ar.short_src, ar.currentline, ar.name == NULL ? "?" : ar.name,
                   "%s", msg);
    else
        plugin_log(level, "lua", 0, "?", "%s", msg);

    return 0;
}

static int clua_cb_log_debug(lua_State *L)
{
    return clua_cb_log(L, LOG_DEBUG);
}

static int clua_cb_log_error(lua_State *L)
{
    return clua_cb_log(L, LOG_ERR);
}

static int clua_cb_log_info(lua_State *L)
{
    return clua_cb_log(L, LOG_INFO);
}

static int clua_cb_log_notice(lua_State *L)
{
    return clua_cb_log(L, LOG_NOTICE);
}

static int clua_cb_log_warning(lua_State *L)
{
    return clua_cb_log(L, LOG_WARNING);
}

static void clua_cb_free(void *data)
{
    clua_cb_data_t *cb = data;
    if (cb == NULL)
        return;

    if (cb->script != NULL) {
        pthread_mutex_lock(&cb->script->lock);
        clua_cb_data_free(cb);
        pthread_mutex_unlock(&cb->script->lock);
    } else {
        clua_cb_data_free(cb);
    }
}

static int clua_cb_register_generic(lua_State *L, clua_cb_type_t type)
{
    clua_script_t *script = clua_get_context(L);
    if (script == NULL)
        return luaL_error(L, "Missing script context.");

    if (((type == LUA_CB_WRITE) || (type == LUA_CB_NOTIFICATION)) &&
        !atomic_load(&clua_in_config)) {
        return luaL_error(L, "register_%s can only be called during configuration.",
                          type == LUA_CB_WRITE ? "write" : "notification");
    }

    int data_id = LUA_NOREF;
    int callback_id = LUA_NOREF;
    int thread_id = LUA_NOREF;
    cdtime_t interval = 0;
    const char *lname = NULL;

    int nargs = lua_gettop(L);
    if (nargs < 1)
        return luaL_error(L, "A callback function is required.");

    if (type == LUA_CB_READ) {
        if ((nargs > 1) && !lua_isnil(L, 2))
            interval = luac_checkcdtime(L, 2);
        if ((nargs > 3) && !lua_isnil(L, 4))
            lname = luaL_checkstring(L, 4);
    } else {
        if ((nargs > 2) && !lua_isnil(L, 3))
            lname = luaL_checkstring(L, 3);
    }

    if (!lua_isfunction(L, 1) && lua_isstring(L, 1)) {
        const char *fname = lua_tostring(L, 1);
        lua_getglobal(L, fname); // Push function into stack
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 1);
            return luaL_error(L, "Unable to find function '%s'", fname);
        }
        callback_id = clua_store_callback(L, -1);
        lua_pop(L, 1);
    } else {
        luaL_checktype(L, 1, LUA_TFUNCTION);
        callback_id = clua_store_callback(L, 1);
    }

    if (callback_id < 0)
        return luaL_error(L, "%s", "Storing callback function failed");

    lua_Debug ar;
    lua_rawgeti(L, LUA_REGISTRYINDEX, callback_id);
    lua_getinfo(L, ">S", &ar);

    int data_idx = (type == LUA_CB_READ) ? 3 : 2;
    if ((nargs >= data_idx) && !lua_isnil(L, data_idx)) {
        lua_pushvalue(L, data_idx);
        data_id = luaL_ref(L, LUA_REGISTRYINDEX);
        if (data_id < 0) {
            luaL_unref(L, LUA_REGISTRYINDEX, callback_id);
            return luaL_error(L, "%s", "Storing callback data failed");
        }
    }

    lua_State *thread = lua_newthread(L);
    if (thread == NULL) {
        luaL_unref(L, LUA_REGISTRYINDEX, callback_id);
        luaL_unref(L, LUA_REGISTRYINDEX, data_id);
        return luaL_error(L, "%s", "lua_newthread failed");
    }
    thread_id = clua_store_thread(L, -1);
    lua_pop(L, 1);
    if (thread_id < 0) {
        luaL_unref(L, LUA_REGISTRYINDEX, callback_id);
        luaL_unref(L, LUA_REGISTRYINDEX, data_id);
        return luaL_error(L, "%s", "Storing callback thread failed");
    }

    lua_getfield(L, LUA_REGISTRYINDEX, "ncollectd:script_path");
    const char *script_path = lua_tostring(L, -1);

    clua_cb_data_t *cb = calloc(1, sizeof(*cb));
    if (cb == NULL) {
        lua_pop(L, 1);
        luaL_unref(L, LUA_REGISTRYINDEX, callback_id);
        luaL_unref(L, LUA_REGISTRYINDEX, data_id);
        luaL_unref(L, LUA_REGISTRYINDEX, thread_id);
        return luaL_error(L, "%s", "calloc failed");
    }

    cb->lua_state = thread;
    cb->callback_id = callback_id;
    cb->data_id = data_id;
    cb->thread_id = thread_id;
    cb->script = script;
    cb->line = ar.linedefined;

    char full_plugin_name[PATH_MAX];
    if (lname != NULL)
        ssnprintf(full_plugin_name, sizeof(full_plugin_name), "lua/%s/%s", script_path, lname);
    else
        ssnprintf(full_plugin_name, sizeof(full_plugin_name), "lua/%s/%p", script_path, (void *)cb);
    char *plugin_name = full_plugin_name + strlen("lua/");
    lua_pop(L, 1);

    cb->plugin_name = strdup(full_plugin_name);
    if (cb->plugin_name == NULL) {
        clua_cb_data_free(cb);
        return luaL_error(L, "%s", "strdup failed");
    }

    if (lname != NULL) {
        cb->name = strdup(lname);
        if (cb->name == NULL) {
            clua_cb_data_free(cb);
            return luaL_error(L, "%s", "strdup failed");
        }
    }

    cb->source = strdup(ar.short_src);
    if (cb->source == NULL) {
        clua_cb_data_free(cb);
        return luaL_error(L, "%s", "strdup failed");
    }

    switch(type) {
    case LUA_CB_INIT:
        cb->next = cb->script->init_callbacks;
        cb->script->init_callbacks = cb;
        lua_pushstring(L, full_plugin_name);
        return 1;
        break;
    case LUA_CB_READ: {
        pthread_mutex_unlock(&script->lock);
        int status = plugin_register_complex_read("lua", plugin_name, clua_read,
                                                  &(plugin_interval_t){ .interval = interval },
                                                  &(user_data_t){ .data = cb,
                                                                  .free_func = clua_cb_free });
        pthread_mutex_lock(&script->lock);
        if (status != 0)
            return luaL_error(L, "%s", "plugin_register_complex_read failed");
        lua_pushstring(L, full_plugin_name);
        return 1;
    }   break;
    case LUA_CB_WRITE: {
        pthread_mutex_unlock(&script->lock);
        int status = plugin_register_write("lua", plugin_name, clua_write, NULL, 0, 0,
                                           &(user_data_t){ .data = cb, .free_func = clua_cb_free });
        pthread_mutex_lock(&script->lock);
        if (status != 0)
            return luaL_error(L, "%s", "plugin_register_write failed");
        lua_pushstring(L, full_plugin_name);
        return 1;
    }   break;
    case LUA_CB_SHUTDOWN:
        cb->next = cb->script->shutdown_callbacks;
        cb->script->shutdown_callbacks = cb;
        lua_pushstring(L, full_plugin_name);
        return 1;
        break;
    case LUA_CB_CONFIG:
        cb->next = cb->script->config_callbacks;
        cb->script->config_callbacks = cb;
        lua_pushstring(L, full_plugin_name);
        return 1;
        break;
    case LUA_CB_NOTIFICATION: {
        pthread_mutex_unlock(&script->lock);
        int status = plugin_register_notification("lua", plugin_name, clua_notification,
                                            &(user_data_t){ .data = cb, .free_func = clua_cb_free });
        pthread_mutex_lock(&script->lock);
        if (status != 0)
            return luaL_error(L, "plugin_register_notification failed");
        lua_pushstring(L, full_plugin_name);
        return 1;
    }   break;
    }

    clua_cb_data_free(cb);
    return luaL_error(L, "lua_cb_register_generic unsupported type");
}

static int clua_cb_register_read(lua_State *L)
{
    return clua_cb_register_generic(L, LUA_CB_READ);
}

static int clua_cb_register_write(lua_State *L)
{
    return clua_cb_register_generic(L, LUA_CB_WRITE);
}

static int clua_cb_register_init(lua_State *L)
{
    return clua_cb_register_generic(L, LUA_CB_INIT);
}

static int clua_cb_register_shutdown(lua_State *L)
{
    return clua_cb_register_generic(L, LUA_CB_SHUTDOWN);
}

static int clua_cb_register_config(lua_State *L)
{
    return clua_cb_register_generic(L, LUA_CB_CONFIG);
}

static int clua_cb_register_notification(lua_State *L)
{
    return clua_cb_register_generic(L, LUA_CB_NOTIFICATION);
}

static int clua_cb_unregister_generic(lua_State *L, clua_cb_data_t **head)
{
    int nargs = lua_gettop(L);
    if (nargs < 1)
        return luaL_error(L, "A callback name is required.");

    const char *name = luaL_checkstring(L, 1);
    if (name == NULL)
         return luaL_error(L, "Missing callback identifier.");

    clua_cb_data_t *cb = *head;
    clua_cb_data_t *prev = NULL;
    while (cb != NULL) {
        if (!cb->removed && (strcmp(cb->plugin_name, name) == 0))
            break;
        prev = cb;
        cb = cb->next;
    }

    if (cb == NULL)
        return luaL_error(L, "Callback not found.");

    /* A running init, config or shutdown callback can unregister itself or
     * any other callback of the list that is being walked: only mark it, it
     * is unlinked and freed when the walk ends. */
    if (cb->script->walking > 0) {
        cb->removed = true;
        return 0;
    }

    if (prev == NULL)
        *head = cb->next;
    else
        prev->next = cb->next;

    clua_cb_data_free(cb);

    return 0;
}

static int clua_cb_unregister_daemon(lua_State *L, int (*unregister)(const char *),
                                     const char *type)
{
    const char *name = luaL_checkstring(L, 1);

    if (strncmp(name, "lua/", strlen("lua/")) != 0)
        return luaL_error(L, "'%s' is not the identifier of a lua %s callback.", name, type);

    clua_script_t *script = clua_get_context(L);
    if (script == NULL)
        return luaL_error(L, "Missing script context.");

    /* Unregistering a write or notification callback joins its thread, which
     * may be waiting for the lock of this script to run the callback. The Lua
     * state is not used while the lock is released and the name is kept alive
     * by the stack of this thread. */
    pthread_mutex_unlock(&script->lock);
    int status = unregister(name);
    pthread_mutex_lock(&script->lock);

    if (status != 0)
        return luaL_error(L, "Unable to unregister the %s callback '%s'.", type, name);

    return 0;
}

static int clua_cb_unregister_read(lua_State *L)
{
    return clua_cb_unregister_daemon(L, plugin_unregister_read, "read");
}

static int clua_cb_unregister_init(lua_State *L)
{
    clua_script_t *script = clua_get_context(L);
    if (script == NULL)
        return luaL_error(L, "Missing script context.");
    return clua_cb_unregister_generic(L, &script->init_callbacks);
}

static int clua_cb_unregister_write(lua_State *L)
{
    return clua_cb_unregister_daemon(L, plugin_unregister_write, "write");
}

static int clua_cb_unregister_config(lua_State *L)
{
    clua_script_t *script = clua_get_context(L);
    if (script == NULL)
        return luaL_error(L, "Missing script context.");
    return clua_cb_unregister_generic(L, &script->config_callbacks);
}

static int clua_cb_unregister_shutdown(lua_State *L)
{
    clua_script_t *script = clua_get_context(L);
    if (script == NULL)
        return luaL_error(L, "Missing script context.");
    return clua_cb_unregister_generic(L, &script->shutdown_callbacks);
}

static int clua_cb_unregister_notification(lua_State *L)
{
    return clua_cb_unregister_daemon(L, plugin_unregister_notification, "notification");
}

static const luaL_Reg ncollectdlib[] = {
    { "debug",                   clua_cb_log_debug               },
    { "error",                   clua_cb_log_error               },
    { "info",                    clua_cb_log_info                },
    { "notice",                  clua_cb_log_notice              },
    { "warning",                 clua_cb_log_warning             },
    { "register_read",           clua_cb_register_read           },
    { "register_init",           clua_cb_register_init           },
    { "register_write",          clua_cb_register_write          },
    { "register_config",         clua_cb_register_config         },
    { "register_shutdown",       clua_cb_register_shutdown       },
    { "register_notification",   clua_cb_register_notification   },
    { "unregister_read",         clua_cb_unregister_read         },
    { "unregister_init",         clua_cb_unregister_init         },
    { "unregister_write",        clua_cb_unregister_write        },
    { "unregister_config",       clua_cb_unregister_config       },
    { "unregister_shutdown",     clua_cb_unregister_shutdown     },
    { "unregister_notification", clua_cb_unregister_notification },
    { NULL,                      NULL                            }
};

static int open_ncollectd(lua_State *L)
{
#if LUA_VERSION_NUM < 502
    luaL_register(L, "ncollectd", ncollectdlib);
#else
    luaL_newlib(L, ncollectdlib);
#endif

    register_metric_unknown_double(L);
    lua_setfield(L, -2, "MetricUnknownDouble");

    register_metric_unknown_interger(L);
    lua_setfield(L, -2, "MetricUnknownInteger");

    register_metric_gauge_double(L);
    lua_setfield(L, -2, "MetricGaugeDouble");

    register_metric_gauge_interger(L);
    lua_setfield(L, -2, "MetricGaugeInteger");

    register_metric_counter_double(L);
    lua_setfield(L, -2, "MetricCounterDouble");

    register_metric_counter_interger(L);
    lua_setfield(L, -2, "MetricCounterInteger");

    register_metric_info(L);
    lua_setfield(L, -2, "MetricInfo");

    register_metric_state_set(L);
    lua_setfield(L, -2, "MetricStateSet");

    register_metric_summary(L);
    lua_setfield(L, -2, "MetricSummary");

    register_metric_histogram(L);
    lua_setfield(L, -2, "MetricHistogram");

    register_metric_gauge_histogram(L);
    lua_setfield(L, -2, "MetricGaugeHistogram");

    register_metric_family(L);
    lua_setfield(L, -2, "MetricFamily");

    register_notification(L);
    lua_setfield(L, -2, "Notification");

    lua_pushinteger(L, LOG_ERR);
    lua_setfield(L, -2, "LOG_ERR");

    lua_pushinteger(L, LOG_WARNING);
    lua_setfield(L, -2, "LOG_WARNING");

    lua_pushinteger(L, LOG_NOTICE);
    lua_setfield(L, -2, "LOG_NOTICE");

    lua_pushinteger(L, LOG_INFO);
    lua_setfield(L, -2, "LOG_INFO");

    lua_pushinteger(L, LOG_DEBUG);
    lua_setfield(L, -2, "LOG_DEBUG");

    lua_pushstring(L, "METRIC_UNKNOWN");
    lua_pushinteger(L, METRIC_TYPE_UNKNOWN);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_GAUGE");
    lua_pushinteger(L, METRIC_TYPE_GAUGE);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_COUNTER");
    lua_pushinteger(L, METRIC_TYPE_COUNTER);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_STATE_SET");
    lua_pushinteger(L, METRIC_TYPE_STATE_SET);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_INFO");
    lua_pushinteger(L, METRIC_TYPE_INFO);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_SUMMARY");
    lua_pushinteger(L, METRIC_TYPE_SUMMARY);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_HISTOGRAM");
    lua_pushinteger(L, METRIC_TYPE_HISTOGRAM);
    lua_settable(L, -3);

    lua_pushstring(L, "METRIC_GAUGE_HISTOGRAM");
    lua_pushinteger(L, METRIC_TYPE_GAUGE_HISTOGRAM);
    lua_settable(L, -3);

    lua_pushstring(L, "NOTIF_FAILURE");
    lua_pushinteger(L, NOTIF_FAILURE);
    lua_settable(L, -3);

    lua_pushstring(L, "NOTIF_WARNING");
    lua_pushinteger(L, NOTIF_WARNING);
    lua_settable(L, -3);

    lua_pushstring(L, "NOTIF_OKAY");
    lua_pushinteger(L, NOTIF_OKAY);
    lua_settable(L, -3);

    return 1;
}

static void clua_script_free(clua_script_t *script)
{
    if (script == NULL)
        return;

    if (script->lua_state != NULL) {
        clua_cb_data_list_free(script->init_callbacks);
        clua_cb_data_list_free(script->shutdown_callbacks);
        clua_cb_data_list_free(script->config_callbacks);

        lua_close(script->lua_state);
        script->lua_state = NULL;
    }

    pthread_mutex_destroy(&script->lock);

    free(script);
}

static int clua_script_init(clua_script_t *script)
{
    /* initialize the lua context */
    script->lua_state = luaL_newstate();
    if (script->lua_state == NULL) {
        PLUGIN_ERROR("luaL_newstate() failed.");
        return -1;
    }

    /* Open up all the standard Lua libraries. */
    luaL_openlibs(script->lua_state);

    /* Load the 'ncollectd' library */
#if LUA_VERSION_NUM < 502
    lua_pushcfunction(script->lua_state, open_ncollectd);
    lua_pushstring(script->lua_state, "ncollectd");
    lua_call(script->lua_state, 1, 0);
#else
    luaL_requiref(script->lua_state, "ncollectd", open_ncollectd, 1);
    lua_pop(script->lua_state, 1);
#endif

    /* Prepend BasePath to package.path */
    if (base_path[0] != '\0') {
        lua_getglobal(script->lua_state, "package");
        lua_getfield(script->lua_state, -1, "path");

        const char *cur_path = lua_tostring(script->lua_state, -1);
        char *new_path = ssnprintf_alloc("%s/?.lua;%s", base_path,
                                         cur_path == NULL ? "" : cur_path);
        if (new_path == NULL) {
            PLUGIN_ERROR("ssnprintf_alloc failed.");
            lua_pop(script->lua_state, 2);
            return -1;
        }

        lua_pop(script->lua_state, 1);
        lua_pushstring(script->lua_state, new_path);

        free(new_path);

        lua_setfield(script->lua_state, -2, "path");
        lua_pop(script->lua_state, 1);
    }

    return 0;
}

static int clua_script_load(const char *script_path)
{
    clua_script_t *script = calloc(1, sizeof(*script));
    if (script == NULL) {
        PLUGIN_ERROR("malloc failed.");
        return -1;
    }

    pthread_mutex_init(&script->lock, NULL);

    int status = clua_script_init(script);
    if (status != 0) {
        clua_script_free(script);
        return status;
    }

    status = luaL_loadfile(script->lua_state, script_path);
    if (status != 0) {
        PLUGIN_ERROR("luaL_loadfile failed: %s", lua_tostring(script->lua_state, -1));
        lua_pop(script->lua_state, 1);
        clua_script_free(script);
        return -1;
    }

    lua_pushstring(script->lua_state, script_path);
    lua_setfield(script->lua_state, LUA_REGISTRYINDEX, "ncollectd:script_path");
    lua_pushlightuserdata(script->lua_state, script);
    lua_setfield(script->lua_state, LUA_REGISTRYINDEX, "ncollectd:context");

    /* Write and notification callbacks registered by the script can be
     * called from other threads while the script is still running. */
    pthread_mutex_lock(&script->lock);

    status = lua_pcall(script->lua_state, /* nargs = */ 0, /* nresults = */ 0, /* errfunc  = */ 0);
    if (status != 0) {
        const char *errmsg = lua_tostring(script->lua_state, -1);
        if (errmsg == NULL)
            PLUGIN_ERROR("lua_pcall failed with status %i. "
                         "In addition, no error message could be retrieved from the stack.",
                         status);
        else
            PLUGIN_ERROR("Executing script '%s' failed: %s", script_path, errmsg);
        lua_pop(script->lua_state, 1);
    }

    pthread_mutex_unlock(&script->lock);

    /* Append this script to the global list of scripts. */
    if (scripts) {
        clua_script_t *last = scripts;
        while (last->next)
            last = last->next;

        last->next = script;
    } else {
        scripts = script;
    }

    if (status != 0)
        return -1;

    return 0;
}

static int clua_config_base_path(const config_item_t *ci)
{
    int status = cf_util_get_string_buffer(ci, base_path, sizeof(base_path));
    if (status != 0)
        return status;

    size_t len = strlen(base_path);
    while ((len > 0) && (base_path[len - 1] == '/')) {
        len--;
        base_path[len] = '\0';
    }

    PLUGIN_DEBUG("base_path = '%s';", base_path);

    return 0;
}

static int clua_config_load_plugin(const config_item_t *ci)
{
    char rel_path[PATH_MAX];

    int status = cf_util_get_string_buffer(ci, rel_path, sizeof(rel_path));
    if (status != 0)
        return status;

    char abs_path[PATH_MAX];

    if (base_path[0] == '\0')
        sstrncpy(abs_path, rel_path, sizeof(abs_path));
    else
        ssnprintf(abs_path, sizeof(abs_path), "%s/%s", base_path, rel_path);

    PLUGIN_DEBUG("abs_path = '%s';", abs_path);

    status = clua_script_load(abs_path);
    if (status != 0)
        return status;

    PLUGIN_INFO("File '%s' loaded successfully", abs_path);

    return 0;
}

static int clua_config_plugin(const config_item_t *ci)
{
    if ((ci->values_num != 1) || (ci->values[0].type != CONFIG_TYPE_STRING)) {
        PLUGIN_ERROR("The '%s' option in %s:%d requires exactly one string argument.",
                     ci->key, cf_get_file(ci), cf_get_lineno(ci));
        return -1;
    }

    if (ci->children_num == 0)
        return 0;

    config_item_t *ci_copy = config_clone(ci);
    if (ci_copy == NULL) {
        PLUGIN_ERROR("config_clone failed.");
        return -1;
    }

    if (config_block == NULL) {
        config_block = calloc(1, sizeof(*config_block));
        if (config_block == NULL) {
            config_free(ci_copy);
            PLUGIN_ERROR("calloc failed.");
            return -1;
        }
    }

    config_item_t *tmp = realloc(config_block->children,
                                 (config_block->children_num + 1) * sizeof(*tmp));
    if (tmp == NULL) {
        PLUGIN_ERROR("realloc failed.");
        config_free(ci_copy);
        return -1;
    }
    config_block->children = tmp;
    config_block->children[config_block->children_num] = *ci_copy;
    config_block->children_num++;

    free(ci_copy);

    return 0;
}

static int clua_config(config_item_t *ci)
{
    int status = 0;

    atomic_store(&clua_in_config, true);

    for (int i = 0; i < ci->children_num; i++) {
        config_item_t *child = ci->children + i;

        if (strcasecmp("base-path", child->key) == 0) {
            status = clua_config_base_path(child);
        } else if (strcasecmp("load-plugin", child->key) == 0) {
            status = clua_config_load_plugin(child);
        } else if (strcasecmp("plugin", child->key) == 0) {
            status = clua_config_plugin(child);
        } else {
            PLUGIN_ERROR("Option '%s' in %s:%d is not allowed.",
                          child->key, cf_get_file(child), cf_get_lineno(child));
            status = -1;
        }

        if (status != 0) {
            atomic_store(&clua_in_config, false);
            return -1;
        }
    }

    atomic_store(&clua_in_config, false);
    return 0;
}

static int clua_init(void)
{
    int ret = 0;
    clua_script_t *script = scripts;

    while (script != NULL) {
        clua_script_t *next = script->next;

        clua_cb_data_t *cb = NULL;

        pthread_mutex_lock(&script->lock);

        /* The callbacks can unregister themselves or other callbacks:
         * nothing is freed until the walk ends. */
        clua_script_walk_begin(script);

        if (config_block != NULL) {
            cb = script->config_callbacks;
            while (cb != NULL) {
                for (int i = 0; (i < config_block->children_num) && !cb->removed; i++) {
                    config_item_t *child = config_block->children + i;
                    if (cb->name != NULL) {
                        if (strcmp(cb->name, child->values[0].value.string) == 0) {
                            if (clua_cb_config(cb, child) != 0)
                                ret = -1;
                        }
                    }
                }
                cb = cb->next;
            }
        }

        cb = script->init_callbacks;
        while (cb != NULL) {
            if (!cb->removed) {
                if (clua_cb_call(cb, "init") != 0)
                    ret = -1;
            }
            cb = cb->next;
        }

        clua_script_walk_end(script);
        pthread_mutex_unlock(&script->lock);

        script = next;
    }

    return ret;
}

static int clua_shutdown(void)
{
    int ret = 0;
    clua_script_t *script = scripts;

    while (script != NULL) {
        clua_script_t *next = script->next;
        pthread_mutex_lock(&script->lock);
        clua_script_walk_begin(script);
        clua_cb_data_t *cb = script->shutdown_callbacks;
        while (cb != NULL) {
            if (!cb->removed) {
                if (clua_cb_call(cb, "shutdown") != 0)
                    ret = -1;
                break;
            }
            cb = cb->next;
        }
        clua_script_walk_end(script);
        pthread_mutex_unlock(&script->lock);
        clua_script_free(script);
        script = next;
    }
    scripts = NULL;

    if (config_block != NULL) {
        config_free(config_block);
        config_block = NULL;
    }

    return ret;
}

void module_register(void)
{
    plugin_register_config("lua", clua_config);
    plugin_register_init("lua", clua_init);
    plugin_register_shutdown("lua", clua_shutdown);
}
