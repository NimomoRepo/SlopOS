/* SlopScript: a tiny dynamically typed language (ints and strings).
 * The interpreter walks the token stream directly. A `run` flag says whether
 * the code being parsed is executed or merely skipped, so the same parser
 * does syntax checking, skipping untaken branches, and execution. */
#include "slopscript.h"
#include <time.h>
#include <stdlib.h>
#include "lib.h"
#include "console.h"
#include "fs.h"
#include "timer.h"
#include "paths.h"

enum { T_EOF, T_NUM, T_STR, T_ID, T_SYM };
typedef struct { int type, line; int32_t num; const char *s; int len; } tok;
enum { V_INT, V_STR };
typedef struct { int type; int32_t i; const char *s; } val;
typedef struct { const char *name; int len; val v; } var;
typedef struct { const char *name; int len; int nparams; int params[8]; int body; } func;

#define MAXG 256
#define MAXL 1024
#define MAXF 128
#define MAXDEPTH 64
#define MAXNEST 200

static struct {
    tok *t; int n, p;
    char *lit; size_t litpos;            /* literal pool (never collected) */
    char *space[2]; size_t half; int cur; size_t used;  /* GC'd string heap */
    /* inside a function the collector can't run (temporaries live on the C
     * stack), so the heap spills into chunks until the next top-level gc */
    char *chunk[64]; size_t chunkcap[64], chunkused[64]; int nchunk;
    var g[MAXG]; int ng;
    var l[MAXL]; int nl, fb;
    func f[MAXF]; int nf;
    int depth, nest, loops, infunc, registering;
    int ret, brk, err; val rv;
    char emsg[200];
    const char *name;
    int argc; char **argv;
    unsigned ticks;
} S;

static const char *keywords[] = { "let", "print", "write", "if", "then", "elif", "else", "end", "while",
    "do", "for", "to", "func", "return", "break", "and", "or", "not", "use", "true", "false", 0 };

/* ---------- errors ---------- */
static tok *cur(void) { return &S.t[S.p]; }
static void error(const char *fmt, ...) {
    if (S.err) return;
    S.err = 1;
    int line = S.t ? cur()->line : 0;
    if (S.t && cur()->type == T_EOF && S.p > 0) line = S.t[S.p - 1].line;
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    ksnprintf(S.emsg, sizeof S.emsg, "%s:%d: %s", S.name, line, msg);
}

/* ---------- C stack guard ---------- */
static int stack_low_ok(void) {
    if (!stack_low()) return 1;
    error("program too deeply nested or recursive (the slop stack overflowed)");
    return 0;
}

/* ---------- memory ---------- */
static char *salloc(size_t n) {
    if (S.used + n <= S.half) {
        char *p = S.space[S.cur] + S.used;
        S.used += n;
        return p;
    }
    int k = S.nchunk - 1;
    if (k < 0 || S.chunkused[k] + n > S.chunkcap[k]) {
        size_t cap = n > S.half ? n : S.half;
        if (S.nchunk == 64 || n > S.half || !(S.chunk[S.nchunk] = kmalloc(cap))) {
            error("out of memory (too much slop in one string)");
            return 0;
        }
        k = S.nchunk++;
        S.chunkcap[k] = cap;
        S.chunkused[k] = 0;
    }
    char *p = S.chunk[k] + S.chunkused[k];
    S.chunkused[k] += n;
    return p;
}
static void free_chunks(void) {
    for (int i = 0; i < S.nchunk; i++) kfree(S.chunk[i]);
    S.nchunk = 0;
}
static int in_from(const char *s) {
    if (s >= S.space[S.cur] && s < S.space[S.cur] + S.half) return 1;
    for (int i = 0; i < S.nchunk; i++) if (s >= S.chunk[i] && s < S.chunk[i] + S.chunkcap[i]) return 1;
    return 0;
}
static int gc_full;
static void gc_val(val *v, char *to, size_t *pos) {
    if (v->type != V_STR || !in_from(v->s)) return;
    size_t n = strlen(v->s) + 1;
    if (*pos + n > S.half) { gc_full = 1; return; }
    memcpy(to + *pos, v->s, n);
    v->s = to + *pos;
    *pos += n;
}
static void gc(void) {
    char *to = S.space[!S.cur];
    size_t pos = 0;
    for (int i = 0; i < S.ng; i++) gc_val(&S.g[i].v, to, &pos);
    for (int i = 0; i < S.nl; i++) gc_val(&S.l[i].v, to, &pos);
    gc_val(&S.rv, to, &pos);
    if (gc_full) { error("out of memory (more live slop than the heap holds)"); return; }
    S.cur = !S.cur;
    S.used = pos;
    free_chunks();
}

