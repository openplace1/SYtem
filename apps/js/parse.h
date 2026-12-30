#ifndef JS_PARSE_H
#define JS_PARSE_H

/* The parser makes a tree of the whole script with its scopes; the compiler resolves names in
   it and turns it into code. Both use blocks of an arena: the script has a chain of blocks and
   each function one of its own, which the compiler frees once the function has its code, so
   a big script does not hold its whole tree and all its code at once. */

#include "js/engine.h"
#include "js/jump.h"

/* Tokens: characters stand for themselves, the others follow */
enum
{
    T_EOF = 0,
    T_IDENT = 256, /* also keywords: see token_t.keyword */
    T_PRIVATE,     /* #name */
    T_NUMBER,
    T_BIGINT,
    T_STRING,
    T_TEMPLATE, /* a part of a template: `...${ or }...${ or }...` */
    T_REGEXP,
    T_ARROW, /* => */
    T_ELLIPSIS,
    T_EQ, /* == */
    T_NE,
    T_STRICT_EQ,
    T_STRICT_NE,
    T_LE,
    T_GE,
    T_AND, /* && */
    T_OR,
    T_NULLISH,  /* ?? */
    T_OPTIONAL, /* ?. */
    T_INC,
    T_DEC,
    T_SHL,
    T_SAR,
    T_SHR,
    T_POW,
    /* Assignments, in the order of their operators */
    T_ASSIGN_ADD,
    T_ASSIGN_SUB,
    T_ASSIGN_MUL,
    T_ASSIGN_DIV,
    T_ASSIGN_MOD,
    T_ASSIGN_POW,
    T_ASSIGN_SHL,
    T_ASSIGN_SAR,
    T_ASSIGN_SHR,
    T_ASSIGN_BITAND,
    T_ASSIGN_BITOR,
    T_ASSIGN_BITXOR,
    T_ASSIGN_AND,
    T_ASSIGN_OR,
    T_ASSIGN_NULLISH
};

/* Reserved words; contextual ones are compared by their atoms */
enum
{
    K_NONE,
    K_AWAIT,
    K_BREAK,
    K_CASE,
    K_CATCH,
    K_CLASS,
    K_CONST,
    K_CONTINUE,
    K_DEBUGGER,
    K_DEFAULT,
    K_DELETE,
    K_DO,
    K_ELSE,
    K_ENUM,
    K_EXPORT,
    K_EXTENDS,
    K_FALSE,
    K_FINALLY,
    K_FOR,
    K_FUNCTION,
    K_IF,
    K_IMPORT,
    K_IN,
    K_INSTANCEOF,
    K_NEW,
    K_NULL,
    K_RETURN,
    K_SUPER,
    K_SWITCH,
    K_THIS,
    K_THROW,
    K_TRUE,
    K_TRY,
    K_TYPEOF,
    K_VAR,
    K_VOID,
    K_WHILE,
    K_WITH,
    K_YIELD,
    /* Reserved in strict code */
    K_IMPLEMENTS,
    K_INTERFACE,
    K_LET,
    K_PACKAGE,
    K_PRIVATE,
    K_PROTECTED,
    K_PUBLIC,
    K_STATIC,
    K_COUNT
};

typedef struct
{
    int type;
    int keyword;  /* of identifiers without escapes */
    bool escaped; /* an identifier or keyword written with \u */
    bool newline_before;
    bool octal;          /* a string with an octal escape, a legacy octal number */
    bool template_tail;  /* T_TEMPLATE: ends with ` */
    uint32_t start, end; /* bytes of the source */
    value_t value;       /* identifiers: an atom; strings, numbers, cooked templates */
    value_t raw;         /* templates: the raw string; regexps: the flags */
} token_t;

/* The tree */

