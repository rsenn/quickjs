#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include <math.h>
/*#include <sys/socket.h>
#include <netinet/in.h>*/
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <limits.h>

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

#include "quickjs-debugger.h"

#ifdef HAVE_QUICKJS_CONFIG_H
#include "quickjs-config.h"
#endif

typedef struct DebuggerSuspendedState {
  uint32_t variable_reference_count;
  JSValue variable_references;
  JSValue variable_pointers;
  const uint8_t* cur_pc;
} DebuggerSuspendedState;

/* a watched own property (data breakpoint). candidates are created by
   dataBreakpointInfo and dropped when the program resumes unless a
   setDataBreakpoints activated them; "last" is the snapshot a change is
   detected against */
typedef struct JSDebuggerWatch {
  uint32_t id;
  JSValue obj;
  JSAtom atom;
  int active;
  int present;
  JSValue last;
  JSValue record;
} JSDebuggerWatch;

static int
js_transport_read_fully(JSDebuggerInfo* info, char* buffer, size_t length) {
  int offset = 0;
  while(offset < length) {
    int received = info->transport_read(info->transport_udata, buffer + offset, length - offset);
    if(received <= 0)
      return 0;
    offset += received;
  }

  return 1;
}

static int
js_transport_write_fully(JSDebuggerInfo* info, const char* buffer, size_t length) {
  int offset = 0;
  while(offset < length) {
    int sent = info->transport_write(info->transport_udata, buffer + offset, length - offset);
    if(sent <= 0)
      return 0;
    offset += sent;
  }

  return 1;
}

static int
js_transport_write_message_newline(JSDebuggerInfo* info, const char* value, size_t len) {
  // length prefix is 8 hex followed by newline = 012345678\n
  // not efficient, but protocol is then human readable.
  // header, value and newline go out in one write: written apart, Nagle's
  // algorithm holds each tail back until the peer's delayed ACK (~40 ms)
  char* message = malloc(9 + len + 2);
  int ret;

  if(!message)
    return 0;

  snprintf(message, 10, "%08x\n", (unsigned)(len + 1));
  memcpy(message + 9, value, len);
  message[9 + len] = '\n';
  ret = js_transport_write_fully(info, message, 9 + len + 1);
  free(message);
  return ret;
}

static int
js_transport_write_value(JSDebuggerInfo* info, JSValue value) {
  JSValue stringified = JS_JSONStringify(info->ctx, value, JS_UNDEFINED, JS_UNDEFINED);
  size_t len;
  const char* str = JS_ToCStringLen(info->ctx, &len, stringified);
  int ret = 0;
  if(len)
    ret = js_transport_write_message_newline(info, str, len);
  // else send error somewhere?
  JS_FreeCString(info->ctx, str);
  JS_FreeValue(info->ctx, stringified);
  JS_FreeValue(info->ctx, value);
  return ret;
}

static JSValue
js_transport_new_envelope(JSDebuggerInfo* info, const char* type) {
  JSValue ret = JS_NewObject(info->ctx);
  JS_SetPropertyStr(info->ctx, ret, "type", JS_NewString(info->ctx, type));
  return ret;
}

static int
js_transport_send_event(JSDebuggerInfo* info, JSValue event) {
  JSValue envelope = js_transport_new_envelope(info, "event");
  JS_SetPropertyStr(info->ctx, envelope, "event", event);
  return js_transport_write_value(info, envelope);
}

static int
js_transport_send_response(JSDebuggerInfo* info, JSValue request, JSValue body) {
  JSContext* ctx = info->ctx;
  JSValue envelope = js_transport_new_envelope(info, "response");
  JS_SetPropertyStr(ctx, envelope, "request_seq", JS_GetPropertyStr(ctx, request, "request_seq"));
  JS_SetPropertyStr(ctx, envelope, "body", body);
  return js_transport_write_value(info, envelope);
}

static JSValue
js_get_scopes(JSContext* ctx, int frame) {
  // for now this is always the same.
  // global, local, closure. may change in the future. can check if closure is empty.

  JSValue scopes = JS_NewArray(ctx);

  int scope_count = 0;

  JSValue local = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, local, "name", JS_NewString(ctx, "Local"));
  JS_SetPropertyStr(ctx, local, "reference", JS_NewInt32(ctx, (frame << 2) + 1));
  JS_SetPropertyStr(ctx, local, "expensive", JS_FALSE);
  JS_SetPropertyUint32(ctx, scopes, scope_count++, local);

  JSValue closure = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, closure, "name", JS_NewString(ctx, "Closure"));
  JS_SetPropertyStr(ctx, closure, "reference", JS_NewInt32(ctx, (frame << 2) + 2));
  JS_SetPropertyStr(ctx, closure, "expensive", JS_FALSE);
  JS_SetPropertyUint32(ctx, scopes, scope_count++, closure);

  JSValue global = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, global, "name", JS_NewString(ctx, "Global"));
  JS_SetPropertyStr(ctx, global, "reference", JS_NewInt32(ctx, (frame << 2) + 0));
  JS_SetPropertyStr(ctx, global, "expensive", JS_TRUE);
  JS_SetPropertyUint32(ctx, scopes, scope_count++, global);

  return scopes;
}

static inline JS_BOOL
JS_IsInteger(JSValueConst v) {
  int tag = JS_VALUE_GET_TAG(v);
  return tag == JS_TAG_INT;
}

static void
js_debugger_get_variable_type(JSContext* ctx, struct DebuggerSuspendedState* state, JSValue var, JSValue var_val) {

  // 0 means not expandible
  uint32_t reference = 0;
  if(JS_IsString(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "string"));
  else if(JS_IsBigInt(ctx, var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "bigint"));
  else if(JS_IsSymbol(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "symbol"));
  else if(JS_IsInteger(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "integer"));
  else if(JS_IsNumber(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "float"));
  else if(JS_IsBool(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "boolean"));
  else if(JS_IsNull(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "null"));
  else if(JS_IsUndefined(var_val))
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "undefined"));
  else if(JS_IsObject(var_val)) {
    JS_SetPropertyStr(ctx, var, "type", JS_NewString(ctx, "object"));

    void* p = JS_VALUE_GET_PTR(var_val);
    // todo: xor the the two dwords to get a better hash?
    uint32_t pl = (uint32_t)(size_t)p;
    JSValue found = JS_GetPropertyUint32(ctx, state->variable_pointers, pl);
    if(JS_IsUndefined(found)) {
      reference = state->variable_reference_count++;
      JS_SetPropertyUint32(ctx, state->variable_references, reference, JS_DupValue(ctx, var_val));
      JS_SetPropertyUint32(ctx, state->variable_pointers, pl, JS_NewInt32(ctx, reference));
    } else {
      JS_ToUint32(ctx, &reference, found);
    }
    JS_FreeValue(ctx, found);
  }
  JS_SetPropertyStr(ctx, var, "variablesReference", JS_NewInt32(ctx, reference));
  if(reference && js_debugger_memory(ctx, var_val, NULL, NULL))
    JS_SetPropertyStr(ctx, var, "memoryReference", JS_NewInt32(ctx, reference));
}

/* val as text, with a bigint and a symbol marked as such

     10n            "10n"
     Symbol('tag')  "Symbol(tag)"

   no debuggee code runs for these two, unlike a patched toString() */
static JSValue
js_debugger_to_string(JSContext* ctx, JSValueConst val) {
  JSValue ret;
  const char *str, *format;
  char* buf;
  size_t size;

  if(JS_IsSymbol(val)) {
    JSAtom atom = JS_ValueToAtom(ctx, val);

    str = JS_AtomToCString(ctx, atom);
    JS_FreeAtom(ctx, atom);
    format = "Symbol(%s)";
  } else if(JS_IsBigInt(ctx, val)) {
    str = JS_ToCString(ctx, val);
    format = "%sn";
  } else {
    return JS_ToString(ctx, val);
  }

  if(!str)
    return JS_EXCEPTION;

  size = strlen(str) + sizeof("Symbol()");

  if((buf = js_malloc(ctx, size))) {
    snprintf(buf, size, format, str);
    ret = JS_NewString(ctx, buf);
    js_free(ctx, buf);
  } else {
    ret = JS_EXCEPTION;
  }

  JS_FreeCString(ctx, str);
  return ret;
}

static void
js_debugger_get_value(JSContext* ctx, JSValue var_val, JSValue var, const char* value_property) {
  // do not toString on Arrays, since that makes a giant string of all the elements.
  // todo: typed arrays?
  if(JS_IsArray(ctx, var_val)) {
    JSValue length = JS_GetPropertyStr(ctx, var_val, "length");
    uint32_t len;
    JS_ToUint32(ctx, &len, length);
    JS_FreeValue(ctx, length);
    char lenBuf[64];
    sprintf(lenBuf, "Array (%d)", len);
    JS_SetPropertyStr(ctx, var, value_property, JS_NewString(ctx, lenBuf));
    JS_SetPropertyStr(ctx, var, "indexedVariables", JS_NewInt32(ctx, len));
  } else {
    JSValue v = js_debugger_to_string(ctx, var_val);
    if(JS_IsException(v)) {
      JS_FreeValue(ctx, JS_GetException(ctx));
      v = JS_UNDEFINED;
    }
    JS_SetPropertyStr(ctx, var, value_property, v);
  }
}

static JSValue
js_debugger_get_variable(JSContext* ctx, struct DebuggerSuspendedState* state, JSValue var_name, JSValue var_val) {
  JSValue var = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, var, "name", var_name);
  js_debugger_get_value(ctx, var_val, var, "value");
  js_debugger_get_variable_type(ctx, state, var, var_val);
  return var;
}

static int
js_debugger_get_frame(JSContext* ctx, JSValue args) {
  JSValue reference_property = JS_GetPropertyStr(ctx, args, "frameId");
  int frame;
  JS_ToInt32(ctx, &frame, reference_property);
  JS_FreeValue(ctx, reference_property);

  return frame;
}

static void
js_send_stopped_event(JSDebuggerInfo* info, const char* reason) {
  JSContext* ctx = info->debugging_ctx;

  info->step_target_frame = NULL;
  JSValue event = JS_NewObject(ctx);
  // better thread id?
  JS_SetPropertyStr(ctx, event, "type", JS_NewString(ctx, "StoppedEvent"));
  JS_SetPropertyStr(ctx, event, "reason", JS_NewString(ctx, reason));
  int64_t id = (int64_t)info->ctx;
  JS_SetPropertyStr(ctx, event, "thread", JS_NewInt64(ctx, id));
  if(info->has_watch_hits) {
    JS_SetPropertyStr(ctx, event, "hits", info->watch_hits);
    info->has_watch_hits = 0;
  }
  js_transport_send_event(info, event);
}