static val vint(int32_t i) { val v = { V_INT, i, 0 }; return v; }
static val vstr(const char *s) { val v = { V_STR, 0, s ? s : "" }; return v; }
static val vstrn(const char *s, size_t n) {
    char *d = salloc(n + 1);
    if (!d) return vstr("");
    memcpy(d, s, n);
    d[n] = 0;
    return vstr(d);
}
static const char *tostr(val v) {
    if (v.type == V_STR) return v.s;
    char b[16];
    ksnprintf(b, sizeof b, "%d", v.i);
    return vstrn(b, strlen(b)).s;
}
static int truthy(val v) { return v.type == V_INT ? v.i != 0 : v.s[0] != 0; }

/* ---------- tokenizer ---------- */
static int tokenize(const char *src) {
    size_t len = strlen(src);
    S.t = kmalloc((len + 2) * sizeof(tok));
    S.lit = kmalloc(len + 1);
    S.litpos = 0;
    if (!S.t || !S.lit) { S.err = 1; ksnprintf(S.emsg, sizeof S.emsg, "%s: out of memory", S.name); return -1; }
    int line = 1;
    const char *c = src;
    S.n = 0;
    while (*c) {
        tok *t = &S.t[S.n];
        t->line = line;
        if (*c == '\n') { line++; c++; continue; }
        if (kisspace(*c) || *c == ';') { c++; continue; }
        if (*c == '#') { while (*c && *c != '\n') c++; continue; }
        if (kisdigit(*c)) {
            uint32_t v = 0;
            while (kisdigit(*c)) v = v * 10 + (uint32_t)(*c++ - '0');
            t->type = T_NUM; t->num = (int32_t)v; S.n++;
            continue;
        }
        if (kisalpha(*c)) {
            t->type = T_ID; t->s = c;
            while (kisalpha(*c) || kisdigit(*c)) c++;
            t->len = (int)(c - t->s); S.n++;
            continue;
        }
        if (*c == '"') {
            c++;
            char *d = S.lit + S.litpos;
            t->type = T_STR; t->s = d;
            while (*c && *c != '"' && *c != '\n') {
                char ch = *c++;
                if (ch == '\\' && *c) {
                    ch = *c++;
                    if (ch == 'n') ch = '\n';
                    else if (ch == 't') ch = '\t';
                    else if (ch == 'e') ch = 27;
                }
                *d++ = ch;
            }
            if (*c != '"') {
                S.p = 0; S.t[S.n].type = T_EOF; S.t[S.n].line = line;
                S.err = 1; ksnprintf(S.emsg, sizeof S.emsg, "%s:%d: unterminated string", S.name, line);
                return -1;
            }
            c++;
            *d++ = 0;
            t->len = (int)(d - t->s - 1);
            S.litpos = (size_t)(d - S.lit);
            S.n++;
            continue;
        }
        static const char *two[] = { "==", "!=", "<=", ">=", 0 };
        int matched = 0;
        for (int i = 0; two[i]; i++)
            if (c[0] == two[i][0] && c[1] == two[i][1]) {
                t->type = T_SYM; t->s = c; t->len = 2; c += 2; S.n++; matched = 1; break;
            }
        if (matched) continue;
        if (strchr("+-*/%(),=<>", *c)) { t->type = T_SYM; t->s = c; t->len = 1; c++; S.n++; continue; }
        S.t[S.n].type = T_EOF;
        S.err = 1;
        ksnprintf(S.emsg, sizeof S.emsg, "%s:%d: unexpected character '%c'", S.name, line, *c);
        return -1;
    }
    S.t[S.n].type = T_EOF;
    S.t[S.n].line = line;
    S.t[S.n].s = "";
    return 0;
}

