#ifndef QUICKJS_DEBUGGER_H
#define QUICKJS_DEBUGGER_H

#undef NDEBUG

#include "quickjs.h"
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

// a lexical scope of a function: its source range (line and column from 1,
// the end excluded) and the last variable visible in it
typedef struct JSDebuggerScope {
  uint32_t start_line, start_col, end_line, end_col;
  int first;
} JSDebuggerScope;

typedef struct JSDebuggerFunctionInfo {
  // same length as byte_code_buf.
  uint8_t* breakpoints;
  uint32_t dirty;
  int last_line_num;
  // of a module function: the offset of its first opcode past the prologue
  uint32_t body_pc;
  // only where a block has variables of its own, else NULL
  JSDebuggerScope* scopes;
  int scope_count;
} JSDebuggerFunctionInfo;

typedef struct JSDebuggerLocation {
  JSAtom filename;
  int line;
  int column;
} JSDebuggerLocation;

#define JS_DEBUGGER_STEP 1
#define JS_DEBUGGER_STEP_IN 2
#define JS_DEBUGGER_STEP_OUT 3
#define JS_DEBUGGER_STEP_CONTINUE 4
/* by instruction: over calls (next) and into them (stepIn), granularity "instruction" */
#define JS_DEBUGGER_STEP_INSN 5
#define JS_DEBUGGER_STEP_INSN_IN 6

typedef struct JSDebuggerInfo {
  // JSContext that is used to for the JSON transport and debugger state.
  JSContext* ctx;
  JSContext* debugging_ctx;

  int attempted_connect;
  // the environment asks for a debugger: 0 not looked yet, 1 yes, -1 no
  int wanted_env;
  int attempted_wait;
  int peek_ticks;
  int should_peek;
  uint64_t native_poll_ms; /* last look for a message after a native call */
  char* message_buffer;
  int message_buffer_length;
  int is_debugging;
  int is_paused;

  size_t (*transport_read)(void* udata, char* buffer, size_t length);
  size_t (*transport_write)(void* udata, const char* buffer, size_t length);
  size_t (*transport_peek)(void* udata);
  void (*transport_close)(JSRuntime* rt, void* udata);
  void* transport_udata;

  JSValue breakpoints;
  /* source text of compiled scripts/modules by file name (see js_debugger_keep_source) */
  int has_sources;
  JSValue sources;
  /* function breakpoints: array of {name, condition, hitCondition, hits} */
  int has_function_breakpoints;
  JSValue function_breakpoints;
  int exception_breakpoint;
  /* frame and pc of the previous check: the first opcode of a function is checked twice */
  void* last_check_frame;
  const uint8_t* last_check_pc;
  /* stop only on exceptions nothing will catch (decided while unwinding) */
  int exception_uncaught_only;
  /* a throw was seen and it is not known yet whether it is caught */
  int exception_pending;
  /* the exception of the last exception stop (for exceptionInfo) */
  int has_last_exception;
  JSValue last_exception;
  uint32_t breakpoints_dirty_counter;
  int stepping;
  JSDebuggerLocation step_over;
  int step_depth;
  // frame (JSStackFrame*, an async function keeps the same one across awaits) a step started in
  void* step_frame;
  // set by OP_await: the frame that is suspending
  void* awaiting_frame;
  // the stepped frame awaited: ignore stepping until it is resumed
  int step_wait;
  // stepIn with a target: run until the call op at step_target_offset of step_target_frame, then step in
  void* step_target_frame;
  int step_target_offset;
  /* the opcode the previous check was for: grouped case labels (push_0..push_7, get_loc0..3, ...) run the check once per label */
  void* insn_frame;
  const uint8_t* insn_pc;
  /* instruction breakpoints: array of {filename, function, line, offset, condition, hitCondition, hits} */
  int has_instruction_breakpoints;
  JSValue instruction_breakpoints;
  /* data breakpoints (watched own properties, found by comparing a snapshot at every check) */
  struct JSDebuggerWatch* watches;
  int watch_count;
  uint32_t watch_next_id;
  /* [{dataId, old, new}] of the watches behind the current 'data breakpoint' stop */
  JSValue watch_hits;
  int has_watch_hits;
  /* forceReturn: the interpreter leaves this frame with return_value at its next opcode */
  void* return_frame;
  JSValue return_value;
  int can_return; /* stopped in a check of the interpreter, not on an exception */
  /* line, function or instruction breakpoints are set */
  int has_stop_points;
  /* the interpreter checks before every opcode (see js_debugger_update_checks) */
  int checks;
} JSDebuggerInfo;