static void
js_free_prop_enum(JSContext* ctx, JSPropertyEnum* tab, uint32_t len) {
  uint32_t i;
  if(tab) {
    for(i = 0; i < len; i++)
      JS_FreeAtom(ctx, tab[i].atom);
    js_free(ctx, tab);
  }
}

static uint32_t
js_get_property_as_uint32(JSContext* ctx, JSValue obj, const char* property) {
  JSValue prop = JS_GetPropertyStr(ctx, obj, property);
  uint32_t ret;
  JS_ToUint32(ctx, &ret, prop);
  JS_FreeValue(ctx, prop);
  return ret;
}

static int
js_debugger_request_has_arg(JSContext* ctx, JSValue request, const char* name) {
  JSValue args = JS_GetPropertyStr(ctx, request, "args"), v = JS_GetPropertyStr(ctx, args, name);
  int has = !JS_IsUndefined(v) && !JS_IsNull(v);
  JS_FreeValue(ctx, v);
  JS_FreeValue(ctx, args);
  return has;
}

static int js_debugger_same_string(JSContext* ctx, JSValue a, JSValue b, const char* name);

static const char js_debugger_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static JSValue
js_debugger_base64_encode(JSContext* ctx, const uint8_t* data, size_t len) {
  size_t i, n = 0;
  char* out = js_malloc(ctx, (len + 2) / 3 * 4 + 1);
  JSValue ret;

  if(!out)
    return JS_NewString(ctx, "");
  for(i = 0; i < len; i += 3) {
    uint32_t v = data[i] << 16 | (i + 1 < len ? data[i + 1] << 8 : 0) | (i + 2 < len ? data[i + 2] : 0);
    out[n++] = js_debugger_b64[v >> 18 & 63];
    out[n++] = js_debugger_b64[v >> 12 & 63];
    out[n++] = i + 1 < len ? js_debugger_b64[v >> 6 & 63] : '=';
    out[n++] = i + 2 < len ? js_debugger_b64[v & 63] : '=';
  }
  out[n] = 0;
  ret = JS_NewString(ctx, out);
  js_free(ctx, out);
  return ret;
}

/* decodes into a new buffer, *plen = byte count. NULL on bad input */
static uint8_t*
js_debugger_base64_decode(JSContext* ctx, const char* in, size_t* plen) {
  size_t n = strlen(in), i, o = 0;
  uint8_t* out = js_malloc(ctx, n / 4 * 3 + 3);
  uint32_t acc = 0;
  int bits = 0;

  if(!out)
    return NULL;
  for(i = 0; i < n; i++) {
    const char* p;
    if(in[i] == '=')
      break;
    if(!(p = memchr(js_debugger_b64, in[i], 64)) || !in[i]) {
      js_free(ctx, out);
      return NULL;
    }
    acc = acc << 6 | (uint32_t)(p - js_debugger_b64);
    if((bits += 6) >= 8) {
      bits -= 8;
      out[o++] = (uint8_t)(acc >> bits);
    }
  }
  *plen = o;
  return out;
}

/* the object a variablesReference stands for (new reference): the global
   object for the Global scope, a saved object otherwise. UNDEFINED for the
   frame scopes (locals live on the value stack, not in an object) */
static JSValue
js_debugger_reference_object(JSContext* ctx, struct DebuggerSuspendedState* state, uint32_t reference) {
  if(reference < (js_debugger_stack_depth(ctx) << 2))
    return reference % 4 == 0 ? JS_GetGlobalObject(ctx) : JS_UNDEFINED;
  return JS_GetPropertyUint32(ctx, state->variable_references, reference);
}

static void
js_debugger_watch_release(JSRuntime* rt, JSDebuggerWatch* w) {
  JS_FreeValueRT(rt, w->obj);
  JS_FreeValueRT(rt, w->last);
  JS_FreeValueRT(rt, w->record);
  JS_FreeAtomRT(rt, w->atom);
}

static void
js_debugger_watch_snapshot(JSContext* ctx, JSDebuggerWatch* w) {
  JS_FreeValue(ctx, w->last);
  w->present = js_debugger_watch_read(ctx, w->obj, w->atom, &w->last) > 0;
}

/* the program resumes: drop candidates that were not activated, take a new
   snapshot of the others (a write made by the debugger is not a change) */
static void
js_debugger_watch_resume(JSDebuggerInfo* info, JSContext* ctx) {
  int i, n = 0;

  for(i = 0; i < info->watch_count; i++) {
    if(!info->watches[i].active) {
      js_debugger_watch_release(JS_GetRuntime(ctx), &info->watches[i]);
      continue;
    }
    js_debugger_watch_snapshot(ctx, &info->watches[i]);
    info->watches[n++] = info->watches[i];
  }
  info->watch_count = n;
}

static void
js_debugger_watches_free(JSRuntime* rt, JSDebuggerInfo* info) {
  int i;

  for(i = 0; i < info->watch_count; i++)
    js_debugger_watch_release(rt, &info->watches[i]);
  if(info->watches)
    js_free_rt(rt, info->watches);
  info->watches = NULL;
  info->watch_count = 0;
  if(info->has_watch_hits)
    JS_FreeValueRT(rt, info->watch_hits);
  if(info->return_frame)
    JS_FreeValueRT(rt, info->return_value);
  info->has_watch_hits = 0;
  info->return_frame = NULL;
}

/* args.granularity == "instruction" (next and stepIn) */
static int
js_debugger_granularity_instruction(JSContext* ctx, JSValue request) {
  JSValue args = JS_GetPropertyStr(ctx, request, "args"), g = JS_GetPropertyStr(ctx, args, "granularity");
  const char* str = JS_IsString(g) ? JS_ToCString(ctx, g) : NULL;
  int ret = str && !strcmp(str, "instruction");

  if(str)
    JS_FreeCString(ctx, str);
  JS_FreeValue(ctx, g);
  JS_FreeValue(ctx, args);
  return ret;
}