/* ---------- token helpers ---------- */
static int tokis(tok *t, int type, const char *s) {
    return t->type == type && (size_t)t->len == strlen(s) && !strncmp(t->s, s, (size_t)t->len);
}
static int is_kw(tok *t, const char *k) { return tokis(t, T_ID, k); }
static int is_sym(tok *t, const char *s) { return tokis(t, T_SYM, s); }
static int is_keyword(tok *t) {
    if (t->type != T_ID) return 0;
    for (int i = 0; keywords[i]; i++) if (is_kw(t, keywords[i])) return 1;
    return 0;
}
static const char *tokdesc(tok *t) {
    static char b[48];
    if (t->type == T_EOF) return "end of file";
    if (t->type == T_STR) return "a string";
    if (t->type == T_NUM) return "a number";
    ksnprintf(b, sizeof b, "'%.*s'", t->len > 30 ? 30 : t->len, t->s);
    return b;
}
static int accept_sym(const char *s) { if (is_sym(cur(), s)) { S.p++; return 1; } return 0; }
static int accept_kw(const char *k) { if (is_kw(cur(), k)) { S.p++; return 1; } return 0; }
static void expect_sym(const char *s) { if (!S.err && !accept_sym(s)) error("expected '%s' but found %s", s, tokdesc(cur())); }
static void expect_kw(const char *k) { if (!S.err && !accept_kw(k)) error("expected '%s' but found %s", k, tokdesc(cur())); }
static int is_name(tok *t) { return t->type == T_ID && !is_keyword(t); }

/* ---------- variables & functions ---------- */
static int vmatch(var *v, tok *t) { return v->len == t->len && !strncmp(v->name, t->s, (size_t)t->len); }
static var *findvar(tok *t) {
    for (int i = S.nl - 1; i >= S.fb; i--) if (vmatch(&S.l[i], t)) return &S.l[i];
    for (int i = 0; i < S.ng; i++) if (vmatch(&S.g[i], t)) return &S.g[i];
    return 0;
}
static void letvar(tok *t, val v) {
    if (S.depth > 0) {
        for (int i = S.nl - 1; i >= S.fb; i--) if (vmatch(&S.l[i], t)) { S.l[i].v = v; return; }
        if (S.nl == MAXL) { error("too many local variables"); return; }
        S.l[S.nl].name = t->s; S.l[S.nl].len = t->len; S.l[S.nl].v = v; S.nl++;
    } else {
        for (int i = 0; i < S.ng; i++) if (vmatch(&S.g[i], t)) { S.g[i].v = v; return; }
        if (S.ng == MAXG) { error("too many global variables"); return; }
        S.g[S.ng].name = t->s; S.g[S.ng].len = t->len; S.g[S.ng].v = v; S.ng++;
    }
}
static func *findfunc(tok *t) {
    for (int i = 0; i < S.nf; i++)
        if (S.f[i].len == t->len && !strncmp(S.f[i].name, t->s, (size_t)t->len)) return &S.f[i];
    return 0;
}

/* ---------- expressions ---------- */
static val expr(int run);
static void block(int run);
static val builtin(tok *name, val *a, int n);

static val callfunc(func *f, val *args, int na) {
    if (na != f->nparams) { error("%.*s() takes %d argument(s), got %d", f->len, f->name, f->nparams, na); return vint(0); }
    if (S.depth >= MAXDEPTH) { error("recursion too deep (the slop stack overflowed)"); return vint(0); }
    if (S.nl + na > MAXL) { error("too many local variables"); return vint(0); }
    int savefb = S.fb, savenl = S.nl, savep = S.p, saveloops = S.loops, savenest = S.nest;
    S.nest = 0;
    S.fb = S.nl;
    for (int i = 0; i < na; i++) {
        tok *pt = &S.t[f->params[i]];
        S.l[S.nl].name = pt->s; S.l[S.nl].len = pt->len; S.l[S.nl].v = args[i]; S.nl++;
    }
    S.depth++;
    S.p = f->body;
    S.loops = 0;
    block(1);
    val r = S.ret ? S.rv : vint(0);
    S.ret = 0;
    S.depth--;
    S.p = savep; S.nl = savenl; S.fb = savefb; S.loops = saveloops; S.nest = savenest;
    return r;
}

static val call(tok *name, int run) {
    S.p++; /* '(' */
    val args[8];
    int na = 0;
    if (!is_sym(cur(), ")")) {
        do {
            val v = expr(run);
            if (na < 8) args[na] = v;
            na++;
        } while (!S.err && accept_sym(","));
    }
    expect_sym(")");
    if (S.err || !run) return vint(0);
    if (na > 8) { error("too many arguments (max 8)"); return vint(0); }
    func *f = findfunc(name);
    if (f) return callfunc(f, args, na);
    return builtin(name, args, na);
}