typedef enum
{
    /* Expressions */
    N_NUMBER,
    N_STRING,
    N_BIGINT,
    N_TEMPLATE, /* a: parts (N_STRING with raw in value2), b: expressions */
    N_TAGGED,   /* a: tag, b: N_TEMPLATE */
    N_REGEXP,   /* value: pattern, value2: flags */
    N_IDENT,
    N_PRIVATE_NAME, /* #x in member expressions and #x in o */
    N_THIS,
    N_SUPER,
    N_NULL,
    N_TRUE,
    N_FALSE,
    N_ARRAY,          /* a: elements, N_HOLE and N_SPREAD among them */
    N_OBJECT,         /* a: N_PROPERTY */
    N_PROPERTY,       /* op: PROP_; a: key, b: value */
    N_FUNCTION,       /* function: the expression or declaration */
    N_CLASS,          /* class */
    N_MEMBER,         /* a.b: a object, value the name */
    N_INDEX,          /* a[b] */
    N_PRIVATE_MEMBER, /* a.#b: b N_PRIVATE_NAME */
    N_CALL,           /* a callee, b arguments */
    N_NEW,
    N_CHAIN,   /* a?.b...: a the whole chain; optional links have FLAG_OPTIONAL */
    N_UNARY,   /* op: a token */
    N_UPDATE,  /* op: T_INC or T_DEC; FLAG_PREFIX */
    N_BINARY,  /* op: a token */
    N_LOGICAL, /* op: T_AND, T_OR, T_NULLISH */
    N_CONDITIONAL,
    N_ASSIGN,   /* op: '=' or the token of a compound assignment */
    N_SEQUENCE, /* a: list */
    N_YIELD,    /* a or 0; FLAG_DELEGATE */
    N_AWAIT,
    N_SPREAD,
    N_HOLE,
    N_NEW_TARGET,
    N_IMPORT_META,
    N_IMPORT_CALL,
    N_PRIVATE_IN, /* a: N_PRIVATE_NAME, b: object */
    /* Patterns */
    N_ARRAY_PATTERN,  /* a: elements: N_HOLE, targets, N_DEFAULT, N_REST */
    N_OBJECT_PATTERN, /* a: N_PROPERTY (b: target or N_DEFAULT), N_REST */
    N_DEFAULT,        /* a target, b initializer */
    N_REST,
    /* Statements */
    N_VAR,        /* op: K_VAR, K_LET, K_CONST; a: N_DECLARATOR */
    N_DECLARATOR, /* a target, b initializer */
    N_EXPRESSION,
    N_BLOCK, /* a: statements; scope */
    N_EMPTY,
    N_IF,
    N_FOR,    /* a init, b test, c update, d body; scope */
    N_FOR_IN, /* a left, b right, d body; op: K_IN, 'o' of, 'a' await of; scope */
    N_WHILE,
    N_DO,       /* a body, b test */
    N_CONTINUE, /* value: label or 0 */
    N_BREAK,
    N_RETURN,
    N_WITH,
    N_SWITCH, /* a discriminant, b: N_CASE; scope */
    N_CASE,   /* a test or 0 for default, b: statements */
    N_LABEL,  /* value: label, a: statement */
    N_THROW,
    N_TRY, /* a block, b catch parameter, c catch block, d finally; scope of catch */
    N_DEBUGGER,
    N_EXPORT_DEFAULT, /* export default of an expression: a; binding: the *default* one */
    N_SCRIPT          /* a: statements */
} node_kind_t;

/* Kinds of properties */
enum
{
    PROP_INIT,      /* key: value */
    PROP_SHORTHAND, /* key */
    PROP_METHOD,
    PROP_GET,
    PROP_SET,
    PROP_SPREAD,      /* ...value */
    PROP_PROTO,       /* __proto__: value */
    PROP_FIELD,       /* classes: key = value */
    PROP_STATIC_BLOCK /* classes: static { } */
};

/* Flags of nodes */
#define FLAG_OPTIONAL 1u /* ?. before this link */
#define FLAG_PREFIX 2u
#define FLAG_DELEGATE 4u
#define FLAG_COMPUTED 8u /* [key] */
#define FLAG_STATIC 16u
#define FLAG_PARENS 32u /* written in parentheses */
#define FLAG_DECLARATION 64u
#define FLAG_PRIVATE 128u /* class elements with #names */
#define FLAG_ANONYMOUS_DEFAULT 256u
#define FLAG_DIRECTIVE 512u       /* "use strict" and friends */
#define FLAG_SHORTHAND_INIT 1024u /* {a = 1} outside patterns: an error unless it becomes one */
#define FLAG_TAIL 2048u           /* a spread followed by a comma */
#define FLAG_OCTAL 4096u          /* a directive with an octal escape */
#define FLAG_DIRECT_EVAL 8192u    /* a call of eval that may be direct */