static void
js_process_request(JSDebuggerInfo* info, struct DebuggerSuspendedState* state, JSValue request) {
  JSContext* ctx = info->ctx;
  JSValue command_property = JS_GetPropertyStr(ctx, request, "command");
  const char* command = JS_ToCString(ctx, command_property);
  if(strcmp("continue", command) == 0) {
    info->stepping = JS_DEBUGGER_STEP_CONTINUE;
    info->step_over = js_debugger_current_location(ctx, state->cur_pc);
    info->step_depth = js_debugger_stack_depth(ctx);
    js_transport_send_response(info, request, JS_UNDEFINED);
    info->is_paused = 0;
  }
  if(strcmp("pause", command) == 0) {
    js_transport_send_response(info, request, JS_UNDEFINED);
    js_send_stopped_event(info, "pause");
    info->is_paused = 1;
  } else if(strcmp("next", command) == 0) {
    info->stepping = JS_DEBUGGER_STEP;
    info->step_over = js_debugger_current_location(ctx, state->cur_pc);
    info->step_depth = js_debugger_stack_depth(ctx);
    info->step_frame = js_debugger_current_frame(ctx);
    info->step_wait = 0;
    info->awaiting_frame = NULL;
    if(js_debugger_granularity_instruction(ctx, request))
      info->stepping = JS_DEBUGGER_STEP_INSN;
    js_transport_send_response(info, request, JS_UNDEFINED);
    info->is_paused = 0;
  } else if(strcmp("stepIn", command) == 0 && js_debugger_request_has_arg(ctx, request, "targetId")) {
    /* run to the chosen call (see stepInTargets), then step into it */
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    info->step_target_offset = (int)js_get_property_as_uint32(ctx, args, "targetId");
    info->step_target_frame = js_debugger_current_frame(ctx);
    JS_FreeValue(ctx, args);
    info->stepping = JS_DEBUGGER_STEP_CONTINUE;
    info->step_over = js_debugger_current_location(ctx, state->cur_pc);
    info->step_depth = js_debugger_stack_depth(ctx);
    js_transport_send_response(info, request, JS_UNDEFINED);
    info->is_paused = 0;
  } else if(strcmp("stepInTargets", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    int frame = js_debugger_get_frame(ctx, args);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, js_debugger_step_in_targets(ctx, frame, state->cur_pc));
  } else if(strcmp("breakpointLocations", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    JSValue path = JS_GetPropertyStr(ctx, args, "path");
    const char* str = JS_IsString(path) ? JS_ToCString(ctx, path) : NULL;
    int line = (int)js_get_property_as_uint32(ctx, args, "line");
    int end = js_debugger_request_has_arg(ctx, request, "endLine") ? (int)js_get_property_as_uint32(ctx, args, "endLine") : line;
    JSValue locations = str ? js_debugger_breakpoint_locations(ctx, str, line, end) : JS_NewArray(ctx);
    if(str)
      JS_FreeCString(ctx, str);
    JS_FreeValue(ctx, path);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, locations);
  } else if(strcmp("threads", command) == 0) {
    JSValue list = js_debugger_contexts(ctx);
    uint32_t i, n = js_get_property_as_uint32(ctx, list, "length");
    for(i = 0; i < n; i++) {
      JSValue o = JS_GetPropertyUint32(ctx, list, i), id = JS_GetPropertyStr(ctx, o, "id");
      int64_t v = 0;
      JS_ToInt64(ctx, &v, id);
      JS_SetPropertyStr(ctx, o, "stopped", JS_NewBool(ctx, v == (int64_t)ctx));
      JS_FreeValue(ctx, id);
      JS_FreeValue(ctx, o);
    }
    js_transport_send_response(info, request, list);
  } else if(strcmp("stepIn", command) == 0) {
    info->stepping = JS_DEBUGGER_STEP_IN;
    info->step_over = js_debugger_current_location(ctx, state->cur_pc);
    info->step_depth = js_debugger_stack_depth(ctx);
    info->step_frame = js_debugger_current_frame(ctx);
    info->step_wait = 0;
    info->awaiting_frame = NULL;
    if(js_debugger_granularity_instruction(ctx, request))
      info->stepping = JS_DEBUGGER_STEP_INSN_IN;
    js_transport_send_response(info, request, JS_UNDEFINED);
    info->is_paused = 0;
  } else if(strcmp("forceReturn", command) == 0) {
    /* return args.expression (or undefined) from the innermost frame, then stop in the caller */
    JSValue args = JS_GetPropertyStr(ctx, request, "args"), expression = JS_GetPropertyStr(ctx, args, "expression");
    JSValue body = JS_NewObject(ctx), value = JS_UNDEFINED;
    const char* why = NULL;

    if(!info->can_return || !js_debugger_can_return(ctx))
      why = "cannot return from this frame here";
    else if(JS_IsString(expression)) {
      value = js_debugger_evaluate(ctx, 0, expression);
      if(JS_IsException(value)) {
        JSValue exception = JS_GetException(ctx);
        js_debugger_get_value(ctx, exception, body, "error");
        JS_FreeValue(ctx, exception);
        value = JS_UNDEFINED;
        why = "";
      }
    }
    if(!why) {
      info->return_frame = js_debugger_current_frame(ctx);
      info->return_value = value;
      info->stepping = JS_DEBUGGER_STEP_OUT;
      info->step_over = js_debugger_current_location(ctx, state->cur_pc);
      info->step_depth = js_debugger_stack_depth(ctx);
      info->is_paused = 0;
    } else if(*why) {
      JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, why));
    }
    JS_FreeValue(ctx, expression);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, body);
  } else if(strcmp("stepOut", command) == 0) {
    info->stepping = JS_DEBUGGER_STEP_OUT;
    info->step_over = js_debugger_current_location(ctx, state->cur_pc);
    info->step_depth = js_debugger_stack_depth(ctx);
    js_transport_send_response(info, request, JS_UNDEFINED);
    info->is_paused = 0;
  } else if(strcmp("exceptionInfo", command) == 0) {
    JSValue body = JS_NewObject(ctx), details = JS_NewObject(ctx);
    const char* breakMode = info->exception_uncaught_only ? "unhandled" : "always";
    JS_SetPropertyStr(ctx, body, "breakMode", JS_NewString(ctx, breakMode));
    if(!info->has_last_exception) {
      JS_SetPropertyStr(ctx, body, "exceptionId", JS_NewString(ctx, "none"));
    } else {
      JSValue exc = info->last_exception, name = JS_UNDEFINED, message = JS_UNDEFINED, stack = JS_UNDEFINED;
      const char* str;
      if(JS_IsObject(exc)) {
        name = JS_GetPropertyStr(ctx, exc, "name");
        message = JS_GetPropertyStr(ctx, exc, "message");
        stack = JS_GetPropertyStr(ctx, exc, "stack");
      }
      if(JS_IsString(name))
        JS_SetPropertyStr(ctx, body, "exceptionId", JS_DupValue(ctx, name)), JS_SetPropertyStr(ctx, details, "typeName", JS_DupValue(ctx, name));
      else
        JS_SetPropertyStr(ctx, body, "exceptionId", JS_NewString(ctx, JS_IsObject(exc) ? "Object" : "thrown value"));
      if(JS_IsString(message)) {
        JS_SetPropertyStr(ctx, body, "description", JS_DupValue(ctx, message));
        JS_SetPropertyStr(ctx, details, "message", JS_DupValue(ctx, message));
      } else if((str = JS_ToCString(ctx, exc))) {
        JS_SetPropertyStr(ctx, body, "description", JS_NewString(ctx, str));
        JS_SetPropertyStr(ctx, details, "message", JS_NewString(ctx, str));
        JS_FreeCString(ctx, str);
      } else {
        JS_FreeValue(ctx, JS_GetException(ctx));
      }
      if(JS_IsString(stack))
        JS_SetPropertyStr(ctx, details, "stackTrace", JS_DupValue(ctx, stack));
      JS_FreeValue(ctx, name);
      JS_FreeValue(ctx, message);
      JS_FreeValue(ctx, stack);
    }
    JS_SetPropertyStr(ctx, body, "details", details);
    js_transport_send_response(info, request, body);
  } else if(strcmp("setVariable", command) == 0 || strcmp("setExpression", command) == 0) {
    int is_variable = command[3] == 'V';
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    int frame = js_debugger_get_frame(ctx, args);
    JSValue value = JS_GetPropertyStr(ctx, args, "value");
    JSValue body = JS_NewObject(ctx), result = JS_UNDEFINED, target = JS_UNDEFINED;
    const char* error = NULL;
    const char *value_str = JS_ToCString(ctx, value), *name = NULL;

    if(!value_str) {
      JS_FreeValue(ctx, JS_GetException(ctx));
      error = "value is not a string";
    } else if(is_variable) {
      uint32_t reference = js_get_property_as_uint32(ctx, args, "variablesReference");
      JSValue name_val = JS_GetPropertyStr(ctx, args, "name");
      name = JS_ToCString(ctx, name_val);
      JS_FreeValue(ctx, name_val);
      if(!name) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        error = "name is not a string";
      } else if(reference < (js_debugger_stack_depth(ctx) << 2)) {
        /* a scope: locals and closure variables are assigned by evaluating
           an assignment in that frame (which writes back to the frame) */
        int scope = reference % 4;
        frame = reference >> 2;
        if(scope == 0) {
          target = JS_GetGlobalObject(ctx);
        } else {
          const char* p = name;
          int ok = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '_' || *p == '$';
          for(; ok && *p; p++)
            ok = (*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || *p == '_' || *p == '$' || (*p >= '0' && *p <= '9');
          if(!ok || !strcmp(name, "this"))
            error = "this variable cannot be assigned";
          else {
            size_t len = strlen(name) + strlen(value_str) + 16;
            char* expr = js_malloc(ctx, len);
            if(!expr) {
              error = "out of memory";
            } else {
              snprintf(expr, len, "%s = (\n%s\n)", name, value_str);
              JSValue code = JS_NewString(ctx, expr);
              js_free(ctx, expr);
              result = js_debugger_evaluate(ctx, frame, code);
              JS_FreeValue(ctx, code);
            }
          }
        }
      } else {
        target = JS_GetPropertyUint32(ctx, state->variable_references, reference);
        if(JS_IsUndefined(target))
          error = "unknown variablesReference";
      }
      if(!error && JS_IsUndefined(result) && !JS_IsUndefined(target)) {
        /* an object (or the global object): evaluate the value, set the property */
        JSValue code = JS_NewString(ctx, value_str);
        JSValue v = js_debugger_evaluate(ctx, frame, code);
        JS_FreeValue(ctx, code);
        if(JS_IsException(v)) {
          result = v;
        } else {
          JSAtom atom = JS_NewAtom(ctx, name);
          if(JS_SetProperty(ctx, target, atom, JS_DupValue(ctx, v)) < 0)
            result = JS_EXCEPTION;
          else
            result = JS_GetProperty(ctx, target, atom);
          JS_FreeAtom(ctx, atom);
          JS_FreeValue(ctx, v);
        }
      }
    } else {
      JSValue expression = JS_GetPropertyStr(ctx, args, "expression");
      const char* expr_str = JS_ToCString(ctx, expression);
      JS_FreeValue(ctx, expression);
      if(!expr_str) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        error = "expression is not a string";
      } else {
        size_t len = strlen(expr_str) + strlen(value_str) + 16;
        char* code_str = js_malloc(ctx, len);
        if(!code_str) {
          error = "out of memory";
        } else {
          snprintf(code_str, len, "(%s) = (\n%s\n)", expr_str, value_str);
          JSValue code = JS_NewString(ctx, code_str);
          js_free(ctx, code_str);
          result = js_debugger_evaluate(ctx, frame, code);
          JS_FreeValue(ctx, code);
        }
        JS_FreeCString(ctx, expr_str);
      }
    }

    if(!error && JS_IsException(result)) {
      JSValue e = JS_GetException(ctx);
      JSValue message = JS_IsObject(e) ? JS_GetPropertyStr(ctx, e, "message") : JS_DupValue(ctx, e);
      const char* str = JS_ToCString(ctx, message);
      JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, str ? str : "assignment failed"));
      if(str)
        JS_FreeCString(ctx, str);
      JS_FreeValue(ctx, message);
      JS_FreeValue(ctx, e);
    } else if(error) {
      JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, error));
    } else {
      js_debugger_get_value(ctx, result, body, "value");
      js_debugger_get_variable_type(ctx, state, body, result);
    }
    if(name)
      JS_FreeCString(ctx, name);
    if(value_str)
      JS_FreeCString(ctx, value_str);
    JS_FreeValue(ctx, result);
    JS_FreeValue(ctx, target);
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, body);
  } else if(strcmp("disassemble", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    int frame = js_debugger_get_frame(ctx, args);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, js_debugger_disassemble(ctx, frame, state->cur_pc));
  } else if(strcmp("readMemory", command) == 0 || strcmp("writeMemory", command) == 0) {
    int is_read = command[0] == 'r';
    JSValue args = JS_GetPropertyStr(ctx, request, "args"), body = JS_NewObject(ctx);
    JSValue obj = js_debugger_reference_object(ctx, state, js_get_property_as_uint32(ctx, args, "memoryReference"));
    uint8_t* data;
    size_t size, offset = js_get_property_as_uint32(ctx, args, "offset");

    if(!js_debugger_memory(ctx, obj, &data, &size)) {
      JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, "not a readable buffer (unknown reference, or detached)"));
    } else if(is_read) {
      size_t count = js_get_property_as_uint32(ctx, args, "count"), n = offset < size ? size - offset : 0;
      if(n > count)
        n = count;
      JS_SetPropertyStr(ctx, body, "offset", JS_NewUint32(ctx, offset));
      JS_SetPropertyStr(ctx, body, "size", JS_NewUint32(ctx, size));
      JS_SetPropertyStr(ctx, body, "data", js_debugger_base64_encode(ctx, data + offset, n));
      JS_SetPropertyStr(ctx, body, "unreadableBytes", JS_NewUint32(ctx, count - n));
    } else {
      JSValue text = JS_GetPropertyStr(ctx, args, "data");
      const char* b64 = JS_IsString(text) ? JS_ToCString(ctx, text) : NULL;
      size_t len = 0;
      uint8_t* bytes = b64 ? js_debugger_base64_decode(ctx, b64, &len) : NULL;
      if(!bytes)
        JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, "data is not base64"));
      else if(offset > size || len > size - offset)
        JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, "write is out of bounds"));
      else {
        memcpy(data + offset, bytes, len);
        JS_SetPropertyStr(ctx, body, "bytesWritten", JS_NewUint32(ctx, len));
      }
      if(bytes)
        js_free(ctx, bytes);
      if(b64)
        JS_FreeCString(ctx, b64);
      JS_FreeValue(ctx, text);
    }
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, body);
  } else if(strcmp("dataBreakpointInfo", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args"), body = JS_NewObject(ctx), name_val = JS_UNDEFINED, value = JS_UNDEFINED;
    JSValue obj = js_debugger_reference_object(ctx, state, js_get_property_as_uint32(ctx, args, "variablesReference"));
    const char* name = NULL;
    const char* why = NULL;
    int i, kind = -1;
    JSAtom atom = JS_ATOM_NULL;

    name_val = JS_GetPropertyStr(ctx, args, "name");
    if(!JS_IsObject(obj))
      why = "only properties of objects and of the global scope can be watched";
    else if(!JS_IsString(name_val) || !(name = JS_ToCString(ctx, name_val)))
      why = "name is not a string";
    else {
      atom = JS_NewAtom(ctx, name);
      kind = js_debugger_watch_read(ctx, obj, atom, &value);
      if(kind < 0)
        why = "this property cannot be watched (accessor, proxy or typed array element)";
    }
    if(why) {
      JS_SetPropertyStr(ctx, body, "dataId", JS_NULL);
      JS_SetPropertyStr(ctx, body, "description", JS_NewString(ctx, why));
    } else {
      JSDebuggerWatch* w = NULL;
      char id[24], desc[256];
      for(i = 0; i < info->watch_count; i++)
        if(JS_VALUE_GET_PTR(info->watches[i].obj) == JS_VALUE_GET_PTR(obj) && info->watches[i].atom == atom)
          w = &info->watches[i];
      if(!w) {
        JSDebuggerWatch* grown = js_realloc_rt(JS_GetRuntime(ctx), info->watches, sizeof(JSDebuggerWatch) * (info->watch_count + 1));
        if(grown) {
          info->watches = grown;
          w = &grown[info->watch_count++];
          memset(w, 0, sizeof(*w));
          w->id = ++info->watch_next_id;
          w->obj = JS_DupValue(ctx, obj);
          w->atom = JS_DupAtom(ctx, atom);
          w->record = JS_UNDEFINED;
          w->last = JS_DupValue(ctx, value);
          w->present = kind > 0;
        }
      }
      if(w) {
        snprintf(id, sizeof(id), "%u", w->id);
        snprintf(desc, sizeof(desc), "%s", name);
        JS_SetPropertyStr(ctx, body, "dataId", JS_NewString(ctx, id));
        JS_SetPropertyStr(ctx, body, "description", JS_NewString(ctx, desc));
        JS_SetPropertyStr(ctx, body, "canPersist", JS_FALSE);
        {
          JSValue types = JS_NewArray(ctx);
          JS_SetPropertyUint32(ctx, types, 0, JS_NewString(ctx, "write"));
          JS_SetPropertyStr(ctx, body, "accessTypes", types);
        }
      } else {
        JS_SetPropertyStr(ctx, body, "dataId", JS_NULL);
        JS_SetPropertyStr(ctx, body, "description", JS_NewString(ctx, "out of memory"));
      }
    }
    if(atom != JS_ATOM_NULL)
      JS_FreeAtom(ctx, atom);
    if(name)
      JS_FreeCString(ctx, name);
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, name_val);
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, body);
  } else if(strcmp("setDataBreakpoints", command) == 0) {
    /* replaces the active set: [{dataId, condition?, hitCondition?}] -> [{verified, message?}] */
    JSValue args = JS_GetPropertyStr(ctx, request, "args"), list = JS_GetPropertyStr(ctx, args, "breakpoints"), result = JS_NewArray(ctx);
    uint32_t i, n = js_get_property_as_uint32(ctx, list, "length");
    int j;
    char* wanted = info->watch_count ? js_mallocz(ctx, info->watch_count) : NULL;

    for(i = 0; i < n; i++) {
      JSValue record = JS_GetPropertyUint32(ctx, list, i), id_val = JS_GetPropertyStr(ctx, record, "dataId"), r = JS_NewObject(ctx);
      const char* id = JS_IsString(id_val) ? JS_ToCString(ctx, id_val) : NULL;
      uint32_t want = id ? (uint32_t)strtoul(id, NULL, 10) : 0;
      JSDebuggerWatch* w = NULL;

      for(j = 0; wanted && j < info->watch_count; j++)
        if(info->watches[j].id == want) {
          w = &info->watches[j];
          wanted[j] = 1;
        }
      if(w) {
        /* the same condition keeps the hit count */
        if(w->active && !JS_IsUndefined(w->record) && js_debugger_same_string(ctx, w->record, record, "hitCondition"))
          JS_SetPropertyStr(ctx, record, "hits", JS_GetPropertyStr(ctx, w->record, "hits"));
        JS_FreeValue(ctx, w->record);
        w->record = JS_DupValue(ctx, record);
        if(!w->active)
          js_debugger_watch_snapshot(ctx, w);
        w->active = 1;
      }
      JS_SetPropertyStr(ctx, r, "verified", JS_NewBool(ctx, w != NULL));
      if(!w)
        JS_SetPropertyStr(ctx, r, "message", JS_NewString(ctx, "unknown dataId (ids are valid until the program resumes, unless activated)"));
      JS_SetPropertyUint32(ctx, result, i, r);
      if(id)
        JS_FreeCString(ctx, id);
      JS_FreeValue(ctx, id_val);
      JS_FreeValue(ctx, record);
    }
    for(j = 0; wanted && j < info->watch_count; j++)
      if(!wanted[j])
        info->watches[j].active = 0;
    if(wanted)
      js_free(ctx, wanted);
    else
      for(j = 0; j < info->watch_count; j++)
        info->watches[j].active = 0;
    JS_FreeValue(ctx, list);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, result);
  } else if(strcmp("modules", command) == 0) {
    js_transport_send_response(info, request, js_debugger_modules(ctx));
  } else if(strcmp("loadedSources", command) == 0) {
    /* compiled sources that were kept, plus the modules that are not native */
    JSValue list = JS_NewArray(ctx), seen = JS_NewObject(ctx), modules = js_debugger_modules(ctx);
    uint32_t n = 0, i, count = js_get_property_as_uint32(ctx, modules, "length");
    JSPropertyEnum* tab;
    uint32_t tab_len;

    if(info->has_sources && !JS_GetOwnPropertyNames(ctx, &tab, &tab_len, info->sources, JS_GPN_STRING_MASK)) {
      for(i = 0; i < tab_len; i++) {
        JSValue path = JS_AtomToString(ctx, tab[i].atom), o = JS_NewObject(ctx);
        JS_DefinePropertyValue(ctx, seen, tab[i].atom, JS_TRUE, JS_PROP_C_W_E);
        JS_SetPropertyStr(ctx, o, "path", path);
        JS_SetPropertyStr(ctx, o, "hasContent", JS_TRUE);
        JS_SetPropertyUint32(ctx, list, n++, o);
      }
      js_free_prop_enum(ctx, tab, tab_len);
    }
    for(i = 0; i < count; i++) {
      JSValue m = JS_GetPropertyUint32(ctx, modules, i), name = JS_GetPropertyStr(ctx, m, "name"), native = JS_GetPropertyStr(ctx, m, "native");
      if(!JS_ToBool(ctx, native)) {
        const char* str = JS_ToCString(ctx, name);
        if(str) {
          JSValue have = JS_GetPropertyStr(ctx, seen, str);
          if(JS_IsUndefined(have)) {
            JSValue o = JS_NewObject(ctx);
            JS_SetPropertyStr(ctx, o, "path", JS_DupValue(ctx, name));
            JS_SetPropertyStr(ctx, o, "hasContent", JS_FALSE);
            JS_SetPropertyUint32(ctx, list, n++, o);
          }
          JS_FreeValue(ctx, have);
          JS_FreeCString(ctx, str);
        }
      }
      JS_FreeValue(ctx, native);
      JS_FreeValue(ctx, name);
      JS_FreeValue(ctx, m);
    }
    JS_FreeValue(ctx, modules);
    JS_FreeValue(ctx, seen);
    js_transport_send_response(info, request, list);
  } else if(strcmp("source", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    JSValue path = JS_GetPropertyStr(ctx, args, "path"), body = JS_NewObject(ctx), text = JS_UNDEFINED;
    const char* str = JS_IsString(path) ? JS_ToCString(ctx, path) : NULL;

    if(str && info->has_sources)
      text = JS_GetPropertyStr(ctx, info->sources, str);
    if(JS_IsString(text))
      JS_SetPropertyStr(ctx, body, "content", text);
    else {
      JS_FreeValue(ctx, text);
      JS_SetPropertyStr(ctx, body, "error", JS_NewString(ctx, "source not kept (start the program with QUICKJS_DEBUG_KEEP_SOURCE=1 or a QUICKJS_DEBUG_*ADDRESS)"));
    }
    if(str)
      JS_FreeCString(ctx, str);
    JS_FreeValue(ctx, path);
    JS_FreeValue(ctx, args);
    js_transport_send_response(info, request, body);
  } else if(strcmp("evaluate", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    int frame = js_debugger_get_frame(ctx, args);
    JSValue expression = JS_GetPropertyStr(ctx, args, "expression");
    JS_FreeValue(ctx, args);
    JSValue result = js_debugger_evaluate(ctx, frame, expression);
    if(JS_IsException(result)) {
      JS_FreeValue(ctx, result);
      result = JS_GetException(ctx);
    }
    JS_FreeValue(ctx, expression);

    JSValue body = JS_NewObject(ctx);
    js_debugger_get_value(ctx, result, body, "result");
    js_debugger_get_variable_type(ctx, state, body, result);
    JS_FreeValue(ctx, result);
    js_transport_send_response(info, request, body);
  } else if(strcmp("stackTrace", command) == 0) {
    JSValue stack_trace = js_debugger_build_backtrace(ctx, state->cur_pc);
    js_transport_send_response(info, request, stack_trace);
  } else if(strcmp("scopes", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    int frame = js_debugger_get_frame(ctx, args);
    JS_FreeValue(ctx, args);
    JSValue scopes = js_get_scopes(ctx, frame);
    js_transport_send_response(info, request, scopes);
  } else if(strcmp("variables", command) == 0) {
    JSValue args = JS_GetPropertyStr(ctx, request, "args");
    JSValue reference_property = JS_GetPropertyStr(ctx, args, "variablesReference");
    JS_FreeValue(ctx, args);
    uint32_t reference;
    JS_ToUint32(ctx, &reference, reference_property);
    JS_FreeValue(ctx, reference_property);

    JSValue properties = JS_NewArray(ctx);

    JSValue variable = JS_GetPropertyUint32(ctx, state->variable_references, reference);

    // if the variable reference was not found,
    // then it must be a frame locals, frame closures, or the global
    if(JS_IsUndefined(variable)) {
      int frame = reference >> 2;
      int scope = reference % 4;

      assert(frame < js_debugger_stack_depth(ctx));

      if(scope == 0)
        variable = JS_GetGlobalObject(ctx);
      else if(scope == 1)
        variable = js_debugger_local_variables(ctx, frame);
      else if(scope == 2)
        variable = js_debugger_closure_variables(ctx, frame);
      else
        assert(0);

      // need to dupe the variable, as it's used below as well.
      JS_SetPropertyUint32(ctx, state->variable_references, reference, JS_DupValue(ctx, variable));
    }

    JSPropertyEnum* tab_atom;
    uint32_t tab_atom_count;

    JSValue filter = JS_GetPropertyStr(ctx, args, "filter");
    if(!JS_IsUndefined(filter)) {
      const char* filter_str = JS_ToCString(ctx, filter);
      JS_FreeValue(ctx, filter);
      // only index filtering is supported by this server.
      // name filtering exists in VS Code, but is not implemented here.
      int indexed = strcmp(filter_str, "indexed") == 0;
      JS_FreeCString(ctx, filter_str);
      if(!indexed)
        goto unfiltered;

      uint32_t start = js_get_property_as_uint32(ctx, args, "start");
      uint32_t count = js_get_property_as_uint32(ctx, args, "count");

      char name_buf[64];
      for(uint32_t i = 0; i < count; i++) {
        JSValue value = JS_GetPropertyUint32(ctx, variable, start + i);
        sprintf(name_buf, "%d", i);
        JSValue variable_json = js_debugger_get_variable(ctx, state, JS_NewString(ctx, name_buf), value);
        JS_FreeValue(ctx, value);
        JS_SetPropertyUint32(ctx, properties, i, variable_json);
      }
      goto done;
    }

  unfiltered:

    if(!JS_GetOwnPropertyNames(ctx, &tab_atom, &tab_atom_count, variable, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK)) {

      for(int i = 0; i < tab_atom_count; i++) {
        JSValue value = JS_GetProperty(ctx, variable, tab_atom[i].atom);
        JSValue variable_json = js_debugger_get_variable(ctx, state, JS_AtomToString(ctx, tab_atom[i].atom), value);
        JS_FreeValue(ctx, value);
        JS_SetPropertyUint32(ctx, properties, i, variable_json);
      }

      js_free_prop_enum(ctx, tab_atom, tab_atom_count);
    }

  done:
    JS_FreeValue(ctx, variable);

    js_transport_send_response(info, request, properties);
  }
  JS_FreeCString(ctx, command);
  JS_FreeValue(ctx, command_property);
  JS_FreeValue(ctx, request);
}

/* two string-or-undefined properties equal? */
static int
js_debugger_same_string(JSContext* ctx, JSValue a, JSValue b, const char* name) {
  JSValue x = JS_GetPropertyStr(ctx, a, name), y = JS_GetPropertyStr(ctx, b, name);
  const char *sx = JS_IsString(x) ? JS_ToCString(ctx, x) : NULL, *sy = JS_IsString(y) ? JS_ToCString(ctx, y) : NULL;
  int same = (!sx && !sy) || (sx && sy && !strcmp(sx, sy));
  if(sx)
    JS_FreeCString(ctx, sx);
  if(sy)
    JS_FreeCString(ctx, sy);
  JS_FreeValue(ctx, x);
  JS_FreeValue(ctx, y);
  return same;
}

/* same line number ("line") or same string (anything else) */
static int
js_debugger_same_key(JSContext* ctx, JSValue a, JSValue b, const char* key) {
  if(!strcmp(key, "line"))
    return js_get_property_as_uint32(ctx, a, "line") == js_get_property_as_uint32(ctx, b, "line");
  if(!strcmp(key, "offset"))
    return js_get_property_as_uint32(ctx, a, "offset") == js_get_property_as_uint32(ctx, b, "offset") && js_debugger_same_string(ctx, a, b, "function") && js_debugger_same_string(ctx, a, b, "filename");
  return js_debugger_same_string(ctx, a, b, key);
}

/* a re-sent breakpoint (same line or name, and hitCondition) keeps its hit count */
static void
js_debugger_carry_hits(JSContext* ctx, JSValue old_list, JSValue new_list, const char* key) {
  uint32_t i, j, nold = js_get_property_as_uint32(ctx, old_list, "length"), nnew = js_get_property_as_uint32(ctx, new_list, "length");

  for(i = 0; i < nnew; i++) {
    JSValue nb = JS_GetPropertyUint32(ctx, new_list, i);
    for(j = 0; j < nold; j++) {
      JSValue ob = JS_GetPropertyUint32(ctx, old_list, j);
      uint32_t hits;
      if(js_debugger_same_key(ctx, ob, nb, key) && js_debugger_same_string(ctx, ob, nb, "hitCondition") && (hits = js_get_property_as_uint32(ctx, ob, "hits"))) {
        JS_SetPropertyStr(ctx, nb, "hits", JS_NewUint32(ctx, hits));
        JS_FreeValue(ctx, ob);
        break;
      }
      JS_FreeValue(ctx, ob);
    }
    JS_FreeValue(ctx, nb);
  }
}

static void
js_process_breakpoints(JSDebuggerInfo* info, JSValue message) {
  JSContext* ctx = info->ctx;

  // force all functions to reprocess their breakpoints.
  info->breakpoints_dirty_counter++;

  JSValue path_property = JS_GetPropertyStr(ctx, message, "path");
  const char* path = JS_ToCString(ctx, path_property);
  JSValue path_data, old_path_data = JS_GetPropertyStr(ctx, info->breakpoints, path);

  // use an object to store the breakpoints as a sparse array, basically.
  // this will get resolved into a pc array mirror when its detected as dirty.
  path_data = JS_NewObject(ctx);
  JS_SetPropertyStr(ctx, info->breakpoints, path, path_data);
  JS_FreeCString(ctx, path);
  JS_FreeValue(ctx, path_property);

  JSValue breakpoints = JS_GetPropertyStr(ctx, message, "breakpoints");
  if(!JS_IsUndefined(old_path_data)) {
    JSValue old_list = JS_GetPropertyStr(ctx, old_path_data, "breakpoints");
    js_debugger_carry_hits(ctx, old_list, breakpoints, "line");
    JS_FreeValue(ctx, old_list);
    JS_FreeValue(ctx, old_path_data);
  }
  JS_SetPropertyStr(ctx, path_data, "breakpoints", breakpoints);
  JS_SetPropertyStr(ctx, path_data, "dirty", JS_NewInt32(ctx, info->breakpoints_dirty_counter));

  JS_FreeValue(ctx, message);
}

JSValue
js_debugger_file_breakpoints(JSContext* ctx, const char* path) {
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));
  JSValue path_data = JS_GetPropertyStr(ctx, info->breakpoints, path);

#ifndef _WIN32
  if(JS_IsUndefined(path_data) && path[0] != '/') {
    char buf[PATH_MAX];
    realpath(path, buf);
    path_data = JS_GetPropertyStr(ctx, info->breakpoints, buf);
  }
#endif
  return path_data;
}