static val primary(int run) {
    tok *t = cur();
    if (S.err || !stack_low_ok()) return vint(0);
    if (t->type == T_NUM) { S.p++; return vint(t->num); }
    if (t->type == T_STR) { S.p++; return vstr(t->s); }
    if (is_kw(t, "true")) { S.p++; return vint(1); }
    if (is_kw(t, "false")) { S.p++; return vint(0); }
    if (is_sym(t, "(")) {
        S.p++;
        if (++S.nest > MAXNEST) { error("expression nested too deeply"); return vint(0); }
        val v = expr(run);
        S.nest--;
        expect_sym(")");
        return v;
    }
    if (is_name(t)) {
        S.p++;
        if (is_sym(cur(), "(")) return call(t, run);
        if (!run) return vint(0);
        var *v = findvar(t);
        if (!v) { error("unknown variable '%.*s'", t->len, t->s); return vint(0); }
        return v->v;
    }
    error("expected a value but found %s", tokdesc(t));
    return vint(0);
}
static val unary(int run) {
    if (is_sym(cur(), "-")) {
        S.p++;
        if (++S.nest > MAXNEST) { error("expression nested too deeply"); return vint(0); }
        val v = unary(run);
        S.nest--;
        if (!run || S.err) return vint(0);
        if (v.type != V_INT) { error("can't negate a string"); return vint(0); }
        return vint((int32_t)(0u - (uint32_t)v.i));
    }
    return primary(run);
}
static val term(int run) {
    val a = unary(run);
    for (;;) {
        tok *t = cur();
        char op;
        if (is_sym(t, "*")) op = '*';
        else if (is_sym(t, "/")) op = '/';
        else if (is_sym(t, "%")) op = '%';
        else return a;
        S.p++;
        val b = unary(run);
        if (!run || S.err) continue;
        if (op == '*' && a.type == V_STR && b.type == V_INT) {   /* "ab" * 3 */
            size_t l = strlen(a.s);
            int32_t k = b.i < 0 ? 0 : b.i;
            if ((uint64_t)l * (uint32_t)k > S.half) { error("out of memory (too much slop in one string)"); return vint(0); }
            char *d = salloc(l * (size_t)k + 1);
            if (!d) return vint(0);
            for (int32_t i = 0; i < k; i++) memcpy(d + (size_t)i * l, a.s, l);
            d[l * (size_t)k] = 0;
            a = vstr(d);
            continue;
        }
        if (a.type != V_INT || b.type != V_INT) { error("can't do '%c' with a string", op); return vint(0); }
        if (op != '*' && b.i == 0) { error("division by zero (even slop has limits)"); return vint(0); }
        if (op == '*') a.i = (int32_t)((uint32_t)a.i * (uint32_t)b.i);
        else if (b.i == -1) a.i = op == '/' ? (int32_t)(0u - (uint32_t)a.i) : 0;
        else a.i = op == '/' ? a.i / b.i : a.i % b.i;
    }
}
static val arith(int run) {
    val a = term(run);
    for (;;) {
        int plus;
        if (is_sym(cur(), "+")) plus = 1;
        else if (is_sym(cur(), "-")) plus = 0;
        else return a;
        S.p++;
        val b = term(run);
        if (!run || S.err) continue;
        if (plus && (a.type == V_STR || b.type == V_STR)) {
            const char *x = tostr(a), *y = tostr(b);
            if (S.err) return vint(0);
            size_t lx = strlen(x), ly = strlen(y);
            char *d = salloc(lx + ly + 1);
            if (!d) return vint(0);
            memcpy(d, x, lx);
            memcpy(d + lx, y, ly + 1);
            a = vstr(d);
        } else if (a.type == V_INT && b.type == V_INT) {
            a.i = plus ? (int32_t)((uint32_t)a.i + (uint32_t)b.i) : (int32_t)((uint32_t)a.i - (uint32_t)b.i);
        } else { error("can't subtract strings"); return vint(0); }
    }
}
static val compare(int run) {
    val a = arith(run);
    static const char *ops[] = { "==", "!=", "<", ">", "<=", ">=", 0 };
    for (;;) {
        int op = -1;
        for (int i = 0; ops[i]; i++) if (is_sym(cur(), ops[i])) op = i;
        if (op < 0) return a;
        S.p++;
        val b = arith(run);
        if (!run || S.err) continue;
        int c;
        if (a.type == V_INT && b.type == V_INT) c = a.i < b.i ? -1 : a.i > b.i;
        else if (a.type == V_STR && b.type == V_STR) c = strcmp(a.s, b.s);
        else if (op <= 1) { a = vint(op == 1); continue; }
        else { error("can't compare a number with a string (use num() or str())"); return vint(0); }
        int r = op == 0 ? c == 0 : op == 1 ? c != 0 : op == 2 ? c < 0 : op == 3 ? c > 0 : op == 4 ? c <= 0 : c >= 0;
        a = vint(r);
    }
}
static val notx(int run) {
    if (accept_kw("not")) {
        if (++S.nest > MAXNEST) { error("expression nested too deeply"); return vint(0); }
        val v = notx(run);
        S.nest--;
        return run && !S.err ? vint(!truthy(v)) : vint(0);
    }
    return compare(run);
}
static val andx(int run) {
    val a = notx(run);
    while (!S.err && accept_kw("and")) {
        if (run && !truthy(a)) { notx(0); a = vint(0); }
        else { val b = notx(run); if (run) a = vint(truthy(b)); }
    }
    return a;
}
static val expr(int run) {
    val a = andx(run);
    while (!S.err && accept_kw("or")) {
        if (run && truthy(a)) { andx(0); a = vint(1); }
        else { val b = andx(run); if (run) a = vint(truthy(b)); }
    }
    return a;
}