void js_debugger_new_context(JSContext* ctx);
void js_debugger_free_context(JSContext* ctx);
void js_debugger_check(JSContext* ctx, const uint8_t* pc);
void js_debugger_exception(JSContext* ctx, JSValueConst exception);
void js_debugger_exception_stop(JSContext* ctx, JSValueConst exception);
void js_debugger_poll_signal(JSContext* ctx);
void js_debugger_poll_transport(JSContext* ctx);
void js_debugger_poll_native(JSContext* ctx);
void js_debugger_keep_source(JSContext* ctx, const char* filename, const char* input, size_t input_len);
void js_debugger_free(JSRuntime* rt, JSDebuggerInfo* info);
void js_debugger_free_sources(JSRuntime* rt, JSDebuggerInfo* info);

void
js_debugger_attach(JSContext* ctx,
                   size_t (*transport_read)(void* udata, char* buffer, size_t length),
                   size_t (*transport_write)(void* udata, const char* buffer, size_t length),
                   size_t (*transport_peek)(void* udata),
                   void (*transport_close)(JSRuntime* rt, void* udata),
                   void* udata);
void js_debugger_connect(JSContext* ctx, const char* address);
void js_debugger_wait_connection(JSContext* ctx, const char* address);
int js_debugger_is_transport_connected(JSRuntime* rt);

JSValue js_debugger_file_breakpoints(JSContext* ctx, const char* path);
void js_debugger_cooperate(JSContext* ctx);

// begin internal api functions
// these functions all require access to quickjs internal structures.

JSDebuggerInfo* js_debugger_info(JSRuntime* rt);
void js_debugger_update_checks(JSRuntime* rt);

// this may be able to be done with an Error backtrace,
// but would be clunky and require stack string parsing.
uint32_t js_debugger_stack_depth(JSContext* ctx);
void* js_debugger_current_frame(JSContext* ctx);
const uint8_t* js_debugger_current_pc(JSContext* ctx);

// lines in [from,to] of the functions known for that file (frames, modules, their nested functions) that have code: [{line}]
JSValue js_debugger_breakpoint_locations(JSContext* ctx, const char* path, int from, int to);
// call sites on the line of a frame (0 = top, at cur_pc): [{id (pc offset), line, label}]
JSValue js_debugger_step_in_targets(JSContext* ctx, int frame, const uint8_t* cur_pc);
// offset of the opcode just fetched (cur_pc, or the frame's pc when NULL) in its function
int js_debugger_pc_offset(JSContext* ctx, const uint8_t* cur_pc);
// the contexts of the runtime: [{id, name}] (id as in ThreadEvent)
JSValue js_debugger_contexts(JSContext* ctx);
JSValue js_debugger_disassemble(JSContext* ctx, int frame, const uint8_t* cur_pc);
int js_debugger_function_identity(JSContext* ctx, JSAtom* filename, JSAtom* name, int* line);
int js_debugger_memory(JSContext* ctx, JSValueConst obj, uint8_t** pdata, size_t* plen);
int js_debugger_can_return(JSContext* ctx);
int js_debugger_watch_read(JSContext* ctx, JSValueConst obj, JSAtom atom, JSValue* out);
int js_debugger_same_value(JSContext* ctx, JSValueConst a, JSValueConst b);

// array of {name, native} of the modules loaded in the context
JSValue js_debugger_modules(JSContext* ctx);

// name of the function whose first opcode is at cur_pc (JS_ATOM_NULL if not at a function entry)
JSAtom js_debugger_entry_function_name(JSContext* ctx, const uint8_t* cur_pc);
JSValue js_debugger_build_backtrace(JSContext* ctx, const uint8_t* cur_pc);
JSDebuggerLocation js_debugger_current_location(JSContext* ctx, const uint8_t* cur_pc);

// checks to see if a breakpoint exists on the current pc.
// calls back into js_debugger_file_breakpoints.
// the frame only learns its pc at calls and throws; a stop needs it for eval
void js_debugger_set_pc(JSContext* ctx, const uint8_t* cur_pc);
// whether a debugger is attached or asked for by the environment
int js_debugger_wanted(JSContext* ctx);
// whether the current function is at the prologue of a module
int js_debugger_in_prologue(JSContext* ctx, const uint8_t* cur_pc);
int js_debugger_check_breakpoint(JSContext* ctx, uint32_t current_dirty, const uint8_t* cur_pc);

JSValue js_debugger_local_variables(JSContext* ctx, int stack_index);
JSValue js_debugger_closure_variables(JSContext* ctx, int stack_index);

// evaluates an expression at any stack frame. JS_Evaluate* only evaluates at the top frame.
JSValue js_debugger_evaluate(JSContext* ctx, int stack_index, JSValue expression);

// end internal api functions

#ifdef __cplusplus
}
#endif

#endif