static int
js_debugger_has_entries(JSContext* ctx, JSValueConst list) {
  return js_get_property_as_uint32(ctx, list, "length") > 0;
}

/* note whether any breakpoint is set: clients send empty lists to clear */
static void
js_debugger_count_stop_points(JSDebuggerInfo* info) {
  JSContext* ctx = info->debugging_ctx;
  JSPropertyEnum* tab = NULL;
  uint32_t i, n = 0;
  int found;

  found = info->has_function_breakpoints && js_debugger_has_entries(ctx, info->function_breakpoints);
  if(info->has_instruction_breakpoints && js_debugger_has_entries(ctx, info->instruction_breakpoints))
    found = 1;

  if(!found && !JS_GetOwnPropertyNames(ctx, &tab, &n, info->breakpoints, JS_GPN_STRING_MASK)) {
    for(i = 0; !found && i < n; i++) {
      JSValue path_data = JS_GetProperty(ctx, info->breakpoints, tab[i].atom);
      JSValue list = JS_GetPropertyStr(ctx, path_data, "breakpoints");
      found = JS_IsObject(list) && js_debugger_has_entries(ctx, list);
      JS_FreeValue(ctx, list);
      JS_FreeValue(ctx, path_data);
    }
    js_free_prop_enum(ctx, tab, n);
  }
  info->has_stop_points = found;
}