/* ---------- builtins ---------- */
static const struct { const char *name; int nargs; } builtins[] = {
    { "input", 1 }, { "num", 1 }, { "str", 1 }, { "len", 1 }, { "sub", 3 }, { "chr", 1 },
    { "ord", 1 }, { "rand", 1 }, { "arg", 1 }, { "argc", 0 }, { "readfile", 1 }, { "writefile", 2 },
    { "clear", 0 }, { "color", 1 }, { "gotoxy", 2 }, { "sleep", 1 }, { "time", 0 }, { "getkey", 0 },
    { "upper", 1 }, { "lower", 1 }, { "exists", 1 }, { "find", 2 }, { "isnum", 1 },
    { "date", 0 }, { "now", 0 }, { "env", 1 }, { 0, 0 },
};
static int parse_int(const char *s, int32_t *out) {
    while (kisspace(*s)) s++;
    int neg = 0;
    if (*s == '-' || *s == '+') neg = *s++ == '-';
    if (!kisdigit(*s)) return 0;
    uint32_t v = 0;
    while (kisdigit(*s)) v = v * 10 + (uint32_t)(*s++ - '0');
    while (kisspace(*s)) s++;
    if (*s) return 0;
    *out = (int32_t)(neg ? 0u - v : v);
    return 1;
}
static int want_int(val v, const char *fn, int idx) {
    if (v.type != V_INT) { error("%s(): argument %d must be a number", fn, idx); return 0; }
    return 1;
}
static val builtin(tok *name, val *a, int n) {
    int id = -1;
    for (int i = 0; builtins[i].name; i++) if (tokis(name, T_ID, builtins[i].name)) id = i;
    if (id < 0) { error("unknown function '%.*s'", name->len, name->s); return vint(0); }
    const char *fn = builtins[id].name;
    if (n != builtins[id].nargs) { error("%s() takes %d argument(s), got %d", fn, builtins[id].nargs, n); return vint(0); }
    char path[FS_PATH];
    switch (id) {
    case 0: { /* input */
        kputs(tostr(a[0]));
        char buf[256];
        if (console_readline(buf, sizeof buf) < 0) { error("interrupted (^C)"); return vint(0); }
        return vstrn(buf, strlen(buf));
    }
    case 1: { int32_t v = 0; if (a[0].type == V_INT) return a[0]; parse_int(a[0].s, &v); return vint(v); }
    case 2: return vstr(tostr(a[0]));
    case 3: return vint((int32_t)strlen(tostr(a[0])));
    case 4: {
        const char *s = tostr(a[0]);
        if (!want_int(a[1], fn, 2) || !want_int(a[2], fn, 3)) return vint(0);
        int32_t l = (int32_t)strlen(s), st = a[1].i, k = a[2].i;
        if (st < 0) st = 0;
        if (st > l) st = l;
        if (k < 0) k = 0;
        if (k > l - st) k = l - st;
        return vstrn(s + st, (size_t)k);
    }
    case 5: { if (!want_int(a[0], fn, 1)) return vint(0); char c = (char)a[0].i; return c ? vstrn(&c, 1) : vstr(""); }
    case 6: return vint((uint8_t)tostr(a[0])[0]);
    case 7: if (!want_int(a[0], fn, 1)) return vint(0); return vint(a[0].i > 0 ? (int32_t)(rng() % (uint32_t)a[0].i) : 0);
    case 8: if (!want_int(a[0], fn, 1)) return vint(0);
            return a[0].i >= 0 && a[0].i < S.argc ? vstr(S.argv[a[0].i]) : vstr("");
    case 9: return vint(S.argc);
    case 10: {
        fs_node *f = fs_resolve(tostr(a[0]), path) ? 0 : fs_lookup(path);
        return f && !f->dir ? vstrn(f->data, f->size) : vstr("");
    }
    case 11: {
        const char *s = tostr(a[1]);
        if (fs_resolve(tostr(a[0]), path)) return vint(0);
        return vint(fs_write(path, s, strlen(s)) != 0);
    }
    case 12: console_clear(); return vint(0);
    case 13: if (!want_int(a[0], fn, 1)) return vint(0); console_set_color((uint8_t)a[0].i); return vint(0);
    case 14: if (!want_int(a[0], fn, 1) || !want_int(a[1], fn, 2)) return vint(0);
             console_goto(a[0].i, a[1].i); return vint(0);
    case 15: if (!want_int(a[0], fn, 1)) return vint(0);
             if (a[0].i > 0 && timer_sleep((uint32_t)a[0].i)) error("interrupted (^C)");
             return vint(0);
    case 16: return vint((int32_t)timer_ms());
    case 17: {
        int c = console_trygetc();
        if (c == K_UP) return vstr("up");
        if (c == K_DOWN) return vstr("down");
        if (c == K_LEFT) return vstr("left");
        if (c == K_RIGHT) return vstr("right");
        char ch = (char)c;
        return c > 0 && c < 0x80 ? vstrn(&ch, 1) : vstr("");
    }
    case 18: case 19: {
        val v = vstr(tostr(a[0]));
        v = vstrn(v.s, strlen(v.s));
        for (char *p = (char *)v.s; *p; p++) {
            if (id == 18 && *p >= 'a' && *p <= 'z') *p -= 32;
            if (id == 19 && *p >= 'A' && *p <= 'Z') *p += 32;
        }
        return v;
    }
    case 20: return vint(!fs_resolve(tostr(a[0]), path) && fs_lookup(path) != 0);
    case 21: {
        const char *h = tostr(a[0]), *nd = tostr(a[1]);
        const char *r = strstr(h, nd);
        return vint(r ? (int32_t)(r - h) : -1);
    }
    case 22: { int32_t v; return vint(a[0].type == V_INT || parse_int(a[0].s, &v)); }
    case 23: { /* date(): "YYYY-MM-DD HH:MM:SS W", W = day of the week, 0 = Sunday */
        time_t t = time(0);
        struct tm tm;
        localtime_r(&t, &tm);
        char b[40];
        ksnprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d %d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec, tm.tm_wday);
        return vstr(b);
    }
    case 24: return vint((int32_t)time(0));
    case 25: { const char *e = getenv(tostr(a[0])); return vstr(e ? e : ""); }
    }
    return vint(0);
}

