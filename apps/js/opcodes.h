/* Instructions of the machine: OP(name, operands, popped, pushed). The operands follow the
   byte of the instruction, as letters: b u8, h u16, w u32, a u32 index of a constant, j i32
   jump from the end of the instruction, t a table (u16 count and that many i32 jumps).
   Counts of -1 depend on the operands. */

/* Constants */
OP(UNDEFINED, "", 0, 1)
OP(NULL, "", 0, 1)
OP(TRUE, "", 0, 1)
OP(FALSE, "", 0, 1)
OP(INT8, "b", 0, 1) /* a signed byte */
OP(INT32, "w", 0, 1)
OP(CONST, "a", 0, 1)
OP(UNINIT, "", 0, 1) /* the value of let before its declaration */

/* The stack */
OP(POP, "", 1, 0)
OP(DUP, "", 1, 2)   /* a -> a a */
OP(DUP2, "", 2, 4)  /* a b -> a b a b */
OP(SWAP, "", 2, 2)  /* a b -> b a */
OP(ROT3L, "", 3, 3) /* a b c -> b c a */
OP(ROT3R, "", 3, 3) /* a b c -> c a b */
OP(ROT4L, "", 4, 4) /* a b c d -> b c d a */
OP(ROT4R, "", 4, 4) /* a b c d -> d a b c */
OP(NIP, "", 2, 1)   /* a b -> b */
OP(OVER, "", 2, 3)  /* a b -> a b a */
OP(PICK, "b", 0, 1) /* copies the value b places under the top: 0 is DUP */

/* Variables: slots of the frame, upvalues and globals. The _CHECK forms throw a
   ReferenceError for bindings in their temporal dead zone, naming the atom. */
OP(GET_LOCAL, "h", 0, 1)
OP(SET_LOCAL, "h", 1, 1) /* keeps the value */
OP(PUT_LOCAL, "h", 1, 0) /* pops it */
OP(GET_LOCAL_CHECK, "ha", 0, 1)
OP(SET_LOCAL_CHECK, "ha", 1, 1)
OP(GET_UPVALUE, "h", 0, 1)
OP(SET_UPVALUE, "h", 1, 1)
OP(PUT_UPVALUE, "h", 1, 0)
OP(GET_UPVALUE_CHECK, "ha", 0, 1)
OP(SET_UPVALUE_CHECK, "ha", 1, 1)
OP(CLOSE, "h", 0, 0)       /* closes upvalues of slots from h up */
OP(THROW_CONST, "a", 0, 0) /* assignment to a constant */
OP(CHECK_UNINIT, "", 1, 0) /* super() twice: throws unless the value is UNINIT */
OP(GET_GLOBAL, "a", 0, 1)
OP(GET_GLOBAL_TYPEOF, "a", 0, 1) /* undefined instead of a ReferenceError */
OP(SET_GLOBAL, "a", 1, 1)
OP(SET_GLOBAL_STRICT, "a", 1, 1) /* throws when it does not exist */
OP(DELETE_GLOBAL, "a", 0, 1)
OP(DEFINE_VAR, "a", 0, 0)      /* a var of a script */
OP(DEFINE_FUNCTION, "a", 1, 0) /* a function declaration of a script */
OP(DEFINE_LEXICAL, "ab", 0, 0) /* let (b 0), const (b 1) or class of a script, uninitialised */
OP(INIT_LEXICAL, "a", 1, 0)
OP(CHECK_GLOBALS, "a", 0, 0) /* the checks of GlobalDeclarationInstantiation: a box of names */
/* Inside with: when the object on the stack has the name, these jump with the result;
   otherwise the object is popped and the static way that follows runs. The counts are of
   that way. */
OP(WITH_GET, "aj", 1, 0) /* object -> value */
OP(WITH_TYPEOF, "aj", 1, 0)
OP(WITH_SET, "aj", 1, 0)    /* value object -> value */
OP(WITH_CALL, "aj", 1, 0)   /* object -> function object */
OP(WITH_DELETE, "aj", 1, 0) /* object -> boolean */