static int
js_process_debugger_messages(JSDebuggerInfo* info, const uint8_t* cur_pc) {
  // continue processing messages until the continue message is received.
  JSContext* ctx = info->ctx;
  struct DebuggerSuspendedState state;
  state.variable_reference_count = js_debugger_stack_depth(ctx) << 2;
  state.variable_pointers = JS_NewObject(ctx);
  state.variable_references = JS_NewObject(ctx);
  state.cur_pc = cur_pc;
  int ret = 0;
  char message_length_buf[10];

  do {
    fflush(stdout);
    fflush(stderr);

    // length prefix is 8 hex followed by newline = 012345678\n
    // not efficient, but protocol is then human readable.
    if(!js_transport_read_fully(info, message_length_buf, 9))
      goto done;

    message_length_buf[8] = '\0';
    int message_length = strtol(message_length_buf, NULL, 16);
    assert(message_length > 0);
    if(message_length > info->message_buffer_length) {
      if(info->message_buffer) {
        js_free(ctx, info->message_buffer);
        info->message_buffer = NULL;
      }

      // extra for null termination (debugger inspect, etc)
      info->message_buffer = js_malloc_rt(JS_GetRuntime(ctx), message_length + 1);
      info->message_buffer_length = message_length;
    }

    if(!js_transport_read_fully(info, info->message_buffer, message_length))
      goto done;

    info->message_buffer[message_length] = '\0';

    {
      JSValue message = JS_ParseJSON(ctx, info->message_buffer, message_length, "<debugger>");
      const char* type;

      if((type = JS_ToCString(ctx, JS_GetPropertyStr(ctx, message, "type")))) {
        if(strcmp("request", type) == 0) {
          js_process_request(info, &state, JS_GetPropertyStr(ctx, message, "request"));
          // done_processing = 1;
        } else if(strcmp("continue", type) == 0) {
          info->is_paused = 0;
        } else if(strcmp("breakpoints", type) == 0) {
          JSValue path;
          if(!JS_IsUndefined((path = JS_GetPropertyStr(ctx, message, "path")))) {
            const char* pathStr = JS_ToCString(ctx, path);
            JSValue response = js_transport_new_envelope(info, "breakpoints");
            JSValue breakpoints = js_debugger_file_breakpoints(ctx, pathStr);
            JS_SetPropertyStr(ctx, response, "breakpoints", breakpoints);
            js_transport_write_value(info, response);
            JS_FreeCString(ctx, pathStr);
          } else {
            js_process_breakpoints(info, JS_GetPropertyStr(ctx, message, "breakpoints"));
          }
        } else if(strcmp("functionBreakpoints", type) == 0) {
          JSValue list = JS_GetPropertyStr(ctx, message, "breakpoints");
          if(JS_IsObject(list)) {
            if(info->has_function_breakpoints) {
              js_debugger_carry_hits(ctx, info->function_breakpoints, list, "name");
              JS_FreeValue(ctx, info->function_breakpoints);
            }
            info->function_breakpoints = list;
            info->has_function_breakpoints = 1;
          } else {
            JS_FreeValue(ctx, list);
          }
        } else if(strcmp("instructionBreakpoints", type) == 0) {
          JSValue list = JS_GetPropertyStr(ctx, message, "breakpoints");
          if(JS_IsObject(list)) {
            if(info->has_instruction_breakpoints) {
              js_debugger_carry_hits(ctx, info->instruction_breakpoints, list, "offset");
              JS_FreeValue(ctx, info->instruction_breakpoints);
            }
            info->instruction_breakpoints = list;
            info->has_instruction_breakpoints = 1;
          } else {
            JS_FreeValue(ctx, list);
          }
        } else if(strcmp("stopOnException", type) == 0) {
          JSValue stop = JS_GetPropertyStr(ctx, message, "stopOnException");
          info->exception_breakpoint = JS_ToBool(ctx, stop);
          JS_FreeValue(ctx, stop);
          stop = JS_GetPropertyStr(ctx, message, "uncaughtOnly");
          info->exception_uncaught_only = JS_ToBool(ctx, stop);
          JS_FreeValue(ctx, stop);
          info->exception_pending = 0;
        }

        JS_FreeCString(ctx, type);
      }
      JS_FreeValue(ctx, message);
    }
  } while(info->is_paused);

  ret = 1;

done:
  js_debugger_watch_resume(info, ctx);
  js_debugger_count_stop_points(info);
  js_debugger_update_checks(JS_GetRuntime(ctx));
  JS_FreeValue(ctx, state.variable_references);
  JS_FreeValue(ctx, state.variable_pointers);
  return ret;
}