/* ---------- statements ---------- */
static int block_end(void) {
    tok *t = cur();
    return t->type == T_EOF || is_kw(t, "end") || is_kw(t, "else") || is_kw(t, "elif");
}
static int poll_break(void) {
    if ((++S.ticks & 255) == 0 && console_break()) { error("interrupted (^C)"); return 1; }
    return 0;
}
static void stmt(int run) {
    run = run && !S.ret && !S.brk && !S.err;
    if (run) {
        if (poll_break()) return;
        if (S.depth == 0 && (S.used > S.half / 2 || S.nchunk)) gc();
    }
    tok *t = cur();
    if (is_kw(t, "let")) {
        S.p++;
        tok *name = cur();
        if (!is_name(name)) { error("expected a variable name after 'let' but found %s", tokdesc(name)); return; }
        S.p++;
        expect_sym("=");
        val v = expr(run);
        if (run && !S.err) letvar(name, v);
        return;
    }
    if (is_kw(t, "print") || is_kw(t, "write")) {
        int newline = is_kw(t, "print");
        int line = t->line;
        S.p++;
        if (!block_end() && cur()->line == line) {
            int first = 1;
            do {
                val v = expr(run);
                if (run && !S.err) {
                    if (!first) kputc(' ');
                    kputs(tostr(v));
                }
                first = 0;
            } while (!S.err && accept_sym(","));
        }
        if (run && newline && !S.err) kputc('\n');
        return;
    }
    if (is_kw(t, "if")) {
        S.p++;
        val c = expr(run);
        expect_kw("then");
        int taken = run && !S.err && truthy(c);
        block(taken);
        int done = taken || !run;
        while (!S.err && is_kw(cur(), "elif")) {
            S.p++;
            val c2 = expr(run && !done);
            expect_kw("then");
            int tk = run && !done && !S.err && truthy(c2);
            block(tk);
            if (tk) done = 1;
        }
        if (!S.err && accept_kw("else")) block(run && !done);
        expect_kw("end");
        return;
    }
    if (is_kw(t, "while")) {
        S.p++;
        int cpos = S.p;
        S.loops++;
        for (;;) {
            S.p = cpos;
            val c = expr(run);
            expect_kw("do");
            int go = run && !S.err && truthy(c);
            block(go);
            expect_kw("end");
            if (!go || S.err || S.ret) break;
            if (S.brk) { S.brk = 0; break; }
            if (poll_break()) break;
        }
        S.loops--;
        return;
    }
    if (is_kw(t, "for")) {
        S.p++;
        tok *name = cur();
        if (!is_name(name)) { error("expected a variable name after 'for' but found %s", tokdesc(name)); return; }
        S.p++;
        expect_sym("=");
        val a = expr(run);
        expect_kw("to");
        val b = expr(run);
        expect_kw("do");
        if (run && !S.err && (a.type != V_INT || b.type != V_INT)) error("for loop bounds must be numbers");
        int bpos = S.p;
        S.loops++;
        if (!run || S.err || a.i > b.i) {
            block(0);
            expect_kw("end");
        } else {
            int32_t i = a.i, e = b.i;
            for (;;) {
                S.p = bpos;
                letvar(name, vint(i));
                block(1);
                expect_kw("end");
                if (S.err || S.ret) break;
                if (S.brk) { S.brk = 0; break; }
                if (i >= e || poll_break()) break;
                i++;
            }
        }
        S.loops--;
        return;
    }
    if (is_kw(t, "func")) {
        S.p++;
        tok *name = cur();
        if (!is_name(name)) { error("expected a function name after 'func' but found %s", tokdesc(name)); return; }
        S.p++;
        expect_sym("(");
        func fd = { name->s, name->len, 0, { 0 }, 0 };
        if (!S.err && !is_sym(cur(), ")")) {
            do {
                if (!is_name(cur())) { error("expected a parameter name but found %s", tokdesc(cur())); return; }
                if (fd.nparams == 8) { error("too many parameters (max 8)"); return; }
                fd.params[fd.nparams++] = S.p++;
            } while (accept_sym(","));
        }
        expect_sym(")");
        if (S.err) return;
        fd.body = S.p;
        if (run || S.registering) {
            func *f = findfunc(name);
            if (!f) {
                if (S.nf == MAXF) { error("too many functions"); return; }
                f = &S.f[S.nf++];
            }
            *f = fd;
        }
        int saveloops = S.loops;
        S.loops = 0;
        S.infunc++;
        block(0);
        S.infunc--;
        S.loops = saveloops;
        expect_kw("end");
        return;
    }
    if (is_kw(t, "return")) {
        int line = t->line;
        S.p++;
        val v = vint(0);
        if (!block_end() && cur()->line == line) v = expr(run);
        if (run && !S.err) { S.ret = 1; S.rv = v; }
        return;
    }
    if (is_kw(t, "break")) {
        S.p++;
        if (!S.loops) { error("'break' outside of a loop"); return; }
        if (run) S.brk = 1;
        return;
    }
    if (is_kw(t, "use")) { error("'use' must come first on its own line (it is resolved when the program is linked)"); return; }
    if (is_name(t)) {
        tok *nt = &S.t[S.p + 1];
        if (is_sym(nt, "=")) {
            S.p += 2;
            val v = expr(run);
            if (run && !S.err) {
                var *x = findvar(t);
                if (!x) error("unknown variable '%.*s' (create it with 'let %.*s = ...')", t->len, t->s, t->len, t->s);
                else x->v = v;
            }
            return;
        }
        if (is_sym(nt, "(")) { expr(run); return; }
        error("'%.*s' is not a statement (did you mean 'let %.*s = ...' or '%.*s()'?)",
              t->len, t->s, t->len, t->s, t->len, t->s);
        return;
    }
    error("unexpected %s", tokdesc(t));
}
static void block(int run) {
    if (!stack_low_ok()) return;
    if (++S.nest > MAXNEST) { error("blocks nested too deeply"); return; }
    while (!S.err && !block_end()) {
        int before = S.p;
        stmt(run);
        if (S.p == before && !S.err) error("parser stuck at %s", tokdesc(cur()));
    }
    S.nest--;
}

