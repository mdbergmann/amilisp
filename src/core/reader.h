#ifndef CL_READER_H
#define CL_READER_H

#include "types.h"
#include "readtable.h"

/*
 * S-expression reader (parser).
 * Reads from platform I/O, returns CL_Obj.
 * Supports: lists, dotted pairs, atoms, integers, strings, characters,
 *           ' (quote), ` (quasiquote), , (unquote), ,@ (unquote-splicing),
 *           #' (function), ; (line comments)
 */

/* Read one S-expression, return CL_NIL on EOF */
CL_Obj cl_read(void);

/* Read one S-expression from a CL_Stream object */
CL_Obj cl_read_from_stream(CL_Obj stream);

/* Read a standard "..." string from STREAM (opening quote already consumed).
 * Backs the callable returned by GET-MACRO-CHARACTER for the built-in #\". */
CL_Obj cl_read_standard_string_from_stream(CL_Obj stream);

/* What the standard reader macro of `ch` -- one of ( ) ' ; ` , # -- does with
 * STREAM once the character itself has been read.  Sets cl_mv_count to 0 when
 * the macro yields no object (a comment, a false #+). */
CL_Obj cl_read_standard_macro_from_stream(CL_Obj stream, int ch);

/* Read from a string buffer (backward-compatible convenience) */
typedef struct {
    const char *buf;
    int pos;
    int len;
    int line;          /* Current line number (1-based) */
} CL_ReadStream;

CL_Obj cl_read_from_string(CL_ReadStream *stream);

/* Check if last read hit EOF (for load loop) */
int cl_reader_eof(void);

/* Source location tracking */

/* Source location table: maps cons cell offsets to line numbers.
 * Fixed-size hash table — entries overwrite on collision.  An entry lives
 * in the slot its KEY hashes to, so a collector that moves a cons must
 * re-home the entry, not just rewrite its key (gc_srcloc_forward). */
#define CL_SRCLOC_SIZE 2048
#define CL_SRCLOC_INDEX(obj) (((uint32_t)(obj) >> 2) % CL_SRCLOC_SIZE)

typedef struct {
    CL_Obj cons_obj;   /* Arena offset of cons cell (key) */
    uint16_t line;     /* Line number */
    uint16_t file_id;  /* File identifier (0 = REPL, 1+ = load files) */
} CL_SrcLoc;

extern CL_SrcLoc cl_srcloc_table[CL_SRCLOC_SIZE];

/* Look up source line for a cons cell. Returns 0 if not found. */
int cl_srcloc_lookup(CL_Obj cons_obj);

void cl_reader_init(void);

/* Reset reader line counter to 1 (call before reading a new file) */
void cl_reader_reset_line(void);

/* Get current reader line number (for save/restore across nested loads) */
int cl_reader_get_line(void);

/* Set reader line number (for restoring after nested load) */
void cl_reader_set_line(int line);

#endif /* CL_READER_H */