/* The frame */
OP(THIS, "", 0, 1)
OP(CHECK_THIS, "", 0, 1) /* this of a derived constructor, which must be set */
OP(INIT_THIS, "", 1, 1)  /* after super(): sets this of the frame, once */
OP(CALLEE, "", 0, 1)
OP(NEW_TARGET, "", 0, 1)
OP(HOME, "", 0, 1)       /* the home object of the function, for super */
OP(ARGUMENTS, "b", 0, 1) /* b: 1 mapped */
OP(REST, "h", 0, 1)      /* the arguments from h in an array */
OP(ARG, "h", 0, 1)       /* argument h or undefined */
OP(IMPORT_META, "", 0, 1)
OP(IMPORT_CALL, "", 3, 1) /* specifier options referrer -> promise; the loader of the host */

/* Properties */
OP(GET_FIELD, "a", 1, 1)      /* object -> value */
OP(GET_FIELD_CALL, "a", 1, 2) /* object -> value object: for calls */
OP(SET_FIELD, "a", 2, 1)      /* object value -> value */
OP(GET_ELEM, "", 2, 1)        /* object key -> value */
OP(GET_ELEM_CALL, "", 2, 2)   /* object key -> value object */
OP(SET_ELEM, "", 3, 1)        /* object key value -> value */
OP(GET_SUPER, "", 3, 1)       /* this home key -> value, from the prototype of home */
OP(SET_SUPER, "", 4, 1)       /* this home key value -> value */
OP(DELETE, "", 2, 1)          /* object key -> boolean */
OP(TO_KEY, "", 1, 1)
OP(GET_PRIVATE, "", 2, 1) /* object name -> value */
OP(SET_PRIVATE, "", 3, 1) /* object name value -> value */
OP(HAS_PRIVATE, "", 2, 1) /* name object -> boolean */
OP(DEFINE_PRIVATE, "b", 3,
   1) /* object name value -> object; b: 0 field, 1 method, 2 getter, 3 setter */
OP(PRIVATE_NAME, "a", 0, 1) /* a new private name with the description */

/* Literals */
OP(OBJECT, "", 0, 1)
OP(ARRAY, "", 0, 1)
OP(DEFINE_FIELD, "a", 2, 1)  /* object value -> object */
OP(DEFINE_ELEM, "", 3, 1)    /* object key value -> object */
OP(DEFINE_METHOD, "b", 3, 1) /* object key function -> object; b: METHOD_ */
OP(SET_PROTO, "", 2, 1)      /* object proto -> object: __proto__: in literals */
OP(APPEND, "", 2, 1)         /* array value -> array */
OP(APPEND_HOLE, "", 1, 1)
OP(APPEND_SPREAD, "", 2, 1) /* array iterable -> array */
OP(COPY_PROPS, "h", -1, 1)  /* object source keys... -> object; h keys to leave out */
OP(CLOSURE, "a", 0, 1)
OP(SET_NAME_KEY, "b", 2, 2) /* key function -> key function; b: 0, 1 "get ", 2 "set " */
OP(SET_HOME, "", 2, 2)      /* object function -> object function */
OP(CLASS, "b", 2, 2)        /* parent constructor -> prototype constructor; b: 1 extends */
OP(SET_FIELDS, "", 2, 1)    /* constructor initializer -> constructor */
OP(INIT_FIELDS, "", 2, 0)   /* constructor this ->: runs the field initializer on this */
OP(TEMPLATE, "a", 0, 1)     /* the strings array of a tagged template, made once */
OP(REGEXP, "aa", 0, 1)      /* constants of pattern and flags */

/* Operators */
OP(ADD, "", 2, 1)
OP(SUB, "", 2, 1)
OP(MUL, "", 2, 1)
OP(DIV, "", 2, 1)
OP(MOD, "", 2, 1)
OP(POW, "", 2, 1)
OP(AND, "", 2, 1)
OP(OR, "", 2, 1)
OP(XOR, "", 2, 1)
OP(SHL, "", 2, 1)
OP(SAR, "", 2, 1)
OP(SHR, "", 2, 1)
OP(EQ, "", 2, 1)
OP(NE, "", 2, 1)
OP(STRICT_EQ, "", 2, 1)
OP(STRICT_NE, "", 2, 1)
OP(LT, "", 2, 1)
OP(LE, "", 2, 1)
OP(GT, "", 2, 1)
OP(GE, "", 2, 1)
OP(IN, "", 2, 1)
OP(INSTANCEOF, "", 2, 1)
OP(NEG, "", 1, 1)
OP(PLUS, "", 1, 1) /* ToNumber */
OP(NOT, "", 1, 1)
OP(BITNOT, "", 1, 1)
OP(TYPEOF, "", 1, 1)
OP(INC, "", 1, 1)
OP(DEC, "", 1, 1)
OP(TO_NUMERIC, "", 1, 1)
OP(TO_STRING, "", 1, 1) /* in templates */
OP(TO_PROPERTY_KEY, "", 1, 1)
OP(IS_UNDEFINED, "", 1, 1)
OP(REQUIRE_OBJECT, "", 1, 1) /* TypeError for null and undefined: destructuring */