void
js_debugger_exception_stop(JSContext* ctx, JSValueConst exception) {
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));
  if(info->is_debugging)
    return;
  if(info->has_last_exception)
    JS_FreeValue(ctx, info->last_exception);
  info->last_exception = JS_DupValue(ctx, exception);
  info->has_last_exception = 1;
  info->is_debugging = 1;
  info->ctx = ctx;
  js_send_stopped_event(info, "exception");
  info->is_paused = 1;
  js_process_debugger_messages(info, NULL);
  info->is_debugging = 0;
  info->ctx = NULL;
}

void
js_debugger_exception(JSContext* ctx, JSValueConst exception) {
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));
  if(!info->exception_breakpoint)
    return;
  if(info->is_debugging)
    return;
  if(info->exception_uncaught_only) {
    /* whether it is caught is only known while unwinding (js_debugger_unwind) */
    info->exception_pending = 1;
    return;
  }
  js_debugger_exception_stop(ctx, exception);
}

static void
js_debugger_context_event(JSContext* caller_ctx, const char* reason) {
  if(!js_debugger_is_transport_connected(JS_GetRuntime(caller_ctx)))
    return;

  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(caller_ctx));
  if(info->debugging_ctx == caller_ctx)
    return;

  JSContext* ctx = info->debugging_ctx;

  JSValue event = JS_NewObject(ctx);
  // better thread id?
  JS_SetPropertyStr(ctx, event, "type", JS_NewString(ctx, "ThreadEvent"));
  JS_SetPropertyStr(ctx, event, "reason", JS_NewString(ctx, reason));
  JS_SetPropertyStr(ctx, event, "thread", JS_NewInt64(ctx, (int64_t)caller_ctx));
  js_transport_send_event(info, event);
}

#ifndef _WIN32
#include <signal.h>

/* signal-triggered attach: a runtime started without QUICKJS_DEBUG_* can
   still be debugged by sending it SIGUSR1 (or the signal named by
   QUICKJS_DEBUG_SIGNAL, e.g. "USR2"; "none" disables). the handler only
   sets a flag; the listener is opened from the interrupt poll, where the
   JS state is consistent. address: QUICKJS_DEBUG_SIGNAL_ADDRESS, default
   127.0.0.1:0 (kernel picks the port, it is printed to stderr and shows
   up in netstat/ss -ltnp) */
static volatile sig_atomic_t debugger_signal_pending;

static void
js_debugger_signal_handler(int sig) {
  (void)sig;
  debugger_signal_pending = 1;
}

static void
js_debugger_install_signal(void) {
  static int done;
  const char* name;
  int sig = SIGUSR1;
  struct sigaction sa, old;

  if(done)
    return;
  done = 1;

  if((name = getenv("QUICKJS_DEBUG_SIGNAL")) && *name) {
    if(!strcmp(name, "none"))
      return;
    if(!strncmp(name, "SIG", 3))
      name += 3;
    if(!strcmp(name, "USR1"))
      sig = SIGUSR1;
    else if(!strcmp(name, "USR2"))
      sig = SIGUSR2;
    else if(!strcmp(name, "HUP"))
      sig = SIGHUP;
    else
      return;
  }

  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = js_debugger_signal_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  /* leave a handler somebody else installed alone */
  if(sigaction(sig, NULL, &old) == 0 && old.sa_handler == SIG_DFL)
    sigaction(sig, &sa, NULL);
}

/* called from the interrupt poll (quickjs.c) */
void
js_debugger_poll_signal(JSContext* ctx) {
  JSDebuggerInfo* info;
  const char* address;

  if(!debugger_signal_pending)
    return;
  debugger_signal_pending = 0;

  info = js_debugger_info(JS_GetRuntime(ctx));
  if(info->transport_close || info->is_debugging)
    return;

  address = getenv("QUICKJS_DEBUG_SIGNAL_ADDRESS");
  if(!address || !*address)
    address = "127.0.0.1:0";

  info->is_debugging = 1;
  info->ctx = ctx;
  js_debugger_wait_connection(ctx, address);
  info->is_debugging = 0;
  info->ctx = NULL;
  /* the environment is not to be asked again */
  info->attempted_connect = info->attempted_wait = 1;
}
#else
void
js_debugger_poll_signal(JSContext* ctx) {}
#endif

/* remember the text of compiled scripts and modules so the debugger can serve
   it ("source" request) for code with no file behind it (eval'd, bundled,
   compiled in). costs one copy of each source, so it is only on when a
   debugger is requested through the environment at startup:
   QUICKJS_DEBUG_KEEP_SOURCE, QUICKJS_DEBUG_ADDRESS or QUICKJS_DEBUG_LISTEN_ADDRESS */
void
js_debugger_keep_source(JSContext* ctx, const char* filename, const char* input, size_t input_len) {
  static int enabled = -1;
  JSDebuggerInfo* info;
  JSValue text;

  if(enabled < 0)
    enabled = getenv("QUICKJS_DEBUG_KEEP_SOURCE") || getenv("QUICKJS_DEBUG_ADDRESS") || getenv("QUICKJS_DEBUG_LISTEN_ADDRESS");
  if(!enabled || !filename || filename[0] == '<' || !filename[0])
    return;

  info = js_debugger_info(JS_GetRuntime(ctx));
  if(!info->has_sources) {
    info->sources = JS_NewObject(ctx);
    info->has_sources = 1;
  }
  text = JS_NewStringLen(ctx, input, input_len);
  if(JS_IsException(text)) {
    JS_FreeValue(ctx, JS_GetException(ctx));
    return;
  }
  JS_SetPropertyStr(ctx, info->sources, filename, text);
}

void
js_debugger_new_context(JSContext* ctx) {
#ifndef _WIN32
  js_debugger_install_signal();
#endif
  js_debugger_context_event(ctx, "new");
}

void
js_debugger_free_context(JSContext* ctx) {
  js_debugger_context_event(ctx, "exited");
}

/* hitCondition as VS Code sends it: N, ==N, >N, >=N, <N, <=N, %N (stop on
   every Nth hit). an unparsable condition always stops */
static int
js_debugger_hit_condition(const char* s, uint32_t hits) {
  char op[3] = {0, 0, 0};
  uint32_t n = 0;
  int i = 0, digits = 0;

  while(*s == ' ')
    s++;
  while((*s == '=' || *s == '<' || *s == '>' || *s == '%') && i < 2)
    op[i++] = *s++;
  while(*s == ' ')
    s++;
  for(; *s >= '0' && *s <= '9'; s++, digits++)
    n = n * 10 + (uint32_t)(*s - '0');
  while(*s == ' ')
    s++;
  if(!digits || *s)
    return 1;

  if(!strcmp(op, ">"))
    return hits > n;
  if(!strcmp(op, ">="))
    return hits >= n;
  if(!strcmp(op, "<"))
    return hits < n;
  if(!strcmp(op, "<="))
    return hits <= n;
  if(!strcmp(op, "%"))
    return n ? hits % n == 0 : 1;
  /* "", "=" and "==" */
  return hits == n;
}

/* does a breakpoint record (a line or function breakpoint, kept as sent) stop
   now: its condition (evaluated in the top frame, an error stops) must hold,
   then it is counted in the record's "hits" and checked against hitCondition */
static int
js_debugger_record_stops(JSContext* ctx, JSValue record) {
  JSValue condition = JS_GetPropertyStr(ctx, record, "condition"), hit_condition;
  int ok = 1;

  if(JS_IsString(condition)) {
    JSValue result = js_debugger_evaluate(ctx, 0, condition);
    if(JS_IsException(result))
      JS_FreeValue(ctx, JS_GetException(ctx));
    else
      ok = JS_ToBool(ctx, result);
    JS_FreeValue(ctx, result);
  }
  JS_FreeValue(ctx, condition);

  if(ok) {
    uint32_t hits = js_get_property_as_uint32(ctx, record, "hits") + 1;
    JS_SetPropertyStr(ctx, record, "hits", JS_NewUint32(ctx, hits));
    hit_condition = JS_GetPropertyStr(ctx, record, "hitCondition");
    if(JS_IsString(hit_condition)) {
      const char* str = JS_ToCString(ctx, hit_condition);
      if(str) {
        ok = js_debugger_hit_condition(str, hits);
        JS_FreeCString(ctx, str);
      }
    }
    JS_FreeValue(ctx, hit_condition);
  }
  return ok;
}

/* the pc is on a requested line: decide whether the breakpoint(s) of that
   line really stop. each record (the DAP SourceBreakpoint, kept as sent) may
   carry a condition (evaluated in the top frame, an error stops) and a
   hitCondition (counted in the record's "hits" after the condition passed) */