typedef struct binding binding_t;
typedef struct scope scope_t;
typedef struct function_info function_info_t;
typedef struct class_info class_info_t;

typedef struct
{
    struct arena_block *blocks; /* the newest first */
    uint8_t *free_at;
    uint32_t free_left;
    uint32_t next_size; /* of the next block */
} arena_chain_t;

/* Big scripts have millions of nodes, so fields that no kind uses together share room */
typedef struct node
{
    uint8_t kind;
    uint16_t flags;
    int op;
    uint32_t start, end;
    struct node *a, *b, *c;
    union
    {
        struct node *d;
        struct node *next_function; /* N_FUNCTION: function declarations of a scope */
    };
    struct node *next; /* in lists */
    value_t value;
    union
    {
        struct
        {
            scope_t *scope;
            binding_t *binding; /* identifiers: what the name resolves to, or 0 for globals */
        };
        value_t value2; /* N_REGEXP: its flags; parts of templates: the raw text */
    };
    union
    {
        function_info_t *function;
        class_info_t *class_info; /* N_CLASS */
    };
} node_t;

/* Scopes and bindings */

typedef enum
{
    B_VAR,
    B_LET,
    B_CONST,
    B_CLASS,    /* the inner name of a class: const */
    B_FUNCTION, /* a function declaration: like var at the top, like let in blocks */
    B_PARAMETER,
    B_CATCH,
    B_CALLEE,  /* the name of a function expression: assignments do nothing or throw */
    B_PRIVATE, /* #name in a class */
    B_SPECIAL  /* this, new.target, the home object, the callee: hidden */
} binding_kind_t;

struct binding
{
    binding_t *next;
    binding_t *same_hash; /* the next in its slot of the scope's index */
    value_t name;
    uint8_t kind;
    bool captured;        /* by inner functions or direct eval */
    bool annex_b;         /* a function in a block that also has a var at the top */
    uint8_t private_kind; /* B_PRIVATE: 0 field, 1 method, 2 getter, 3 setter, 4 accessor pair */
    bool is_static;
    int32_t slot;      /* in the frame, -1 until the compiler gives one */
    uint32_t ready_at; /* lexical bindings: where the declaration ends */
    uint8_t outer;     /* bindings of the caller of eval: 1 its slot, 2 its upvalue */
    scope_t *scope;
    node_t *declaration; /* functions: their N_FUNCTION */
};

typedef enum
{
    SCOPE_FUNCTION, /* parameters, and var of functions with simple parameters */
    SCOPE_BODY,     /* var of functions with other parameters */
    SCOPE_BLOCK,
    SCOPE_CATCH,
    SCOPE_CLASS,
    SCOPE_SCRIPT, /* lexical declarations of a script */
    SCOPE_WITH    /* the body of with: names go by the object first */
} scope_kind_t;

struct scope
{
    scope_t *parent;
    function_info_t *function;
    binding_t *bindings;
    uint8_t kind;
    bool has_captured;           /* closes upvalues when it ends */
    bool has_eval;               /* direct eval inside: names of outer scopes stay reachable */
    bool switch_body;            /* cases may jump over its declarations */
    binding_t *with_binding;     /* SCOPE_WITH: the hidden binding of the object */
    struct name_list *var_names; /* var declared in this scope or through it */
    /* Big scopes, such as the top of a bundled script with thousands of names, find names
       through an index: slots of chains by a hash of the name, made from SCOPE_INDEX_FROM on */
    binding_t **index;
    uint32_t index_mask;
    uint32_t binding_count;
    struct name_list **var_index;
    uint32_t var_index_mask;
    uint32_t var_count;
    node_t *functions; /* function declarations to set up at its start (by next_function) */
};

typedef struct name_list
{
    struct name_list *next;
    struct name_list *same_hash;
    value_t name;
} name_list_t;