/* Jumps. The counts are of the way without the jump. */
OP(JUMP, "j", 0, 0)
OP(JUMP_FALSE, "j", 1, 0)
OP(JUMP_TRUE, "j", 1, 0)
OP(JUMP_FALSE_KEEP, "j", 1, 0) /* keeps the value when it jumps, else pops it */
OP(JUMP_TRUE_KEEP, "j", 1, 0)
OP(JUMP_NOT_NULLISH_KEEP, "j", 1, 0)
OP(JUMP_NULLISH, "j", 1, 1) /* jumps when nullish; keeps the value either way */

/* Calls */
OP(CALL, "h", -1, 1)       /* function this args -> result */
OP(CALL_EVAL, "ha", -1, 1) /* the same; a direct eval when it is eval, with a scope constant */
OP(APPLY, "", 3, 1)        /* function this array -> result */
OP(NEW, "h", -1, 1)        /* constructor args -> object */
OP(NEW_APPLY, "", 2, 1)    /* constructor array -> object */
OP(SUPER_CALL, "h", -1, 1) /* constructor new.target args -> this */
OP(SUPER_APPLY, "", 3, 1)  /* constructor new.target array -> this */
OP(RETURN, "", 1, 0)
OP(RETURN_UNDEFINED, "", 0, 0)
OP(CHECK_RETURN, "", 2, 1) /* value this -> value: what a derived constructor returns */
OP(THROW, "", 1, 0)
OP(THROW_ERROR, "ba", 0, 0) /* b: error_kind_t, the atom is the message */
OP(FINALLY, "t", 2, 0)      /* value kind ->: 0 goes on, 1 throws, 2 + n jumps to n with value */
OP(DEBUGGER, "", 0, 0)

/* Iteration */
OP(FOR_IN, "", 1, 1)       /* object -> enumerator */
OP(FOR_IN_NEXT, "j", 1, 2) /* enumerator -> enumerator key; jumps when done, keeping it */
OP(ITERATOR, "", 1, 2)     /* iterable -> iterator next */
OP(ASYNC_ITERATOR, "", 1, 2)
OP(ITER_STEP, "j", 2, 3) /* iterator next -> iterator next value; jumps when done, keeping two */
OP(ITER_VALUE, "", 2, 3) /* the same, or undefined once done: destructuring */
OP(ITER_REST, "", 2, 3)  /* iterator next -> iterator next array of the rest */
OP(ITER_CLOSE, "", 2, 0) /* calls return unless done */
OP(ITER_CLOSE_THROW, "", 3, 0) /* iterator next exception: closes quietly and throws */
OP(ITER_CALL_NEXT, "", 2, 3)   /* for await: iterator next -> iterator next result */
OP(ITER_RESULT, "j", 3, 3)     /* iterator next result -> iterator next value; jumps when done
                                  keeping two */
OP(ITER_CALL_RETURN, "", 2, 1) /* for await: iterator next -> result of return, or undefined */
OP(CHECK_OBJECT, "", 1, 1)     /* TypeError unless an object */

/* Generators and async functions */
OP(INITIAL_YIELD, "", 0, 0) /* the start of a generator: returns the generator object */
OP(YIELD, "", 1, 2)         /* value -> received mode */
OP(YIELD_STAR, "jj", 4, 1)  /* iterator next received mode -> value: delegates until done;
                               the second jump for a return */
OP(AWAIT, "", 1, 1)
OP(RESUME, "j", 2, 1) /* received mode -> received: throws, or jumps with it to
                         return */

OP(NOP, "", 0, 0)