static int
js_debugger_breakpoint_wanted(JSContext* ctx, const uint8_t* cur_pc) {
  JSDebuggerLocation location = js_debugger_current_location(ctx, cur_pc);
  const char* filename;
  JSValue path_data, breakpoints;
  uint32_t i, length = 0;
  int found = 0, stop = 0;

  if(!location.filename)
    return 1;
  if(!(filename = JS_AtomToCString(ctx, location.filename)))
    return 1;
  path_data = js_debugger_file_breakpoints(ctx, filename);
  JS_FreeCString(ctx, filename);
  if(JS_IsUndefined(path_data))
    return 1;
  breakpoints = JS_GetPropertyStr(ctx, path_data, "breakpoints");
  JS_FreeValue(ctx, path_data);
  length = js_get_property_as_uint32(ctx, breakpoints, "length");

  for(i = 0; i < length; i++) {
    JSValue record = JS_GetPropertyUint32(ctx, breakpoints, i);

    if((int)js_get_property_as_uint32(ctx, record, "line") != location.line) {
      JS_FreeValue(ctx, record);
      continue;
    }
    found = 1;
    if(js_debugger_record_stops(ctx, record))
      stop = 1;
    JS_FreeValue(ctx, record);
  }
  JS_FreeValue(ctx, breakpoints);

  /* no record found for this line (should not happen): keep the old behaviour */
  return found ? stop : 1;
}

/* a function breakpoint matches the function's name; "A.b" also matches a
   function named "b" (methods carry no class name) */
static int
js_debugger_function_breakpoint_wanted(JSDebuggerInfo* info, JSContext* ctx, JSAtom name_atom) {
  const char* name;
  uint32_t i, length;
  int stop = 0;

  if(!info->has_function_breakpoints || name_atom == JS_ATOM_NULL || !(name = JS_AtomToCString(ctx, name_atom)))
    return 0;
  length = js_get_property_as_uint32(ctx, info->function_breakpoints, "length");

  if(*name)
    for(i = 0; i < length; i++) {
      JSValue record = JS_GetPropertyUint32(ctx, info->function_breakpoints, i);
      JSValue want = JS_GetPropertyStr(ctx, record, "name");
      const char* wanted = JS_IsString(want) ? JS_ToCString(ctx, want) : NULL;

      if(wanted) {
        const char* dot = strrchr(wanted, '.');
        if((!strcmp(wanted, name) || (dot && !strcmp(dot + 1, name))) && js_debugger_record_stops(ctx, record))
          stop = 1;
        JS_FreeCString(ctx, wanted);
      }
      JS_FreeValue(ctx, want);
      JS_FreeValue(ctx, record);
    }
  JS_FreeCString(ctx, name);
  return stop;
}

/* an instruction breakpoint is {filename, function, line (of the function), offset}
   plus condition/hitCondition: it stops before the instruction at offset
   of that function runs */
static int
js_debugger_instruction_breakpoint_wanted(JSDebuggerInfo* info, JSContext* ctx, const uint8_t* cur_pc) {
  int offset = js_debugger_pc_offset(ctx, cur_pc), line, stop = 0;
  JSAtom filename, name;
  uint32_t i, length;

  if(offset < 0 || !js_debugger_function_identity(ctx, &filename, &name, &line))
    return 0;
  length = js_get_property_as_uint32(ctx, info->instruction_breakpoints, "length");
  for(i = 0; i < length; i++) {
    JSValue record = JS_GetPropertyUint32(ctx, info->instruction_breakpoints, i), want;
    int match = (int)js_get_property_as_uint32(ctx, record, "offset") == offset;
    static const char* const keys[2] = {"filename", "function"};
    int k;

    for(k = 0; match && k < 2; k++) {
      JSAtom atom = k ? name : filename;
      const char *have, *wanted;
      want = JS_GetPropertyStr(ctx, record, keys[k]);
      if(JS_IsString(want) && (wanted = JS_ToCString(ctx, want))) {
        have = atom == JS_ATOM_NULL ? NULL : JS_AtomToCString(ctx, atom);
        match = have && !strcmp(have, wanted);
        if(have)
          JS_FreeCString(ctx, have);
        JS_FreeCString(ctx, wanted);
      }
      JS_FreeValue(ctx, want);
    }
    if(match) {
      want = JS_GetPropertyStr(ctx, record, "line");
      if(!JS_IsUndefined(want))
        match = (int)js_get_property_as_uint32(ctx, record, "line") == line;
      JS_FreeValue(ctx, want);
    }
    if(match && js_debugger_record_stops(ctx, record))
      stop = 1;
    JS_FreeValue(ctx, record);
  }
  return stop;
}

/* add {dataId, old, new} to the hits the stop event will carry */
static void
js_debugger_watch_report(JSDebuggerInfo* info, JSContext* ctx, JSDebuggerWatch* w, JSValueConst old, JSValueConst now) {
  JSValue hit = JS_NewObject(ctx), length;
  uint32_t n = 0;
  char id[24];

  if(!info->has_watch_hits) {
    info->watch_hits = JS_NewArray(ctx);
    info->has_watch_hits = 1;
  }
  snprintf(id, sizeof(id), "%u", w->id);
  JS_SetPropertyStr(ctx, hit, "dataId", JS_NewString(ctx, id));
  js_debugger_get_value(ctx, old, hit, "old");
  js_debugger_get_value(ctx, now, hit, "new");
  length = JS_GetPropertyStr(ctx, info->watch_hits, "length");
  JS_ToUint32(ctx, &n, length);
  JS_FreeValue(ctx, length);
  JS_SetPropertyUint32(ctx, info->watch_hits, n, hit);
}

/* did a watched property change since the last check (or since the
   program was resumed)? the snapshot is updated, so a change reports once */
static int
js_debugger_watch_hit(JSDebuggerInfo* info, JSContext* ctx) {
  int i, hit = 0;

  for(i = 0; i < info->watch_count; i++) {
    JSDebuggerWatch* w = &info->watches[i];
    JSValue now;
    int kind, changed;

    if(!w->active)
      continue;
    kind = js_debugger_watch_read(ctx, w->obj, w->atom, &now);
    if(kind < 0)
      continue;
    changed = (kind > 0) != w->present || (kind > 0 && !js_debugger_same_value(ctx, now, w->last));
    if(changed) {
      JSValue old = w->last;
      int was_present = w->present;

      w->last = now;
      w->present = kind > 0;
      if(js_debugger_record_stops(ctx, w->record)) {
        js_debugger_watch_report(info, ctx, w, was_present ? old : JS_UNDEFINED, kind > 0 ? now : JS_UNDEFINED);
        hit = 1;
      }
      JS_FreeValue(ctx, old);
    } else {
      JS_FreeValue(ctx, now);
    }
  }
  return hit;
}

// in thread check request/response of pending commands.
// todo: background thread that reads the socket.
int
js_debugger_wanted(JSContext* ctx) {
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));

  if(info->transport_close)
    return 1;
  if(!info->wanted_env)
    info->wanted_env = getenv("QUICKJS_DEBUG_ADDRESS") || getenv("QUICKJS_DEBUG_LISTEN_ADDRESS") ? 1 : -1;
  return info->wanted_env > 0;
}