/* ---------- entry points ---------- */
static void reset(const char *name) {
    kfree(S.t); kfree(S.lit); kfree(S.space[0]); kfree(S.space[1]);
    free_chunks();
    gc_full = 0;
    memset(&S, 0, sizeof S);
    S.name = name;
}
static int parse_all(void) {
    S.registering = 1;
    S.p = 0;
    block(0);
    if (!S.err && cur()->type != T_EOF) error("unexpected %s (no block to close)", tokdesc(cur()));
    S.registering = 0;
    return S.err ? -1 : 0;
}
int slop_check(const char *src, const char *name, char *err, size_t errlen) {
    reset(name);
    int r = tokenize(src) ? -1 : parse_all();
    if (r) kstrlcpy(err, S.emsg, errlen);
    reset(name);
    return r;
}
int slop_run(const char *src, const char *name, int argc, char **argv) {
    reset(name);
    uint8_t color = console_get_color();
    S.argc = argc; S.argv = argv;
    /* plain Linux malloc underneath: 2 x 4 MiB, more in chunks when needed */
    S.half = 4u << 20;
    S.space[0] = kmalloc(S.half);
    S.space[1] = kmalloc(S.half);
    int r = 1;
    if (!S.space[0] || !S.space[1]) {
        kprintf("%s: out of memory\n", name);
    } else if (tokenize(src) || parse_all()) {
        kprintf("%s\n", S.emsg);
    } else {
        S.p = 0; S.nest = 0; S.loops = 0; S.infunc = 0;
        block(1);
        if (S.err) kprintf("\n%s\n", S.emsg);
        else r = 0;
    }
    console_set_color(color);
    reset(name);
    return r;
}