/* Modules: what their import and export declarations say */
enum
{
    ENTRY_IMPORT,   /* local, request, import_name (V_UNDEFINED for the namespace) */
    ENTRY_EXPORT,   /* export_name of local */
    ENTRY_INDIRECT, /* export_name of import_name of request (V_UNDEFINED: its namespace) */
    ENTRY_STAR      /* export * from request */
};

typedef struct module_entry
{
    struct module_entry *next;
    uint8_t kind;
    bool not_local;  /* export { a } with a string or a reserved word, valid only with from */
    int32_t request; /* -1 while the from of the declaration is still to come */
    value_t export_name, import_name, local_name; /* atoms */
    binding_t *local;
    uint32_t at;
} module_entry_t;

typedef struct module_request
{
    struct module_request *next;
    value_t specifier, type; /* atoms; type V_UNDEFINED without with { type: ... } */
} module_request_t;

struct function_info
{
    function_info_t *parent;
    node_t *node;        /* N_FUNCTION or N_CLASS (for its field initializer) */
    node_t *params;      /* list: targets, N_DEFAULT, N_REST */
    node_t *body;        /* list of statements; or an expression with FUNCTION_EXPRESSION */
    scope_t *scope;      /* parameters */
    scope_t *body_scope; /* var declarations, the same as scope with simple parameters */
    value_t name;        /* an atom or the empty string */
    uint32_t flags;      /* FUNCTION_ */
    uint32_t start, end; /* of the source */
    uint32_t param_count;
    binding_t *this_binding, *new_target_binding, *home_binding, *callee_binding;
    binding_t *arguments_binding;
    binding_t *self_binding;  /* the name of a function expression */
    class_info_t *class_info; /* constructors and field initializers: their class */
    node_t *annex_b;          /* function declarations in blocks of sloppy code */
    uint32_t chain;           /* its chain of the arena + 1; 0: it uses its parent's */
    /* Compiling */
    void *compiler;
};

#define FUNCTION_ARROW 1u
#define FUNCTION_ASYNC 2u
#define FUNCTION_GENERATOR 4u
#define FUNCTION_METHOD 8u
#define FUNCTION_GETTER 16u
#define FUNCTION_SETTER 32u
#define FUNCTION_CONSTRUCTOR 64u /* of a class */
#define FUNCTION_DERIVED 128u
#define FUNCTION_STRICT 256u
#define FUNCTION_SIMPLE 512u      /* simple parameter list */
#define FUNCTION_EXPRESSION 1024u /* an arrow with an expression body */
#define FUNCTION_USES_THIS 2048u
#define FUNCTION_USES_ARGUMENTS 4096u
#define FUNCTION_EVAL 8192u /* contains direct eval */
#define FUNCTION_SUPER_PROPERTY 16384u
#define FUNCTION_SUPER_CALL 32768u
#define FUNCTION_NEW_TARGET 65536u
#define FUNCTION_FIELDS 131072u      /* the initializer of instance fields */
#define FUNCTION_STATIC_INIT 262144u /* static fields and blocks */
#define FUNCTION_SCRIPT 524288u
#define FUNCTION_EVAL_CODE 1048576u
#define FUNCTION_DECLARATION 2097152u
#define FUNCTION_DUPLICATE_PARAMS 4194304u
#define FUNCTION_USE_STRICT 8388608u     /* has the directive itself */
#define FUNCTION_WITH 16777216u          /* contains with */
#define FUNCTION_STRICT_BEFORE 33554432u /* strict from the code around it */
#define FUNCTION_DEFAULT_CONSTRUCTOR 67108864u

struct class_info
{
    node_t *name;             /* N_IDENT or 0 */
    node_t *heritage;         /* extends, or 0 */
    node_t *constructor;      /* N_FUNCTION, or 0 for the default one */
    node_t *elements;         /* N_PROPERTY: methods, accessors, fields, static blocks */
    scope_t *scope;           /* the class name and private names */
    function_info_t *fields;  /* initializer of instance fields, or 0 */
    function_info_t *statics; /* initializer of static fields and blocks, or 0 */
    binding_t *name_binding;
    bool has_private_methods;
};