void
js_debugger_check(JSContext* ctx, const uint8_t* cur_pc) {
  const char* early_reason = NULL;
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));
  if(info->is_debugging)
    return;
  if(info->debugging_ctx == ctx)
    return;
  info->is_debugging = 1;
  info->ctx = ctx;
  /* the interpreter looks for a forced return after every check it makes */
  info->can_return = 1;

  if(!info->attempted_connect) {
    info->attempted_connect = 1;
    char* address = getenv("QUICKJS_DEBUG_ADDRESS");
    if(address != NULL && !info->transport_close) {
      /*printf("QUICKJS_DEBUG_ADDRESS = %s\n", address);
      fprintf(stdout, "QUICKJS_DEBUG_ADDRESS = %s\n", address);
      fflush(stdout);*/
      js_debugger_connect(ctx, address);
    }
  }

  /* in the same check: a program that makes no further call has no second one */
  if(!info->attempted_wait) {
    info->attempted_wait = 1;
    char* address = getenv("QUICKJS_DEBUG_LISTEN_ADDRESS");
    if(address != NULL && !info->transport_close) {
      /*printf("QUICKJS_DEBUG_LISTEN_ADDRESS = %s\n", address);
      fflush(stdout);*/
      js_debugger_wait_connection(ctx, address);
    }
  }

  /* the prologue of a module is no place to stop at */
  if(info->transport_close == NULL || js_debugger_in_prologue(ctx, cur_pc))
    goto done;

  js_debugger_set_pc(ctx, cur_pc);

  struct JSDebuggerLocation location;
  int depth;

  // an opcode checked a second time in a row counts only once
  void* insn_frame = js_debugger_current_frame(ctx);
  const uint8_t* insn_pc = cur_pc;
  int insn_repeat = cur_pc && insn_frame == info->insn_frame && insn_pc == info->insn_pc;
  // the function entry check (no pc) is not an opcode: the first opcode is checked right after
  info->insn_frame = cur_pc ? insn_frame : NULL;
  info->insn_pc = insn_pc;

  // instruction and data breakpoints come first: a stepping or continue
  // request ignores the rest of its own statement, but these are finer
  if(info->watch_count && js_debugger_watch_hit(info, ctx))
    early_reason = "data breakpoint";
  else if(info->has_instruction_breakpoints && cur_pc && !insn_repeat && js_debugger_instruction_breakpoint_wanted(info, ctx, cur_pc))
    early_reason = "instruction breakpoint";
  if(early_reason) {
    info->stepping = 0;
    info->is_paused = 1;
    js_send_stopped_event(info, early_reason);
    goto process;
  }

  // stepIn with a target: at the chosen call op of the frame, start stepping in
  if(info->step_target_frame && info->step_target_frame == js_debugger_current_frame(ctx) && info->step_target_offset == js_debugger_pc_offset(ctx, cur_pc)) {
    info->step_target_frame = NULL;
    info->stepping = JS_DEBUGGER_STEP_IN;
    info->step_over = js_debugger_current_location(ctx, cur_pc);
    info->step_depth = js_debugger_stack_depth(ctx);
    info->step_frame = js_debugger_current_frame(ctx);
    info->step_wait = 0;
    info->awaiting_frame = NULL;
  }

  // perform stepping checks prior to the breakpoint check
  // as those need to preempt breakpoint behavior to skip their last
  // position, which may be a breakpoint.
  int step_suspended = 0;
  // by instruction: stop at the next opcode check (next: not deeper than the
  // frame it started in, so calls are stepped over); breakpoints still apply
  int insn_mode = info->stepping == JS_DEBUGGER_STEP_INSN || info->stepping == JS_DEBUGGER_STEP_INSN_IN;
  if(insn_mode) {
    if(!cur_pc || insn_repeat)
      goto done; // the function entry check (the first opcode is checked right after), or the same opcode again
    if(info->stepping == JS_DEBUGGER_STEP_INSN_IN || (int)js_debugger_stack_depth(ctx) <= info->step_depth) {
      js_send_stopped_event(info, info->stepping == JS_DEBUGGER_STEP_INSN_IN ? "stepIn" : "step");
      info->stepping = 0;
      info->is_paused = 1;
      goto process;
    }
  }
  if(info->stepping && !insn_mode) {
    void* frame = js_debugger_current_frame(ctx);
    location = js_debugger_current_location(ctx, cur_pc);
    depth = js_debugger_stack_depth(ctx);

    // an `await` in the stepped frame suspends it: the program runs on in other frames (at any depth)
    // and the async function resumes later from the job queue, so stepping is put on hold until the
    // same frame runs again; it then continues from where it resumed (as if stepping from there)
    if(info->awaiting_frame && info->awaiting_frame == info->step_frame && (info->stepping == JS_DEBUGGER_STEP || info->stepping == JS_DEBUGGER_STEP_IN))
      info->step_wait = 1;
    if(info->step_wait) {
      if(frame == info->step_frame) {
        info->step_wait = 0;
        info->step_over = location;
        info->step_depth = depth;
      } else {
        step_suspended = 1;
      }
    }

    // all step operations need to ignore their step location, as those
    // may be on a breakpoint.
    if(!step_suspended && info->step_depth == depth && location.filename == info->step_over.filename && location.line == info->step_over.line && location.column == info->step_over.column) {
      /* but a breakpoint is marked only where execution enters its line:
         arriving there again is a new hit, and the body of a one-line loop
         never leaves the statement the request started in */
      const uint8_t* pc = cur_pc ? cur_pc : js_debugger_current_pc(ctx);
      int same = frame == info->last_check_frame && pc == info->last_check_pc;
      if(same || !js_debugger_check_breakpoint(ctx, info->breakpoints_dirty_counter, cur_pc)) {
        info->last_check_frame = frame;
        info->last_check_pc = pc;
        goto done;
      }
    }
  }
  info->awaiting_frame = NULL;

  /* the first opcode of a function is checked twice (function entry and
     opcode dispatch): evaluate its breakpoint (condition, hit count) once */
  void* check_frame = js_debugger_current_frame(ctx);
  const uint8_t* check_pc = cur_pc ? cur_pc : js_debugger_current_pc(ctx);
  int repeated = check_frame == info->last_check_frame && check_pc == info->last_check_pc;
  info->last_check_frame = check_frame;
  info->last_check_pc = check_pc;

  int at_breakpoint = js_debugger_check_breakpoint(ctx, info->breakpoints_dirty_counter, cur_pc);
  if(at_breakpoint && (repeated || !js_debugger_breakpoint_wanted(ctx, cur_pc)))
    at_breakpoint = 0;
  const char* stop_reason = "breakpoint";
  if(!at_breakpoint && !repeated && info->has_function_breakpoints && js_debugger_function_breakpoint_wanted(info, ctx, js_debugger_entry_function_name(ctx, cur_pc))) {
    at_breakpoint = 1;
    stop_reason = "function breakpoint";
  }
  if(at_breakpoint) {
    // reaching a breakpoint resets any existing stepping.
    // a stop at the entry check: the opcode check that follows is the same position
    if(!cur_pc) {
      info->insn_frame = check_frame;
      info->insn_pc = check_pc;
    }
    info->stepping = 0;
    info->is_paused = 1;
    js_send_stopped_event(info, stop_reason);
  } else if(info->stepping && !insn_mode && !step_suspended) {
    if(info->stepping == JS_DEBUGGER_STEP_CONTINUE) {
      // continue needs to proceed over the existing statement (which may be multiple ops)
      // once any change in location is detecting, turn off stepping.
      // since reaching here after performing the check above, that is in fact the case.
      // turn off stepping.
      info->stepping = 0;
    } else if(info->stepping == JS_DEBUGGER_STEP_IN) {
      int depth = js_debugger_stack_depth(ctx);
      // break if the stack is deeper
      // or
      // break if the depth is the same, but the location has changed
      // or
      // break if the stack unwinds
      if(info->step_depth == depth) {
        struct JSDebuggerLocation location = js_debugger_current_location(ctx, cur_pc);
        if(location.filename == info->step_over.filename && location.line == info->step_over.line && location.column == info->step_over.column)
          goto done;
      }
      info->stepping = 0;
      info->is_paused = 1;
      js_send_stopped_event(info, "stepIn");
    } else if(info->stepping == JS_DEBUGGER_STEP_OUT) {
      int depth = js_debugger_stack_depth(ctx);
      if(depth >= info->step_depth)
        goto done;
      info->stepping = 0;
      info->is_paused = 1;
      js_send_stopped_event(info, "stepOut");
    } else if(info->stepping == JS_DEBUGGER_STEP) {
      struct JSDebuggerLocation location = js_debugger_current_location(ctx, cur_pc);
      // to step over, need to make sure the location changes,
      // and that the location change isn't into a function call (deeper stack).
      if((location.filename == info->step_over.filename && location.line == info->step_over.line && location.column == info->step_over.column) || js_debugger_stack_depth(ctx) > info->step_depth)
        goto done;
      info->stepping = 0;
      info->is_paused = 1;
      js_send_stopped_event(info, "step");
    } else {
      // ???
      info->stepping = 0;
    }
  }

  // if not paused, we ought to peek at the stream
  // and read it without blocking until all data is consumed.
  if(!info->is_paused) {
    // only peek at the stream every now and then.
    if(info->peek_ticks++ < 10000 && !info->should_peek)
      goto done;

    info->peek_ticks = 0;
    info->should_peek = 0;

    // continue peek/reading until there's nothing left.
    // breakpoints may arrive outside of a debugger pause.
    // once paused, fall through to handle the pause.
    while(!info->is_paused) {
      int peek = info->transport_peek(info->transport_udata);
      if(peek < 0)
        goto fail;
      if(peek == 0)
        goto done;
      if(!js_process_debugger_messages(info, cur_pc))
        goto fail;
    }
  }

process:
  if(js_process_debugger_messages(info, cur_pc))
    goto done;

fail:
  js_debugger_free(JS_GetRuntime(ctx), info);
done:
  info->can_return = 0;
  info->is_debugging = 0;
  info->ctx = NULL;
  js_debugger_update_checks(JS_GetRuntime(ctx));
}

/* at runtime teardown only: attaching must keep what was collected before */
void
js_debugger_free_sources(JSRuntime* rt, JSDebuggerInfo* info) {
  if(info->has_sources) {
    JS_FreeValueRT(rt, info->sources);
    info->has_sources = 0;
  }
}

void
js_debugger_free(JSRuntime* rt, JSDebuggerInfo* info) {
  if(info->has_last_exception) {
    JS_FreeValueRT(rt, info->last_exception);
    info->has_last_exception = 0;
  }
  info->exception_pending = 0;
  js_debugger_watches_free(rt, info);
  if(info->has_instruction_breakpoints) {
    JS_FreeValueRT(rt, info->instruction_breakpoints);
    info->has_instruction_breakpoints = 0;
  }
  if(!info->transport_close)
    return;

  // don't use the JSContext because it might be in a funky state during teardown.
  const char* terminated = "{\"type\":\"event\",\"event\":{\"type\":\"terminated\"}}";
  js_transport_write_message_newline(info, terminated, strlen(terminated));

  info->transport_close(rt, info->transport_udata);

  info->transport_read = NULL;
  info->transport_write = NULL;
  info->transport_peek = NULL;
  info->transport_close = NULL;

  if(info->message_buffer) {
    js_free_rt(rt, info->message_buffer);
    info->message_buffer = NULL;
    info->message_buffer_length = 0;
  }

  JS_FreeValue(info->debugging_ctx, info->breakpoints);
  if(info->has_function_breakpoints) {
    JS_FreeValue(info->debugging_ctx, info->function_breakpoints);
    info->has_function_breakpoints = 0;
  }

  JS_FreeContext(info->debugging_ctx);
  info->debugging_ctx = NULL;
  info->has_stop_points = 0;
  js_debugger_update_checks(rt);
}

void
js_debugger_attach(JSContext* ctx, size_t (*transport_read)(void* udata, char* buffer, size_t length), size_t (*transport_write)(void* udata, const char* buffer, size_t length), size_t (*transport_peek)(void* udata), void (*transport_close)(JSRuntime* rt, void* udata), void* udata) {
  JSRuntime* rt = JS_GetRuntime(ctx);
  JSDebuggerInfo* info = js_debugger_info(rt);
  js_debugger_free(rt, info);

  info->debugging_ctx = JS_NewContext(rt);
  info->transport_read = transport_read;
  info->transport_write = transport_write;
  info->transport_peek = transport_peek;
  info->transport_close = transport_close;
  info->transport_udata = udata;

  JSContext* original_ctx = info->ctx;
  info->ctx = ctx;

  js_send_stopped_event(info, "entry");

  info->breakpoints = JS_NewObject(info->debugging_ctx);
  info->is_paused = 1;

  js_process_debugger_messages(info, NULL);

  info->ctx = original_ctx;
}

int
js_debugger_is_transport_connected(JSRuntime* rt) {
  return js_debugger_info(rt)->transport_close != NULL;
}

/* notice a message without waiting for the counters; the next opcode check
   reads it, where the pc is known */
void
js_debugger_poll_transport(JSContext* ctx) {
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));

  if(!info->transport_close || info->is_debugging || info->debugging_ctx == ctx)
    return;
  /* an error counts as a message: the check that reads it detaches */
  if(info->should_peek || info->transport_peek(info->transport_udata)) {
    info->should_peek = 1;
    js_debugger_update_checks(JS_GetRuntime(ctx));
  }
}

static uint64_t
js_debugger_time_ms(void) {
#ifdef _WIN32
  return GetTickCount64();
#else
  struct timespec ts;

#ifdef CLOCK_MONOTONIC_COARSE
  clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return (uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

/* a program that waits in native calls runs too little code to reach the
   counters: look when one returns, at most every 10 ms */
void
js_debugger_poll_native(JSContext* ctx) {
  JSDebuggerInfo* info = js_debugger_info(JS_GetRuntime(ctx));
  uint64_t now = js_debugger_time_ms();

  if(now - info->native_poll_ms >= 10) {
    info->native_poll_ms = now;
    js_debugger_poll_transport(ctx);
  }
}

void
js_debugger_cooperate(JSContext* ctx) {
  js_debugger_info(JS_GetRuntime(ctx))->should_peek = 1;
}