/* ---------- linker: resolve `use lib` lines ---------- */
char *slop_link(const char *src, char *err, size_t errlen) {
    size_t cap = strlen(src) + 256, len = 0;
    char *out = kmalloc(cap);
    if (!out) { kstrlcpy(err, "out of memory", errlen); return 0; }
    char used[16][32];
    int nused = 0;
    /* pass 1: copy the program, blanking `use` lines (keeps line numbers) */
    const char *p = src;
    char *libs[16];
    int nlibs = 0;
    while (*p) {
        const char *ls = p;
        while (*p && *p != '\n') p++;
        const char *le = p;
        if (*p) p++;
        const char *q = ls;
        while (q < le && (*q == ' ' || *q == '\t')) q++;
        if (le - q > 4 && !strncmp(q, "use", 3) && (q[3] == ' ' || q[3] == '\t')) {
            q += 4;
            while (q < le && (*q == ' ' || *q == '\t')) q++;
            const char *ns = q;
            while (q < le && (kisalpha(*q) || kisdigit(*q) || *q == '-')) q++;
            size_t nl = (size_t)(q - ns);
            while (q < le && kisspace(*q)) q++;
            if (!nl || nl >= 32 || (q < le && *q != '#')) {
                ksnprintf(err, errlen, "bad 'use' line: %.*s", (int)(le - ls), ls);
                kfree(out); return 0;
            }
            char lname[32];
            memcpy(lname, ns, nl); lname[nl] = 0;
            int dup = 0;
            for (int i = 0; i < nused; i++) if (!strcmp(used[i], lname)) dup = 1;
            if (!dup) {
                if (nused == 16) { kstrlcpy(err, "too many libraries", errlen); kfree(out); return 0; }
                char path[FS_PATH];
                ksnprintf(path, sizeof path, "%s/%s.slop", p_lib, lname);
                fs_node *f = fs_lookup(path);
                if (!f || f->dir) {
                    ksnprintf(err, errlen, "library '%s' is not installed (try: spm install %s)", lname, lname);
                    kfree(out); return 0;
                }
                kstrlcpy(used[nused++], lname, 32);
                libs[nlibs++] = f->data;
            }
            ls = le; /* blank the line */
        }
        size_t n = (size_t)(le - ls) + 1;
        if (len + n + 1 > cap) {
            cap = (len + n + 1) * 2;
            char *o2 = krealloc(out, cap);
            if (!o2) { kfree(out); kstrlcpy(err, "out of memory", errlen); return 0; }
            out = o2;
        }
        memcpy(out + len, ls, (size_t)(le - ls));
        len += (size_t)(le - ls);
        out[len++] = '\n';
    }
    /* pass 2: append libraries (functions are hoisted, so order doesn't matter) */
    for (int i = 0; i < nlibs; i++) {
        size_t n = strlen(libs[i]);
        if (len + n + 64 > cap) {
            cap = (len + n + 64) * 2;
            char *o2 = krealloc(out, cap);
            if (!o2) { kfree(out); kstrlcpy(err, "out of memory", errlen); return 0; }
            out = o2;
        }
        const char *hdr = "\n# ---- linked library ----\n";
        memcpy(out + len, hdr, strlen(hdr)); len += strlen(hdr);
        memcpy(out + len, libs[i], n); len += n;
        out[len++] = '\n';
    }
    out[len] = 0;
    return out;
}