/* The parser */

typedef struct
{
    js_t *js;
    const compile_t *input;
    const uint8_t *source;
    uint32_t length;
    uint32_t at;   /* of the lexer */
    token_t token; /* the current one */
    token_t previous;
    bool strict;
    bool module;
    /* Where the parser is */
    function_info_t *function;
    scope_t *scope;
    uint32_t depth;
    void *labels; /* label_t of the statements around */
    uint32_t loop_depth, switch_depth;
    bool in_class_field;
    bool in_parameters;
    bool allow_in;
    bool await_seen, yield_seen;   /* inside parameters of arrows */
    uint32_t first_error_position; /* of patterns that may become valid */
    /* Trying whether ( starts an arrow function: the tries around, and where it was not one, so
       that nested parentheses are not tried again and again */
    uint32_t speculating;
    uint32_t *not_arrows; /* a hash set of offsets + 1 on the heap */
    uint32_t not_arrow_capacity, not_arrow_count;
    /* The arena: the chain of the script and those of functions, which can move */
    arena_chain_t arena;
    arena_chain_t *chains;
    uint32_t chain_count, chain_capacity;
    uint32_t last_chain; /* where the last allocation went: 0 the script's, else chain + 1 */
    /* Compiling */
    value_t source_name;
    void *active;          /* the innermost function being compiled */
    scope_t *eval_outer;   /* direct eval: the names of the caller */
    binding_t *eval_this;  /* direct eval in an arrow: this of the function around it */
    scope_t *top_block;    /* sloppy eval of global code: its lexical names */
    uint32_t *line_starts; /* offsets where lines start, for lex_line */
    /* The last column lex_line counted: minified scripts are one long line, and counting
       each column from its start again would take time that grows with the square */
    uint32_t column_line, column_at, column_value;
    uint32_t line_count;
    /* Errors */
    js_jump_t jump;
    value_t error; /* a SyntaxError */
    uint32_t error_at;
    /* Atoms of contextual words */
    bool default_export;
    /* Modules */
    module_entry_t *entries, **entries_end;
    module_request_t *requests, **requests_end;
    uint32_t request_count, entry_count;
    name_list_t *exported;
    binding_t *meta_binding; /* import.meta, a hidden binding of the module */
    value_t a_default_binding, a_type, a_assert;
    value_t a_constructor_private;
    value_t a_let, a_static, a_yield, a_await, a_async, a_of, a_get, a_set, a_as, a_from, a_target,
        a_meta, a_arguments, a_eval, a_constructor, a_prototype, a_proto, a_use_strict,
        a_implements_unused;
    /* The string builders the lexer is filling: parse_error jumps out of the lexer and frees
       them (tools/fuzz/regress/js) */
    builder_t *held[2];
} parser_t;

void *arena_alloc(parser_t *p, uint32_t size);
void arena_free(parser_t *p);
/* A new chain for a function that parse_program or function_begin did not make */
void arena_chain_new(parser_t *p, function_info_t *f);
/* Frees the chain of a function the compiler is done with */
void arena_chain_free(parser_t *p, function_info_t *f);
_Noreturn void parse_error(parser_t *p, uint32_t at, const char *format, ...);
void lex_init(parser_t *p);
void lex_next(parser_t *p);          /* the next token into p->token */
void lex_regexp(parser_t *p);        /* the current / or /= starts a regular expression */
void lex_template_more(parser_t *p); /* the current } goes on with a template */
uint32_t lex_line(parser_t *p, uint32_t at, uint32_t *column);
bool lex_peek_newline(parser_t *p);      /* a line terminator before the next token? */
int lex_peek(parser_t *p, token_t *out); /* the token after the current one */

node_t *parse_program(parser_t *p);
binding_t *binding_add(parser_t *p, scope_t *s, value_t name, binding_kind_t kind);
/* The binding of a name declared right in the scope, 0 when there is none */
binding_t *scope_lookup(scope_t *s, value_t name);
/* Early errors of regular expression literals, in regexp.c */
void regexp_check(parser_t *p, node_t *n);
node_t *node_new(parser_t *p, node_kind_t kind, uint32_t start);

#endif
