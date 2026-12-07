/**
 * @file    mathtext.c
 *
 * Math as text: a TeX subset rendered with Unicode characters, and read aloud.
 *
 * Lecture slides need equations, but a terminal has no fonts to switch to.
 * What it does have is Unicode: superscript digits, box-drawing characters,
 * the tall bracket pieces ⎛⎜⎝ and ⌠⎮⌡, Greek letters and mathematical
 * operators.  This file turns TeX source into pictures made of those characters,
 * in three stages.
 *
 * **1. Parse** (recursive descent) TeX into a small tree of MNode:
 *
 * @verbatim
 *     SEQ     a horizontal list            SYM    one glyph with a class
 *     TEXT    upright text / function      FRAC   numerator over denominator
 *     SQRT    radical, optional index      SCRIPT base with ^sup and _sub
 *     BIGOP   sum / integral / lim         DELIM  bracketed group, can grow
 *     ACCENT  hat, bar, vec ...            MATRIX rows x columns of cells
 * @endverbatim
 *
 * Each SYM keeps a TeX-like class (ordinary, binary operator, relation,
 * punctuation, open, close, function) because spacing depends on it: in
 * "a - b" the minus is binary and gets spaces, in "-b" it is unary and does not.
 *
 * **2. Lay out** each node as a Box: a rectangle of character cells plus the
 * row of its baseline.  The whole engine is built from three operations:
 *
 * @verbatim
 *     hcat(a, b)          side by side, baselines aligned
 *     vstack(t, m, b)     stacked and centred (fractions, limits)
 *     attach(B, S, T)     scripts at the upper/lower right
 * @endverbatim
 *
 * A *linear* mode produces one line only (a/b, √(x), x^(n+1)) for inline math
 * in running text and titles.  Superscripts and subscripts use Unicode
 * superscript/subscript characters whenever every character has one (x², aᵢⱼ,
 * Aᵀ) and fall back to raising or lowering a box otherwise.
 *
 * **3. Speak**: the same tree is walked to produce words for text-to-speech:
 * "x equals the fraction minus b plus or minus the square root of b squared
 * minus 4 a c, over 2 a".  Commas mark where a fraction or root ends so the
 * voice pauses where a reader's eye would.
 *
 * @author  Sandeep Mathew
 * @copyright Public Domain - all rights waived.
 */
#include "mathtext.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ======================================================================== tree */

enum
{
    M_SEQ,
    M_SYM,
    M_TEXT,
    M_FRAC,
    M_SQRT,
    M_SCRIPT,
    M_BIGOP,
    M_DELIM,
    M_ACCENT,
    M_MATRIX,
    M_SPACE
};
enum
{
    C_ORD,
    C_BIN,
    C_REL,
    C_PUNCT,
    C_OPEN,
    C_CLOSE,
    C_FUNC
};
enum
{
    BIG_SUM,
    BIG_INT,
    BIG_LIM
};
enum
{
    MX_PLAIN,
    MX_ALIGN,
    MX_CASES
};
enum
{
    AC_COMB,
    AC_OVER,
    AC_UNDER,
    AC_ARROW,
    AC_HAT,
    AC_TILDE
};

typedef struct MNode MNode;
struct MNode
{
    int type, cls;
    char *text, *text2; /* SYM/TEXT glyphs, BIGOP glyph; DELIM left/right */
    const char *speak;  /* spoken form */
    MNode *a, *b, *c;   /* FRAC a/b; SQRT a,[b]; SCRIPT a^b_c; BIGOP [a] ^b _c; DELIM a; ACCENT a */
    uint32_t comb;
    int acc, big, flag; /* flag: FRAC no bar (binom); DELIM auto parens */
    MNode **k;
    int nk, ck;
    int rows, cols, mtype;
    int space;
};

/**
 * Name:        node
 *
 * @brief       Allocate a zeroed tree node.
 *
 * Inputs:
 * @param[in]     type       one of the M_* node types.
 *
 * Outputs:
 * @return       New node.
 */
static MNode *node(int type)
{
    MNode *n = xcalloc(1, sizeof *n);
    n->type = type;
    return n;
}

/**
 * Name:        push
 *
 * @brief       Append a child to a SEQ (or MATRIX) node.
 *
 * Description: NULL children are ignored, which lets parse functions return NULL for "nothing
 *              to add" (spacing hints, `\label`...).
 *
 * Inputs:
 * @param[in,out] seq        parent node.
 * @param[in]     k          child node (ownership passes to seq).
 *
 * Outputs:
 *                seq        (updated in place, see Inputs)
 * @return       Nothing.
 */
static void push(MNode *seq, MNode *k)
{
    if (!k)
        return;
    if (seq->nk == seq->ck)
    {
        seq->ck = seq->ck ? seq->ck * 2 : 8;
        seq->k = xrealloc(seq->k, sizeof(MNode *) * (size_t)seq->ck);
    }
    seq->k[seq->nk++] = k;
}

/**
 * Name:        nfree
 *
 * @brief       Free a tree recursively.
 *
 * Inputs:
 * @param[in]     n          root (may be NULL).
 *
 * Outputs:
 * @return       Nothing.
 */
static void nfree(MNode *n)
{
    if (!n)
        return;
    free(n->text);
    free(n->text2);
    nfree(n->a);
    nfree(n->b);
    nfree(n->c);
    for (int i = 0; i < n->nk; i++)
        nfree(n->k[i]);
    free(n->k);
    free(n);
}

/**
 * Name:        sym
 *
 * @brief       Make a symbol node.
 *
 * Inputs:
 * @param[in]     glyph      UTF-8 text to draw.
 * @param[in]     cls        spacing class (C_ORD, C_BIN, C_REL ...).
 * @param[in]     speak      words for TTS, or NULL to speak the glyph itself.
 *
 * Outputs:
 * @return       New node.
 */
static MNode *sym(const char *glyph, int cls, const char *speak)
{
    MNode *n = node(M_SYM);
    n->text = xstrdup(glyph);
    n->cls = cls;
    n->speak = speak;
    return n;
}

/* ======================================================================== tables */

typedef struct
{
    const char *name, *out;
    int cls;
    const char *speak;
} Sym;

static const Sym syms[] = {
    /* greek */
    {"alpha", "α", C_ORD, "alpha"},
    {"beta", "β", C_ORD, "beta"},
    {"gamma", "γ", C_ORD, "gamma"},
    {"delta", "δ", C_ORD, "delta"},
    {"epsilon", "ε", C_ORD, "epsilon"},
    {"varepsilon", "ε", C_ORD, "epsilon"},
    {"zeta", "ζ", C_ORD, "zeta"},
    {"eta", "η", C_ORD, "eta"},
    {"theta", "θ", C_ORD, "theta"},
    {"vartheta", "ϑ", C_ORD, "theta"},
    {"iota", "ι", C_ORD, "iota"},
    {"kappa", "κ", C_ORD, "kappa"},
    {"lambda", "λ", C_ORD, "lambda"},
    {"mu", "μ", C_ORD, "mu"},
    {"nu", "ν", C_ORD, "nu"},
    {"xi", "ξ", C_ORD, "xi"},
    {"omicron", "ο", C_ORD, "omicron"},
    {"pi", "π", C_ORD, "pi"},
    {"varpi", "ϖ", C_ORD, "pi"},
    {"rho", "ρ", C_ORD, "rho"},
    {"varrho", "ϱ", C_ORD, "rho"},
    {"sigma", "σ", C_ORD, "sigma"},
    {"varsigma", "ς", C_ORD, "sigma"},
    {"tau", "τ", C_ORD, "tau"},
    {"upsilon", "υ", C_ORD, "upsilon"},
    {"phi", "φ", C_ORD, "phi"},
    {"varphi", "φ", C_ORD, "phi"},
    {"chi", "χ", C_ORD, "chi"},
    {"psi", "ψ", C_ORD, "psi"},
    {"omega", "ω", C_ORD, "omega"},
    {"Gamma", "Γ", C_ORD, "capital gamma"},
    {"Delta", "Δ", C_ORD, "capital delta"},
    {"Theta", "Θ", C_ORD, "capital theta"},
    {"Lambda", "Λ", C_ORD, "capital lambda"},
    {"Xi", "Ξ", C_ORD, "capital xi"},
    {"Pi", "Π", C_ORD, "capital pi"},
    {"Sigma", "Σ", C_ORD, "capital sigma"},
    {"Upsilon", "Υ", C_ORD, "capital upsilon"},
    {"Phi", "Φ", C_ORD, "capital phi"},
    {"Psi", "Ψ", C_ORD, "capital psi"},
    {"Omega", "Ω", C_ORD, "capital omega"},
    /* binary operators */
    {"pm", "±", C_BIN, "plus or minus"},
    {"mp", "∓", C_BIN, "minus or plus"},
    {"times", "×", C_BIN, "times"},
    {"div", "÷", C_BIN, "divided by"},
    {"cdot", "·", C_BIN, "times"},
    {"ast", "∗", C_BIN, "star"},
    {"star", "⋆", C_BIN, "star"},
    {"circ", "∘", C_BIN, "composed with"},
    {"bullet", "•", C_BIN, "dot"},
    {"oplus", "⊕", C_BIN, "o plus"},
    {"ominus", "⊖", C_BIN, "o minus"},
    {"otimes", "⊗", C_BIN, "tensor"},
    {"odot", "⊙", C_BIN, "o dot"},
    {"cup", "∪", C_BIN, "union"},
    {"cap", "∩", C_BIN, "intersect"},
    {"setminus", "∖", C_BIN, "minus"},
    {"wedge", "∧", C_BIN, "and"},
    {"land", "∧", C_BIN, "and"},
    {"vee", "∨", C_BIN, "or"},
    {"lor", "∨", C_BIN, "or"},
    {"bmod", "mod", C_BIN, "mod"},
    {"amalg", "⨿", C_BIN, "amalgam"},
    /* relations */
    {"le", "≤", C_REL, "is less than or equal to"},
    {"leq", "≤", C_REL, "is less than or equal to"},
    {"ge", "≥", C_REL, "is greater than or equal to"},
    {"geq", "≥", C_REL, "is greater than or equal to"},
    {"ne", "≠", C_REL, "is not equal to"},
    {"neq", "≠", C_REL, "is not equal to"},
    {"approx", "≈", C_REL, "is approximately"},
    {"equiv", "≡", C_REL, "is equivalent to"},
    {"sim", "∼", C_REL, "is similar to"},
    {"simeq", "≃", C_REL, "is similar to"},
    {"cong", "≅", C_REL, "is congruent to"},
    {"propto", "∝", C_REL, "is proportional to"},
    {"ll", "≪", C_REL, "is much less than"},
    {"gg", "≫", C_REL, "is much greater than"},
    {"in", "∈", C_REL, "in"},
    {"notin", "∉", C_REL, "not in"},
    {"ni", "∋", C_REL, "contains"},
    {"subset", "⊂", C_REL, "is a subset of"},
    {"subseteq", "⊆", C_REL, "is a subset of"},
    {"supset", "⊃", C_REL, "is a superset of"},
    {"supseteq", "⊇", C_REL, "is a superset of"},
    {"to", "→", C_REL, "goes to"},
    {"rightarrow", "→", C_REL, "goes to"},
    {"longrightarrow", "⟶", C_REL, "goes to"},
    {"gets", "←", C_REL, "gets"},
    {"leftarrow", "←", C_REL, "gets"},
    {"Rightarrow", "⇒", C_REL, "implies"},
    {"implies", "⟹", C_REL, "implies"},
    {"Longrightarrow", "⟹", C_REL, "implies"},
    {"Leftarrow", "⇐", C_REL, "is implied by"},
    {"impliedby", "⟸", C_REL, "is implied by"},
    {"iff", "⟺", C_REL, "if and only if"},
    {"Leftrightarrow", "⇔", C_REL, "if and only if"},
    {"leftrightarrow", "↔", C_REL, "corresponds to"},
    {"mapsto", "↦", C_REL, "maps to"},
    {"uparrow", "↑", C_REL, "up"},
    {"downarrow", "↓", C_REL, "down"},
    {"perp", "⊥", C_REL, "is perpendicular to"},
    {"parallel", "∥", C_REL, "is parallel to"},
    {"mid", "∣", C_REL, "such that"},
    {"vdash", "⊢", C_REL, "proves"},
    {"models", "⊨", C_REL, "models"},
    {"coloneqq", "≔", C_REL, "is defined as"},
    {"doteq", "≐", C_REL, "approaches"},
    {"prec", "≺", C_REL, "precedes"},
    {"succ", "≻", C_REL, "succeeds"},
    {"preceq", "⪯", C_REL, "precedes or equals"},
    {"succeq", "⪰", C_REL, "succeeds or equals"},
    {"lt", "<", C_REL, "is less than"},
    {"gt", ">", C_REL, "is greater than"},
    {"nleq", "≰", C_REL, "is not less than or equal to"},
    /* ordinary symbols */
    {"infty", "∞", C_ORD, "infinity"},
    {"partial", "∂", C_ORD, "partial"},
    {"nabla", "∇", C_ORD, "del"},
    {"hbar", "ℏ", C_ORD, "h bar"},
    {"ell", "ℓ", C_ORD, "ell"},
    {"Re", "ℜ", C_ORD, "the real part of"},
    {"Im", "ℑ", C_ORD, "the imaginary part of"},
    {"aleph", "ℵ", C_ORD, "aleph"},
    {"forall", "∀", C_ORD, "for all"},
    {"exists", "∃", C_ORD, "there exists"},
    {"nexists", "∄", C_ORD, "there is no"},
    {"neg", "¬", C_ORD, "not"},
    {"lnot", "¬", C_ORD, "not"},
    {"emptyset", "∅", C_ORD, "the empty set"},
    {"varnothing", "∅", C_ORD, "the empty set"},
    {"angle", "∠", C_ORD, "angle"},
    {"triangle", "△", C_ORD, "triangle"},
    {"degree", "°", C_ORD, "degrees"},
    {"prime", "′", C_ORD, "prime"},
    {"ldots", "…", C_ORD, "and so on"},
    {"cdots", "⋯", C_ORD, "and so on"},
    {"dots", "…", C_ORD, "and so on"},
    {"vdots", "⋮", C_ORD, "and so on"},
    {"ddots", "⋱", C_ORD, "and so on"},
    {"therefore", "∴", C_ORD, "therefore"},
    {"because", "∵", C_ORD, "because"},
    {"top", "⊤", C_ORD, "top"},
    {"bot", "⊥", C_ORD, "bottom"},
    {"dagger", "†", C_ORD, "dagger"},
    {"ddagger", "‡", C_ORD, "double dagger"},
    {"checkmark", "✓", C_ORD, "check"},
    {"square", "□", C_ORD, "square"},
    {"Box", "□", C_ORD, "box"},
    {"qed", "∎", C_ORD, "q e d"},
    {"blacksquare", "■", C_ORD, ""},
    {"sharp", "♯", C_ORD, "sharp"},
    {"flat", "♭", C_ORD, "flat"},
    {"surd", "√", C_ORD, "root"},
    {"colon", ":", C_PUNCT, "such that"},
    {"langle", "⟨", C_OPEN, ""},
    {"rangle", "⟩", C_CLOSE, ""},
    {"lfloor", "⌊", C_OPEN, "the floor of"},
    {"rfloor", "⌋", C_CLOSE, ""},
    {"lceil", "⌈", C_OPEN, "the ceiling of"},
    {"rceil", "⌉", C_CLOSE, ""},
    {"lbrace", "{", C_OPEN, ""},
    {"rbrace", "}", C_CLOSE, ""},
    {"vert", "|", C_ORD, ""},
    {"lvert", "|", C_OPEN, ""},
    {"rvert", "|", C_CLOSE, ""},
    {"Vert", "‖", C_ORD, "norm"},
    {"lVert", "‖", C_OPEN, "the norm of"},
    {"rVert", "‖", C_CLOSE, ""},
    {NULL, NULL, 0, NULL}};

typedef struct
{
    const char *name, *out, *speak;
    int big;
} BigOp;
static const BigOp bigops[] = {{"sum", "∑", "the sum", BIG_SUM},
                               {"prod", "∏", "the product", BIG_SUM},
                               {"coprod", "∐", "the coproduct", BIG_SUM},
                               {"bigcup", "⋃", "the union", BIG_SUM},
                               {"bigcap", "⋂", "the intersection", BIG_SUM},
                               {"bigoplus", "⨁", "the direct sum", BIG_SUM},
                               {"bigotimes", "⨂", "the tensor product", BIG_SUM},
                               {"bigvee", "⋁", "the disjunction", BIG_SUM},
                               {"bigwedge", "⋀", "the conjunction", BIG_SUM},
                               {"int", "∫", "the integral", BIG_INT},
                               {"iint", "∬", "the double integral", BIG_INT},
                               {"iiint", "∭", "the triple integral", BIG_INT},
                               {"oint", "∮", "the contour integral", BIG_INT},
                               {"lim", "lim", "the limit", BIG_LIM},
                               {"limsup", "lim sup", "the limit superior", BIG_LIM},
                               {"liminf", "lim inf", "the limit inferior", BIG_LIM},
                               {"max", "max", "the maximum", BIG_LIM},
                               {"min", "min", "the minimum", BIG_LIM},
                               {"sup", "sup", "the supremum", BIG_LIM},
                               {"inf", "inf", "the infimum", BIG_LIM},
                               {"argmax", "argmax", "the arg max", BIG_LIM},
                               {"argmin", "argmin", "the arg min", BIG_LIM},
                               {"det", "det", "the determinant of", BIG_LIM},
                               {"Pr", "Pr", "the probability", BIG_LIM},
                               {"gcd", "gcd", "the g c d", BIG_LIM},
                               {NULL, NULL, NULL, 0}};

typedef struct
{
    const char *name, *speak;
} Func;
static const Func funcs[] = {{"sin", "sine"},
                             {"cos", "cosine"},
                             {"tan", "tangent"},
                             {"cot", "cotangent"},
                             {"sec", "secant"},
                             {"csc", "cosecant"},
                             {"sinh", "hyperbolic sine"},
                             {"cosh", "hyperbolic cosine"},
                             {"tanh", "hyperbolic tangent"},
                             {"coth", "hyperbolic cotangent"},
                             {"arcsin", "arc sine"},
                             {"arccos", "arc cosine"},
                             {"arctan", "arc tangent"},
                             {"log", "log"},
                             {"ln", "natural log"},
                             {"lg", "log"},
                             {"exp", "exp"},
                             {"dim", "the dimension of"},
                             {"ker", "the kernel of"},
                             {"deg", "the degree of"},
                             {"lcm", "the l c m of"},
                             {"arg", "the argument of"},
                             {"hom", "hom"},
                             {"mod", "mod"},
                             {"tr", "trace"},
                             {"rank", "rank"},
                             {"sgn", "sign"},
                             {NULL, NULL}};

/**
 * Name:        find_sym
 *
 * @brief       Look up a `\command` in the symbol table.
 *
 * Inputs:
 * @param[in]     n          command name without backslash.
 *
 * Outputs:
 * @return       Table entry, or NULL.
 */
static const Sym *find_sym(const char *n)
{
    for (const Sym *s = syms; s->name; s++)
        if (strcmp(s->name, n) == 0)
            return s;
    return NULL;
}

/**
 * Name:        char_class
 *
 * @brief       Spacing class and spoken form of a plain character.
 *
 * Inputs:
 * @param[in]     c          code point.
 *
 * Outputs:
 * @param[out]    speak      receives the spoken form or NULL.
 * @return       C_* class.
 */
static int char_class(uint32_t c, const char **speak)
{
    *speak = NULL;
    switch (c)
    {
    case '+':
        *speak = "plus";
        return C_BIN;
    case '-':
    case 0x2212:
        *speak = "minus";
        return C_BIN;
    case '*':
        *speak = "times";
        return C_BIN;
    case '=':
        *speak = "equals";
        return C_REL;
    case '<':
        *speak = "is less than";
        return C_REL;
    case '>':
        *speak = "is greater than";
        return C_REL;
    case ':':
        *speak = "such that";
        return C_PUNCT;
    case ',':
        *speak = ",";
        return C_PUNCT;
    case ';':
        *speak = ";";
        return C_PUNCT;
    case '(':
    case '[':
        return C_OPEN;
    case ')':
    case ']':
        return C_CLOSE;
    case '!':
        *speak = "factorial";
        return C_ORD;
    case '/':
        *speak = "over";
        return C_ORD;
    case '|':
        *speak = "bar";
        return C_ORD;
    case '.':
        *speak = "point";
        return C_ORD;
    }
    return C_ORD;
}

/* ======================================================================== parser */

typedef struct
{
    const char *p;
} P;

/**
 * Name:        skipws
 *
 * @brief       Skip whitespace in the TeX source (TeX ignores it in math mode).
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       Nothing.
 */
static void skipws(P *ps)
{
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r')
        ps->p++;
}

/**
 * Name:        at_cmd
 *
 * @brief       Test whether the input is at a specific `\command`.
 *
 * Description: The name must not be followed by another letter, so at_cmd(p, "right") is false
 *              for `\rightarrow`.
 *
 * Inputs:
 * @param[in]     p          input position.
 * @param[in]     name       command name without backslash.
 *
 * Outputs:
 * @return       1 if so, else 0.
 */
static int at_cmd(const char *p, const char *name)
{
    size_t n = strlen(name);
    return p[0] == '\\' && strncmp(p + 1, name, n) == 0 && !isalpha((unsigned char)p[1 + n]);
}

static MNode *parse_seq(P *ps, int paren);
static MNode *parse_atom(P *ps, int single);

/**
 * Name:        parse_arg
 *
 * @brief       Parse one argument: a {group}, a `\command` or a single character.
 *
 * Description: TeX semantics: x^23 means x²3, so a bare argument is one character only.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       Node (an empty SEQ if nothing is there).
 */
static MNode *parse_arg(P *ps)
{
    skipws(ps);
    if (!*ps->p || *ps->p == '}' || *ps->p == '&')
        return node(M_SEQ);
    MNode *n = parse_atom(ps, 1);
    return n ? n : node(M_SEQ);
}

/**
 * Name:        raw_group
 *
 * @brief       Read the raw text of a {group} without parsing it.
 *
 * Description: Used for `\text{...}`, `\mathbb{...}`, environment names and the like.  Nested
 *              braces are balanced and \{ \} \$ escapes are unescaped.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       New heap string.
 */
static char *raw_group(P *ps)
{
    skipws(ps);
    if (*ps->p != '{')
    {
        if (!*ps->p)
            return xstrdup("");
        uint32_t cp;
        int n = utf8_decode(ps->p, &cp);
        char *s = xstrndup(ps->p, (size_t)n);
        ps->p += n;
        return s;
    }
    ps->p++;
    int depth = 1;
    Str b;
    str_init(&b);
    while (*ps->p)
    {
        if (*ps->p == '\\' && ps->p[1])
        { /* \{ \} \$ ... */
            if (strchr("{}$%#&_ ", ps->p[1]))
            {
                str_addc(&b, ps->p[1]);
                ps->p += 2;
                continue;
            }
        }
        if (*ps->p == '{')
            depth++;
        if (*ps->p == '}' && --depth == 0)
        {
            ps->p++;
            break;
        }
        str_addc(&b, *ps->p++);
    }
    return str_take(&b);
}

/**
 * Name:        read_delim
 *
 * @brief       Read the delimiter that follows `\left` or `\right`.
 *
 * Description: Accepts a character, \{ \} \| or a symbolic command such as `\langle`.  "."
 *              means no delimiter and yields an empty string.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       New heap string with the delimiter glyph.
 */
static char *read_delim(P *ps)
{
    skipws(ps);
    if (!*ps->p)
        return xstrdup("");
    if (*ps->p == '.')
    {
        ps->p++;
        return xstrdup("");
    }
    if (*ps->p == '\\')
    {
        const char *s = ps->p + 1;
        if (*s == '{' || *s == '}')
        {
            ps->p += 2;
            return xstrdup(*s == '{' ? "{" : "}");
        }
        if (*s == '|')
        {
            ps->p += 2;
            return xstrdup("‖");
        }
        const char *e = s;
        while (isalpha((unsigned char)*e))
            e++;
        char name[32];
        snprintf(name, sizeof name, "%.*s", (int)(e - s), s);
        ps->p = e;
        const Sym *sy = find_sym(name);
        if (sy)
            return xstrdup(sy->out);
        return xstrdup("");
    }
    uint32_t cp;
    int n = utf8_decode(ps->p, &cp);
    char *d = xstrndup(ps->p, (size_t)n);
    ps->p += n;
    return d;
}

/**
 * Name:        make_delim
 *
 * @brief       Make a DELIM node around a body.
 *
 * Inputs:
 * @param[in]     l          left glyph (heap string, may be "").
 * @param[in]     body       enclosed node.
 * @param[in]     r          right glyph (heap string, may be "").
 * @param[in]     autoflag   1 for brackets typed without `\left`/`\right`.
 *
 * Outputs:
 * @return       New node.
 */
static MNode *make_delim(char *l, MNode *body, char *r, int autoflag)
{
    MNode *d = node(M_DELIM);
    d->text = l;
    d->text2 = r;
    d->a = body;
    d->flag = autoflag;
    return d;
}

/**
 * Name:        parse_env
 *
 * @brief       Parse a `\begin{env}` ... `\end{env}` block (also used for the top level).
 *
 * Description: Cells are separated by & and rows by `\\`.  The environment name selects the
 *              brackets (pmatrix, bmatrix, Bmatrix, vmatrix, Vmatrix), alignment (cases: left;
 *              align: alternate right/left like TeX) or nothing (matrix, array).  A trailing
 *              empty row from a final `\\` is dropped.  Called with env "" for the whole
 *              formula, so top-level & and `\\` give aligned multi-line equations.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 * @param[in]     env        environment name.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       MATRIX node, possibly wrapped in a DELIM.
 */
static MNode *parse_env(P *ps, const char *env)
{
    MNode *m = node(M_MATRIX);
    const char *l = "", *r = "";
    m->mtype = MX_PLAIN;
    if (!strcmp(env, "pmatrix"))
    {
        l = "(";
        r = ")";
    }
    else if (!strcmp(env, "bmatrix"))
    {
        l = "[";
        r = "]";
    }
    else if (!strcmp(env, "Bmatrix"))
    {
        l = "{";
        r = "}";
    }
    else if (!strcmp(env, "vmatrix"))
    {
        l = "|";
        r = "|";
    }
    else if (!strcmp(env, "Vmatrix"))
    {
        l = "‖";
        r = "‖";
    }
    else if (!strcmp(env, "cases"))
    {
        l = "{";
        m->mtype = MX_CASES;
    }
    else if (!strcmp(env, "array"))
    {
        free(raw_group(ps));
    }
    else if (strstr(env, "align") || !strcmp(env, "split") || strstr(env, "gather") ||
             !strcmp(env, "eqnarray") || strstr(env, "equation"))
    {
        m->mtype = MX_ALIGN;
        if (!strcmp(env, "alignat") || !strcmp(env, "alignat*"))
            free(raw_group(ps));
    }

    /* collect cells row by row */
    MNode **cells = NULL;
    int *rowof = NULL, *colof = NULL, nc = 0, cap = 0, row = 0, col = 0, maxcol = 0;
    for (;;)
    {
        MNode *cell = parse_seq(ps, 0);
        if (nc == cap)
        {
            cap = cap ? cap * 2 : 16;
            cells = xrealloc(cells, sizeof(MNode *) * (size_t)cap);
            rowof = xrealloc(rowof, sizeof(int) * (size_t)cap);
            colof = xrealloc(colof, sizeof(int) * (size_t)cap);
        }
        cells[nc] = cell;
        rowof[nc] = row;
        colof[nc] = col;
        nc++;
        if (col + 1 > maxcol)
            maxcol = col + 1;
        skipws(ps);
        if (*ps->p == '&')
        {
            ps->p++;
            col++;
            continue;
        }
        if (ps->p[0] == '\\' && ps->p[1] == '\\')
        {
            ps->p += 2;
            skipws(ps);
            if (*ps->p == '[')
            {
                while (*ps->p && *ps->p != ']')
                    ps->p++;
                if (*ps->p)
                    ps->p++;
            }
            row++;
            col = 0;
            continue;
        }
        if (at_cmd(ps->p, "end"))
        {
            ps->p += 4;
            free(raw_group(ps));
            break;
        }
        if (*ps->p == '}' && !*env)
        {
            ps->p++;
            continue;
        } /* stray brace at top level */
        if (at_cmd(ps->p, "right"))
        {
            ps->p += 6;
            free(read_delim(ps));
            continue;
        }
        break;
    }
    /* drop a trailing empty row produced by a final \\ */
    int rows = row + 1;
    if (rows > 1)
    {
        int empty = 1;
        for (int i = 0; i < nc; i++)
            if (rowof[i] == row && cells[i]->nk)
                empty = 0;
        if (empty)
            rows--;
    }
    m->rows = rows;
    m->cols = maxcol;
    m->nk = m->ck = rows * maxcol;
    m->k = xcalloc((size_t)m->nk, sizeof(MNode *));
    for (int i = 0; i < nc; i++)
    {
        if (rowof[i] < rows)
            m->k[rowof[i] * maxcol + colof[i]] = cells[i];
        else
            nfree(cells[i]);
    }
    for (int i = 0; i < m->nk; i++)
        if (!m->k[i])
            m->k[i] = node(M_SEQ);
    free(cells);
    free(rowof);
    free(colof);
    if (*l || *r)
        return make_delim(xstrdup(l), m, xstrdup(r), 0);
    return m;
}

/**
 * Name:        map_bb
 *
 * @brief       Map a letter to its blackboard-bold form (`\mathbb`).
 *
 * Inputs:
 * @param[in]     c          code point.
 *
 * Outputs:
 * @return       ℕ ℤ ℚ ℝ ℂ ... or c unchanged.
 */
static uint32_t map_bb(uint32_t c)
{
    switch (c)
    {
    case 'N':
        return 0x2115;
    case 'Z':
        return 0x2124;
    case 'Q':
        return 0x211A;
    case 'R':
        return 0x211D;
    case 'C':
        return 0x2102;
    case 'P':
        return 0x2119;
    case 'H':
        return 0x210D;
    case '1':
        return 0x1D7D9;
    }
    return c;
}

/**
 * Name:        map_cal
 *
 * @brief       Map a letter to its script form (`\mathcal`).
 *
 * Description: Only letters with a Basic Multilingual Plane form are mapped, because astral-
 *              plane math letters are missing from many terminal fonts.
 *
 * Inputs:
 * @param[in]     c          code point.
 *
 * Outputs:
 * @return       Script letter or c unchanged.
 */
static uint32_t map_cal(uint32_t c)
{
    switch (c)
    {
    case 'B':
        return 0x212C;
    case 'E':
        return 0x2130;
    case 'F':
        return 0x2131;
    case 'H':
        return 0x210B;
    case 'I':
        return 0x2110;
    case 'L':
        return 0x2112;
    case 'M':
        return 0x2133;
    case 'R':
        return 0x211B;
    }
    return c;
}

/**
 * Name:        mapped_text
 *
 * @brief       Make a TEXT node by mapping every character of a string.
 *
 * Inputs:
 * @param[in]     raw        heap string (ownership passes to the node, kept as the spoken
 *                           form).
 * @param[in]     fn         character mapping function.
 *
 * Outputs:
 * @return       New node.
 */
static MNode *mapped_text(char *raw, uint32_t (*fn)(uint32_t))
{
    Str b;
    str_init(&b);
    for (const char *s = raw; *s;)
    {
        uint32_t cp;
        s += utf8_decode(s, &cp);
        str_add_cp(&b, fn(cp));
    }
    MNode *n = node(M_TEXT);
    n->text = str_take(&b);
    n->cls = C_ORD;
    n->text2 = raw; /* spoken form */
    return n;
}

/**
 * Name:        accent
 *
 * @brief       Parse an accent command's argument and wrap it.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 * @param[in]     acc        accent style (AC_*).
 * @param[in]     comb       combining character used on single letters.
 * @param[in]     speak      spoken suffix, e.g. "hat".
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       New ACCENT node.
 */
static MNode *accent(P *ps, int acc, uint32_t comb, const char *speak)
{
    MNode *n = node(M_ACCENT);
    n->acc = acc;
    n->comb = comb;
    n->speak = speak;
    n->a = parse_arg(ps);
    return n;
}

/**
 * Name:        parse_command
 *
 * @brief       Parse one `\command` and whatever arguments it takes.
 *
 * Description: The big dispatcher: fractions, binomials, roots, text, fonts,
 *              `\left`...`\right`, environments, accents, `\not`, spacing, `\overset`, big
 *              operators, function names and the symbol table.  Unknown commands become their
 *              own name as text so a typo is visible instead of vanishing.
 *
 * Inputs:
 * @param[in,out] ps         parser state, positioned at the backslash.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       New node, or NULL for commands that only affect spacing or size.
 */
static MNode *parse_command(P *ps)
{
    ps->p++; /* backslash */
    if (!isalpha((unsigned char)*ps->p))
    {
        char c = *ps->p;
        if (!c)
            return NULL;
        ps->p++;
        MNode *sp;
        switch (c)
        {
        case ',':
        case ':':
        case '>':
        case ' ':
            sp = node(M_SPACE);
            sp->space = 1;
            return sp;
        case ';':
            sp = node(M_SPACE);
            sp->space = 1;
            return sp;
        case '!':
            return NULL;
        case '{':
            return sym("{", C_OPEN, "");
        case '}':
            return sym("}", C_CLOSE, "");
        case '|':
            return sym("‖", C_ORD, "norm");
        case '\\':
            return NULL;
        default:
        {
            char s[2] = {c, 0};
            return sym(s, C_ORD, NULL);
        }
        }
    }
    const char *s = ps->p;
    while (isalpha((unsigned char)*ps->p))
        ps->p++;
    char name[48];
    snprintf(name, sizeof name, "%.*s", (int)(ps->p - s), s);
    if (*ps->p == '*')
        ps->p++; /* starred variants */

    if (!strcmp(name, "frac") || !strcmp(name, "dfrac") || !strcmp(name, "tfrac") ||
        !strcmp(name, "cfrac"))
    {
        MNode *n = node(M_FRAC);
        n->a = parse_arg(ps);
        n->b = parse_arg(ps);
        return n;
    }
    if (!strcmp(name, "binom") || !strcmp(name, "dbinom") || !strcmp(name, "tbinom") ||
        !strcmp(name, "choose"))
    {
        MNode *n = node(M_FRAC);
        n->flag = 1;
        n->a = parse_arg(ps);
        n->b = parse_arg(ps);
        return make_delim(xstrdup("("), n, xstrdup(")"), 0);
    }
    if (!strcmp(name, "sqrt"))
    {
        MNode *n = node(M_SQRT);
        skipws(ps);
        if (*ps->p == '[')
        {
            const char *st = ++ps->p;
            int depth = 0;
            while (*ps->p && !(*ps->p == ']' && depth == 0))
            {
                if (*ps->p == '{')
                    depth++;
                if (*ps->p == '}')
                    depth--;
                ps->p++;
            }
            char *idx = xstrndup(st, (size_t)(ps->p - st));
            if (*ps->p)
                ps->p++;
            P sub = {idx};
            n->b = parse_seq(&sub, 0);
            free(idx);
        }
        n->a = parse_arg(ps);
        return n;
    }
    if (!strcmp(name, "text") || !strcmp(name, "textrm") || !strcmp(name, "textit") ||
        !strcmp(name, "textbf") || !strcmp(name, "textsf") || !strcmp(name, "texttt") ||
        !strcmp(name, "mbox") || !strcmp(name, "mathrm") || !strcmp(name, "operatorname") ||
        !strcmp(name, "textnormal") || !strcmp(name, "hbox"))
    {
        MNode *n = node(M_TEXT);
        n->text = raw_group(ps);
        n->cls = !strcmp(name, "operatorname") ? C_FUNC : C_ORD;
        return n;
    }
    if (!strcmp(name, "mathbf") || !strcmp(name, "mathit") || !strcmp(name, "mathsf") ||
        !strcmp(name, "mathtt") || !strcmp(name, "boldsymbol") || !strcmp(name, "bm") ||
        !strcmp(name, "mathnormal") || !strcmp(name, "boxed") || !strcmp(name, "underbrace") ||
        !strcmp(name, "overbrace"))
        return parse_arg(ps);
    if (!strcmp(name, "mathbb"))
        return mapped_text(raw_group(ps), map_bb);
    if (!strcmp(name, "mathcal") || !strcmp(name, "mathscr"))
        return mapped_text(raw_group(ps), map_cal);
    if (!strcmp(name, "left"))
    {
        char *l = read_delim(ps);
        MNode *body = parse_seq(ps, 0);
        char *r = xstrdup("");
        if (at_cmd(ps->p, "right"))
        {
            ps->p += 6;
            free(r);
            r = read_delim(ps);
        }
        return make_delim(l, body, r, 0);
    }
    if (!strcmp(name, "right"))
    {
        free(read_delim(ps));
        return NULL;
    }
    if (!strncmp(name, "big", 3) || !strncmp(name, "Big", 3))
        return NULL; /* \big( etc: size hint */
    if (!strcmp(name, "begin"))
    {
        char *env = raw_group(ps);
        MNode *m = parse_env(ps, env);
        free(env);
        return m;
    }
    if (!strcmp(name, "hat"))
        return accent(ps, AC_COMB, 0x302, "hat");
    if (!strcmp(name, "widehat"))
        return accent(ps, AC_HAT, 0x302, "hat");
    if (!strcmp(name, "bar"))
        return accent(ps, AC_COMB, 0x304, "bar");
    if (!strcmp(name, "overline"))
        return accent(ps, AC_OVER, 0x305, "bar");
    if (!strcmp(name, "underline"))
        return accent(ps, AC_UNDER, 0x332, "underlined");
    if (!strcmp(name, "vec"))
        return accent(ps, AC_COMB, 0x20D7, "vector");
    if (!strcmp(name, "overrightarrow"))
        return accent(ps, AC_ARROW, 0x20D7, "vector");
    if (!strcmp(name, "dot"))
        return accent(ps, AC_COMB, 0x307, "dot");
    if (!strcmp(name, "ddot"))
        return accent(ps, AC_COMB, 0x308, "double dot");
    if (!strcmp(name, "tilde"))
        return accent(ps, AC_COMB, 0x303, "tilde");
    if (!strcmp(name, "widetilde"))
        return accent(ps, AC_TILDE, 0x303, "tilde");
    if (!strcmp(name, "acute"))
        return accent(ps, AC_COMB, 0x301, "acute");
    if (!strcmp(name, "grave"))
        return accent(ps, AC_COMB, 0x300, "grave");
    if (!strcmp(name, "breve"))
        return accent(ps, AC_COMB, 0x306, "breve");
    if (!strcmp(name, "check"))
        return accent(ps, AC_COMB, 0x30C, "check");
    if (!strcmp(name, "not"))
    {
        skipws(ps);
        const char *save = ps->p;
        MNode *a = parse_atom(ps, 1);
        if (a && a->type == M_SYM)
        {
            static const char *pairs[][3] = {{"=", "≠", "is not equal to"},
                                             {"<", "≮", "is not less than"},
                                             {">", "≯", "is not greater than"},
                                             {"∈", "∉", "not in"},
                                             {"⊂", "⊄", "is not a subset of"},
                                             {"≡", "≢", "is not equivalent to"},
                                             {"≤", "≰", "is not less than or equal to"},
                                             {"∼", "≁", "is not similar to"}};
            for (size_t i = 0; i < sizeof pairs / sizeof pairs[0]; i++)
                if (!strcmp(a->text, pairs[i][0]))
                {
                    nfree(a);
                    return sym(pairs[i][1], C_REL, pairs[i][2]);
                }
            a->comb = 0x338;
            return a;
        }
        (void)save;
        return a;
    }
    if (!strcmp(name, "quad"))
    {
        MNode *n = node(M_SPACE);
        n->space = 2;
        return n;
    }
    if (!strcmp(name, "qquad"))
    {
        MNode *n = node(M_SPACE);
        n->space = 4;
        return n;
    }
    if (!strcmp(name, "displaystyle") || !strcmp(name, "textstyle") ||
        !strcmp(name, "scriptstyle") || !strcmp(name, "limits") || !strcmp(name, "nolimits") ||
        !strcmp(name, "nonumber") || !strcmp(name, "notag") || !strcmp(name, "middle") ||
        !strcmp(name, "left."))
        return NULL;
    if (!strcmp(name, "label") || !strcmp(name, "tag"))
    {
        free(raw_group(ps));
        return NULL;
    }
    if (!strcmp(name, "color"))
    {
        free(raw_group(ps));
        return NULL;
    }
    if (!strcmp(name, "textcolor"))
    {
        free(raw_group(ps));
        return parse_arg(ps);
    }
    if (!strcmp(name, "overset") || !strcmp(name, "stackrel") || !strcmp(name, "underset"))
    {
        MNode *n = node(M_BIGOP);
        MNode *top = parse_arg(ps);
        n->a = parse_arg(ps);
        n->big = BIG_LIM;
        n->cls = C_REL;
        if (name[0] == 'u')
            n->c = top;
        else
            n->b = top;
        return n;
    }
    if (!strcmp(name, "pmod"))
    {
        MNode *seq = node(M_SEQ);
        push(seq, sym(" (mod ", C_ORD, "modulo"));
        push(seq, parse_arg(ps));
        push(seq, sym(")", C_ORD, ""));
        return seq;
    }
    for (const BigOp *b = bigops; b->name; b++)
        if (!strcmp(b->name, name))
        {
            MNode *n = node(M_BIGOP);
            n->text = xstrdup(b->out);
            n->speak = b->speak;
            n->big = b->big;
            return n;
        }
    for (const Func *f = funcs; f->name; f++)
        if (!strcmp(f->name, name))
        {
            MNode *n = node(M_TEXT);
            n->text = xstrdup(f->name);
            n->speak = f->speak;
            n->cls = C_FUNC;
            return n;
        }
    const Sym *sy = find_sym(name);
    if (sy)
        return sym(sy->out, sy->cls, sy->speak);
    /* unknown command: show its name so nothing silently disappears */
    MNode *n = node(M_TEXT);
    n->text = xstrdup(name);
    n->cls = C_ORD;
    return n;
}

/**
 * Name:        parse_atom
 *
 * @brief       Parse one atom: group, command, number, bracket group or character.
 *
 * Description: In non-single mode digit runs form one number and "(" ... ")" and "|" ... "|"
 *              become auto-sizing DELIM groups, so (`\frac{a}{b}`) gets tall parentheses
 *              without `\left`/`\right`.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 * @param[in]     single     non-zero inside script/command arguments (one character only).
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       New node, or NULL at end of input.
 */
static MNode *parse_atom(P *ps, int single)
{
    skipws(ps);
    char c = *ps->p;
    if (!c)
        return NULL;
    if (c == '{')
    {
        ps->p++;
        MNode *g = parse_seq(ps, 0);
        if (*ps->p == '}')
            ps->p++;
        return g;
    }
    if (c == '\\')
        return parse_command(ps);
    if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)ps->p[1])))
    {
        const char *st = ps->p;
        if (single)
            ps->p++;
        else
            while (isdigit((unsigned char)*ps->p) ||
                   (*ps->p == '.' && isdigit((unsigned char)ps->p[1])))
                ps->p++;
        MNode *n = node(M_SYM);
        n->text = xstrndup(st, (size_t)(ps->p - st));
        n->cls = C_ORD;
        return n;
    }
    if (c == '(' && !single)
    {
        ps->p++;
        MNode *body = parse_seq(ps, 1);
        char *r = xstrdup("");
        if (*ps->p == ')')
        {
            ps->p++;
            free(r);
            r = xstrdup(")");
        }
        return make_delim(xstrdup("("), body, r, 1);
    }
    if (c == '|' && !single && strchr(ps->p + 1, '|'))
    {
        ps->p++;
        MNode *body = parse_seq(ps, 2);
        if (*ps->p == '|')
        {
            ps->p++;
            return make_delim(xstrdup("|"), body, xstrdup("|"), 1);
        }
        return make_delim(xstrdup("|"), body, xstrdup(""), 1);
    }
    if (c == '~')
    {
        ps->p++;
        MNode *n = node(M_SPACE);
        n->space = 1;
        return n;
    }
    uint32_t cp;
    int n = utf8_decode(ps->p, &cp);
    ps->p += n;
    const char *speak;
    int cls = char_class(cp, &speak);
    if (cp == '-')
        return sym("−", cls, speak);
    if (cp == '\'')
        return sym("′", C_ORD, "prime");
    char buf[8];
    int k = utf8_encode(cp, buf);
    buf[k] = 0;
    return sym(buf, cls, speak);
}

/**
 * Name:        parse_seq
 *
 * @brief       Parse a horizontal list until a closing token.
 *
 * Description: Stops at end, }, &, `\\`, `\right` or `\end`, and in bracket mode at the
 *              matching ) or |.  ^, _ and ' attach scripts to the previous atom.
 *
 * Inputs:
 * @param[in,out] ps         parser state.
 * @param[in]     paren      0 normal, 1 stop at ')', 2 stop at '|'.
 *
 * Outputs:
 *                ps         (updated in place, see Inputs)
 * @return       SEQ node.
 */
static MNode *parse_seq(P *ps, int paren)
{
    MNode *seq = node(M_SEQ);
    for (;;)
    {
        skipws(ps);
        const char *p = ps->p;
        char c = *p;
        if (!c || c == '}' || c == '&')
            break;
        if (paren == 1 && c == ')')
            break;
        if (paren == 2 && c == '|')
            break;
        if (c == '\\' && (p[1] == '\\' || at_cmd(p, "right") || at_cmd(p, "end")))
            break;
        if (c == '^' || c == '_' || c == '\'')
        {
            MNode *base = seq->nk ? seq->k[--seq->nk] : node(M_SEQ);
            MNode *sc;
            if (base->type == M_BIGOP ||
                (base->type == M_SCRIPT && !(c == '^' ? base->b : base->c) && c != '\''))
                sc = base;
            else if (c == '\'' && base->type == M_SCRIPT && base->b && base->b->type == M_SEQ &&
                     base->b->nk && base->b->k[0]->type == M_SYM &&
                     !strcmp(base->b->k[0]->text, "′"))
                sc = base;
            else
            {
                sc = node(M_SCRIPT);
                sc->a = base;
            }
            ps->p++;
            if (c == '\'')
            {
                if (!sc->b)
                    sc->b = node(M_SEQ);
                if (sc->b->type != M_SEQ)
                {
                    MNode *w = node(M_SEQ);
                    push(w, sc->b);
                    sc->b = w;
                }
                push(sc->b, sym("′", C_ORD, "prime"));
            }
            else
            {
                MNode *arg = parse_arg(ps);
                MNode **slot = (c == '^') ? &sc->b : &sc->c;
                if (*slot)
                    nfree(*slot);
                *slot = arg;
            }
            push(seq, sc);
            continue;
        }
        MNode *a = parse_atom(ps, 0);
        if (a)
            push(seq, a);
        else if (ps->p == p)
            ps->p++; /* safety: always make progress */
    }
    return seq;
}

/**
 * Name:        math_parse
 *
 * @brief       Parse a complete formula.
 *
 * Description: A formula without & or `\\` unwraps to its single cell; otherwise it becomes an
 *              aligned MATRIX.
 *
 * Inputs:
 * @param[in]     tex        TeX source (without $ delimiters).
 *
 * Outputs:
 * @return       Root node.
 */
static MNode *math_parse(const char *tex)
{
    P ps = {tex};
    MNode *m = parse_env(&ps, "");
    if (m->type == M_MATRIX && m->rows == 1 && m->cols == 1)
    {
        MNode *only = m->k[0];
        m->k[0] = NULL;
        m->nk = 0;
        nfree(m);
        return only;
    }
    if (m->type == M_MATRIX)
        m->mtype = MX_ALIGN;
    return m;
}

/* ======================================================================== boxes */

typedef struct
{
    uint32_t c, comb;
} MCell;
typedef struct
{
    int w, h, base;
    MCell *cell;
} Box;

/**
 * Name:        box_new
 *
 * @brief       Allocate an empty box.
 *
 * Inputs:
 * @param[in]     w          width in cells.
 * @param[in]     h          height in rows (at least 1).
 * @param[in]     base       baseline row.
 *
 * Outputs:
 * @return       New box.
 */
static Box *box_new(int w, int h, int base)
{
    Box *b = xcalloc(1, sizeof *b);
    b->w = w < 0 ? 0 : w;
    b->h = h < 1 ? 1 : h;
    b->base = base;
    b->cell = xcalloc((size_t)(b->w * b->h) + 1, sizeof(MCell));
    return b;
}

/**
 * Name:        box_free
 *
 * @brief       Free a box.
 *
 * Inputs:
 * @param[in]     b          box (may be NULL).
 *
 * Outputs:
 * @return       Nothing.
 */
static void box_free(Box *b)
{
    if (b)
    {
        free(b->cell);
        free(b);
    }
}

/**
 * Name:        at
 *
 * @brief       Address of a cell in a box.
 *
 * Inputs:
 * @param[in]     b          box.
 * @param[in]     x          column.
 * @param[in]     y          row.
 *
 * Outputs:
 * @return       Pointer to the cell (no bounds check).
 */
static MCell *at(Box *b, int x, int y)
{
    return &b->cell[y * b->w + x];
}

/**
 * Name:        box_set
 *
 * @brief       Set a cell's character, ignoring out-of-range coordinates.
 *
 * Inputs:
 * @param[in,out] b          box.
 * @param[in]     x          column.
 * @param[in]     y          row.
 * @param[in]     c          code point.
 *
 * Outputs:
 *                b          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void box_set(Box *b, int x, int y, uint32_t c)
{
    if (x >= 0 && y >= 0 && x < b->w && y < b->h)
        at(b, x, y)->c = c;
}

/**
 * Name:        box_str
 *
 * @brief       One-row box containing a string.
 *
 * Inputs:
 * @param[in]     s          UTF-8 text.
 *
 * Outputs:
 * @return       New box with baseline 0.
 */
static Box *box_str(const char *s)
{
    int n = 0;
    for (const char *p = s; *p;)
    {
        uint32_t cp;
        p += utf8_decode(p, &cp);
        n++;
    }
    Box *b = box_new(n, 1, 0);
    int i = 0;
    for (const char *p = s; *p;)
    {
        uint32_t cp;
        p += utf8_decode(p, &cp);
        b->cell[i++].c = cp;
    }
    return b;
}

/**
 * Name:        blit
 *
 * @brief       Copy the non-empty cells of one box into another.
 *
 * Description: Empty cells are transparent, so overlapping placements (scripts next to tall
 *              brackets) do not erase each other.
 *
 * Inputs:
 * @param[in,out] d          destination.
 * @param[in]     s          source.
 * @param[in]     x          column of s's left edge in d.
 * @param[in]     y          row of s's top edge in d.
 *
 * Outputs:
 *                d          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void blit(Box *d, const Box *s, int x, int y)
{
    for (int j = 0; j < s->h; j++)
        for (int i = 0; i < s->w; i++)
        {
            const MCell *c = &s->cell[j * s->w + i];
            if (!c->c)
                continue;
            int X = x + i, Y = y + j;
            if (X >= 0 && Y >= 0 && X < d->w && Y < d->h)
                *at(d, X, Y) = *c;
        }
}

/**
 * Name:        hcat
 *
 * @brief       Place two boxes side by side, aligning baselines.
 *
 * Description: The result is tall enough for the larger ascent and the larger descent.  Both
 *              inputs are consumed (freed); either may be NULL.
 *
 * Inputs:
 * @param[in]     a          left box.
 * @param[in]     b          right box.
 *
 * Outputs:
 * @return       New box.
 */
static Box *hcat(Box *a, Box *b)
{
    if (!a)
        return b;
    if (!b)
        return a;
    int above = a->base > b->base ? a->base : b->base;
    int ba = a->h - a->base - 1, bb = b->h - b->base - 1;
    int below = ba > bb ? ba : bb;
    Box *r = box_new(a->w + b->w, above + below + 1, above);
    blit(r, a, 0, above - a->base);
    blit(r, b, a->w, above - b->base);
    box_free(a);
    box_free(b);
    return r;
}

/**
 * Name:        pad
 *
 * @brief       Add blank columns on the left and right of a box.
 *
 * Inputs:
 * @param[in]     b          box (consumed).
 * @param[in]     l          columns on the left.
 * @param[in]     r          columns on the right.
 *
 * Outputs:
 * @return       New box.
 */
static Box *pad(Box *b, int l, int r)
{
    Box *n = box_new(b->w + l + r, b->h, b->base);
    blit(n, b, l, 0);
    box_free(b);
    return n;
}

/**
 * Name:        vstack
 *
 * @brief       Stack up to three boxes vertically.
 *
 * Description: Used for fractions (numerator, bar, denominator) and limits (upper, operator,
 *              lower).  The baseline is the middle box's, so a fraction's bar sits on the line
 *              of the surrounding text.  All inputs are consumed.
 *
 * Inputs:
 * @param[in]     top        upper box (may be NULL).
 * @param[in]     mid        middle box.
 * @param[in]     bot        lower box (may be NULL).
 * @param[in]     align      0 to centre, -1 to left-align.
 *
 * Outputs:
 * @return       New box.
 */
static Box *vstack(Box *top, Box *mid, Box *bot, int align)
{
    int w = mid->w;
    if (top && top->w > w)
        w = top->w;
    if (bot && bot->w > w)
        w = bot->w;
    int th = top ? top->h : 0, bh = bot ? bot->h : 0;
    Box *r = box_new(w, th + mid->h + bh, th + mid->base);
#define XOFF(B) (align < 0 ? 0 : (w - (B)->w) / 2)
    if (top)
        blit(r, top, XOFF(top), 0);
    blit(r, mid, XOFF(mid), th);
    if (bot)
        blit(r, bot, XOFF(bot), th + mid->h);
#undef XOFF
    box_free(top);
    box_free(mid);
    box_free(bot);
    return r;
}

/**
 * Name:        sup_of
 *
 * @brief       Unicode superscript form of a character.
 *
 * Inputs:
 * @param[in]     c          code point.
 *
 * Outputs:
 * @return       Superscript code point, or 0 if none exists.
 */
static uint32_t sup_of(uint32_t c)
{
    static const char *from = "0123456789+=()niabcdefghjklmoprstuvwxyzABDEGHIJKLMNOPRTUVW";
    static const uint32_t to[] = {
        0x2070, 0xB9,   0xB2,   0xB3,   0x2074, 0x2075, 0x2076, 0x2077, 0x2078, 0x2079,
        0x207A, 0x207C, 0x207D, 0x207E, 0x207F, 0x2071, 0x1D43, 0x1D47, 0x1D9C, 0x1D48,
        0x1D49, 0x1DA0, 0x1D4D, 0x2B0,  0x2B2,  0x1D4F, 0x2E1,  0x1D50, 0x1D52, 0x1D56,
        0x2B3,  0x2E2,  0x1D57, 0x1D58, 0x1D5B, 0x2B7,  0x2E3,  0x2B8,  0x1DBB, 0x1D2C,
        0x1D2E, 0x1D30, 0x1D31, 0x1D33, 0x1D34, 0x1D35, 0x1D36, 0x1D37, 0x1D38, 0x1D39,
        0x1D3A, 0x1D3C, 0x1D3E, 0x1D3F, 0x1D40, 0x1D41, 0x2C7D, 0x1D42};
    if (c == 0x2212)
        return 0x207B;
    if (c == 0x2032 || c == '*' || c == 0x2217)
        return c == 0x2217 ? '*' : c;
    if (c < 128)
    {
        const char *p = strchr(from, (int)c);
        if (p && c)
            return to[p - from];
    }
    if (c == 0x3B8)
        return 0x1DBF; /* theta */
    return 0;
}

/**
 * Name:        sub_of
 *
 * @brief       Unicode subscript form of a character.
 *
 * Description: Unicode has subscripts for only a few letters (a e h i j k l m n o p r s t u v x
 *              and some Greek), which is why subscripts fall back to 2-D more often than
 *              superscripts.
 *
 * Inputs:
 * @param[in]     c          code point.
 *
 * Outputs:
 * @return       Subscript code point, or 0 if none exists.
 */
static uint32_t sub_of(uint32_t c)
{
    static const char *from = "0123456789+=()aehijklmnoprstuvx";
    static const uint32_t to[] = {0x2080, 0x2081, 0x2082, 0x2083, 0x2084, 0x2085, 0x2086, 0x2087,
                                  0x2088, 0x2089, 0x208A, 0x208C, 0x208D, 0x208E, 0x2090, 0x2091,
                                  0x2095, 0x1D62, 0x2C7C, 0x2096, 0x2097, 0x2098, 0x2099, 0x2092,
                                  0x209A, 0x1D63, 0x209B, 0x209C, 0x1D64, 0x1D65, 0x2093};
    if (c == 0x2212)
        return 0x208B;
    if (c < 128)
    {
        const char *p = strchr(from, (int)c);
        if (p && c)
            return to[p - from];
    }
    switch (c)
    {
    case 0x3B2:
        return 0x1D66;
    case 0x3B3:
        return 0x1D67;
    case 0x3C1:
        return 0x1D68;
    case 0x3C6:
        return 0x1D69;
    case 0x3C7:
        return 0x1D6A;
    }
    return 0;
}

/**
 * Name:        to_script
 *
 * @brief       Convert a one-row box entirely to super- or subscript characters.
 *
 * Inputs:
 * @param[in]     b          box to convert (not consumed).
 * @param[in]     sup        1 for superscript, 0 for subscript.
 *
 * Outputs:
 * @return       New box, or NULL if any character has no script form.
 */
static Box *to_script(const Box *b, int sup)
{
    if (b->h != 1)
        return NULL;
    Box *r = box_new(b->w, 1, 0);
    for (int i = 0; i < b->w; i++)
    {
        uint32_t c = b->cell[i].c;
        if (!c || c == ' ' || b->cell[i].comb)
        {
            box_free(r);
            return NULL;
        }
        uint32_t m = sup ? sup_of(c) : sub_of(c);
        if (!m)
        {
            box_free(r);
            return NULL;
        }
        r->cell[i].c = m;
    }
    return r;
}

/* ======================================================================== layout */

typedef struct
{
    int linear, script;
} Ctx;
static Box *layout(MNode *n, Ctx cx);

/**
 * Name:        is_atomic
 *
 * @brief       Whether a node reads unambiguously without parentheses in linear form.
 *
 * Description: Decides between "a/b" and "(a+b)/c" when flattening fractions.
 *
 * Inputs:
 * @param[in]     n          node.
 *
 * Outputs:
 * @return       1 if atomic, else 0.
 */
static int is_atomic(MNode *n)
{
    if (!n)
        return 1;
    switch (n->type)
    {
    case M_SYM:
    case M_TEXT:
    case M_DELIM:
    case M_SQRT:
        return 1;
    case M_SCRIPT:
        return is_atomic(n->a);
    case M_SEQ:
        if (n->nk == 1)
            return is_atomic(n->k[0]);
        if (n->nk == 0)
            return 1;
        for (int i = 0; i < n->nk; i++) /* a plain number/word run like 2x or ab is fine */
            if (n->k[i]->type != M_SYM || n->k[i]->cls != C_ORD)
                return 0;
        return 1;
    }
    return 0;
}

/**
 * Name:        paren_if
 *
 * @brief       Wrap a linear box in parentheses unless its node is atomic.
 *
 * Inputs:
 * @param[in]     b          box (consumed).
 * @param[in]     n          node it was made from.
 *
 * Outputs:
 * @return       New or same box.
 */
static Box *paren_if(Box *b, MNode *n)
{
    if (is_atomic(n))
        return b;
    return hcat(hcat(box_str("("), b), box_str(")"));
}

/**
 * Name:        kid_cls
 *
 * @brief       Spacing class of a node inside a sequence.
 *
 * Inputs:
 * @param[in]     n          node.
 *
 * Outputs:
 * @return       C_* class.
 */
static int kid_cls(MNode *n)
{
    switch (n->type)
    {
    case M_SYM:
        return n->cls;
    case M_TEXT:
        return n->cls;
    case M_SCRIPT:
        return kid_cls(n->a) == C_FUNC ? C_FUNC : C_ORD;
    case M_BIGOP:
        return n->cls == C_REL ? C_REL : C_ORD;
    case M_SEQ:
        return n->nk == 1 ? kid_cls(n->k[0]) : C_ORD;
    }
    return C_ORD;
}

/**
 * Name:        layout_seq
 *
 * @brief       Lay out a horizontal list with TeX-like spacing.
 *
 * Description: Binary operators get a space each side unless unary (at the start or after
 *              another operator, relation, opening bracket or comma); relations always get
 *              spaces; commas get one after; function names (sin, log) are separated from their
 *              argument.  Inside scripts spacing is suppressed, as TeX does.
 *
 * Inputs:
 * @param[in]     n          SEQ node.
 * @param[in]     cx         layout context (linear / script).
 *
 * Outputs:
 * @return       New box.
 */
static Box *layout_seq(MNode *n, Ctx cx)
{
    Box *acc = NULL;
    int prev = -1, prevbig = 0;
    for (int i = 0; i < n->nk; i++)
    {
        MNode *k = n->k[i];
        Box *b = layout(k, cx);
        if (!b)
            continue;
        int cl = kid_cls(k);
        if (!cx.script)
        {
            if (cl == C_BIN)
            {
                /*
                 * TeX rule: a binary operator with nothing sensible on its left
                 * ("-x", "a = -b", "(-1)") is unary and hugs its operand.
                 */
                int unary = prev == -1 || prev == C_BIN || prev == C_REL || prev == C_OPEN ||
                            prev == C_PUNCT || prevbig;
                if (unary)
                    cl = C_ORD;
                else
                    b = pad(b, 1, 1);
            }
            else if (cl == C_REL)
            {
                b = pad(b, 1, 1);
            }
            else if (cl == C_PUNCT && k->type == M_SYM && (k->text[0] == ',' || k->text[0] == ';'))
            {
                b = pad(b, 0, 1);
            }
            else if ((prev == C_FUNC || prevbig) && cl != C_OPEN && cl != C_PUNCT &&
                     k->type != M_DELIM)
            {
                b = pad(b, 1, 0);
            }
            else if (prevbig && k->type == M_DELIM)
            {
                b = pad(b, 1, 0);
            }
            if (cl == C_FUNC && prev != -1 && prev != C_OPEN && prev != C_BIN && prev != C_REL &&
                !prevbig)
                b = pad(b, 1, 0);
        }
        acc = hcat(acc, b);
        prev = cl;
        prevbig = (k->type == M_BIGOP && k->cls != C_REL);
    }
    return acc ? acc : box_new(0, 1, 0);
}

/**
 * Name:        attach
 *
 * @brief       Attach superscript and subscript boxes to a base.
 *
 * Description: Order of preference: Unicode script characters (x², xᵢ); then in linear mode
 *              ^(...) and _(...); then 2-D placement.  For a one-row base the script sits fully
 *              above/below; for a tall base (a fraction in brackets) it overlaps the top/bottom
 *              row to stay compact.  All boxes are consumed.
 *
 * Inputs:
 * @param[in]     B          base box.
 * @param[in]     S          superscript box or NULL.
 * @param[in]     T          subscript box or NULL.
 * @param[in]     linear     non-zero for one-line output.
 *
 * Outputs:
 * @return       New box.
 */
static Box *attach(Box *B, Box *S, Box *T, int linear)
{
    if (!S && !T)
        return B;
    if (B->h == 1)
    {
        Box *us = S ? to_script(S, 1) : NULL, *ut = T ? to_script(T, 0) : NULL;
        if ((!S || us) && (!T || ut))
        {
            box_free(S);
            box_free(T);
            return hcat(hcat(B, ut), us);
        }
        box_free(us);
        box_free(ut);
    }
    if (S && B->h > 1)
    { /* tall base: prefer a compact unicode exponent */
        Box *us = to_script(S, 1);
        if (us)
        {
            box_free(S);
            S = us;
        }
    }
    if (linear)
    {
        if (T)
        {
            int w = T->w;
            B = hcat(B, box_str("_"));
            B = w > 1 ? hcat(hcat(hcat(B, box_str("(")), T), box_str(")")) : hcat(B, T);
        }
        if (S)
        {
            int w = S->w;
            B = hcat(B, box_str("^"));
            B = w > 1 ? hcat(hcat(hcat(B, box_str("(")), S), box_str(")")) : hcat(B, S);
        }
        return B;
    }
    /*
     * 2-D placement.  Coordinates are relative to the base box's top row
     * (row 0); the superscript may start above it (negative rows), the
     * subscript below it.  Afterwards everything is shifted so the topmost
     * row becomes row 0 of the result and the baseline follows the base.
     */
    int sy = S ? (B->h == 1 ? -S->h : 1 - S->h) : 0;
    int ty = T ? (B->h == 1 ? B->h : B->h - 1) : 0;
    int miny = S && sy < 0 ? sy : 0;
    int maxy = B->h - 1;
    if (T && ty + T->h - 1 > maxy)
        maxy = ty + T->h - 1;
    int sw = S ? S->w : 0, tw = T ? T->w : 0;
    Box *r = box_new(B->w + (sw > tw ? sw : tw), maxy - miny + 1, B->base - miny);
    blit(r, B, 0, -miny);
    if (S)
        blit(r, S, B->w, sy - miny);
    if (T)
        blit(r, T, B->w, ty - miny);
    box_free(B);
    box_free(S);
    box_free(T);
    return r;
}

/**
 * Name:        delim_col
 *
 * @brief       Build a bracket of a given height.
 *
 * Description: Uses the Unicode bracket pieces: ⎛⎜⎝ for parentheses, ⎡⎢⎣ for square brackets,
 *              ⎧⎨⎩⎪ for braces, │ for bars, ╱╲ for angle brackets.
 *
 * Inputs:
 * @param[in]     d          delimiter glyph ("(", "[", "{", "|", "⟨" ...).
 * @param[in]     h          height in rows.
 * @param[in]     base       baseline row of the enclosed box.
 *
 * Outputs:
 * @return       New one-column box, or NULL for an empty delimiter.
 */
static Box *delim_col(const char *d, int h, int base)
{
    if (!d || !*d)
        return NULL;
    uint32_t c;
    utf8_decode(d, &c);
    if (h <= 1)
    {
        Box *b = box_str(d);
        b->base = 0;
        return b;
    }
    Box *b = box_new(1, h, base);
    for (int y = 0; y < h; y++)
    {
        uint32_t g = c;
        int top = (y == 0), bot = (y == h - 1), mid = (y == (h - 1) / 2);
        switch (c)
        {
        case '(':
            g = top ? 0x239B : bot ? 0x239D : 0x239C;
            break;
        case ')':
            g = top ? 0x239E : bot ? 0x23A0 : 0x239F;
            break;
        case '[':
            g = top ? 0x23A1 : bot ? 0x23A3 : 0x23A2;
            break;
        case ']':
            g = top ? 0x23A4 : bot ? 0x23A6 : 0x23A5;
            break;
        case 0x230A:
            g = bot ? 0x23A3 : 0x23A2;
            break; /* floor */
        case 0x230B:
            g = bot ? 0x23A6 : 0x23A5;
            break;
        case 0x2308:
            g = top ? 0x23A1 : 0x23A2;
            break; /* ceil */
        case 0x2309:
            g = top ? 0x23A4 : 0x23A5;
            break;
        case '{':
            g = top ? 0x23A7 : bot ? 0x23A9 : (mid && h > 2) ? 0x23A8 : 0x23AA;
            break;
        case '}':
            g = top ? 0x23AB : bot ? 0x23AD : (mid && h > 2) ? 0x23AC : 0x23AA;
            break;
        case '|':
        case 0x2223:
            g = 0x2502;
            break;
        case 0x2016:
            g = 0x2016;
            break;
        case 0x27E8:
            g = (y < h / 2) ? 0x2571 : 0x2572;
            break; /* ⟨ */
        case 0x27E9:
            g = (y < h / 2) ? 0x2572 : 0x2571;
            break; /* ⟩ */
        }
        b->cell[y].c = g;
    }
    return b;
}

/**
 * Name:        layout_matrix
 *
 * @brief       Lay out a matrix, cases block or aligned equations.
 *
 * Description: Column widths and per-row ascent/descent are computed first, then cells are
 *              placed: centred for matrices, left for cases, alternately right/left for align
 *              (so "lhs &= rhs" lines up on the =).  A blank row separates rows when any cell
 *              is taller than one line.
 *
 * Inputs:
 * @param[in]     m          MATRIX node.
 * @param[in]     cx         layout context.
 *
 * Outputs:
 * @return       New box with the baseline at mid-height.
 */
static Box *layout_matrix(MNode *m, Ctx cx)
{
    int R = m->rows, C = m->cols;
    Box **cb = xcalloc((size_t)(R * C), sizeof(Box *));
    for (int i = 0; i < R * C; i++)
        cb[i] = layout(m->k[i], cx);
    if (cx.linear)
    {
        Box *acc = NULL;
        for (int r = 0; r < R; r++)
        {
            if (r)
                acc = hcat(acc, box_str(m->mtype == MX_ALIGN ? "; " : "; "));
            for (int c = 0; c < C; c++)
            {
                if (c && m->mtype != MX_ALIGN)
                    acc = hcat(acc, box_str(", "));
                acc = hcat(acc, cb[r * C + c]);
            }
        }
        free(cb);
        return acc ? acc : box_new(0, 1, 0);
    }
    int *cw = xcalloc((size_t)C, sizeof(int)), *ra = xcalloc((size_t)R, sizeof(int)),
        *rb = xcalloc((size_t)R, sizeof(int));
    int tall = 0;
    for (int r = 0; r < R; r++)
        for (int c = 0; c < C; c++)
        {
            Box *b = cb[r * C + c];
            if (b->w > cw[c])
                cw[c] = b->w;
            if (b->base > ra[r])
                ra[r] = b->base;
            if (b->h - b->base - 1 > rb[r])
                rb[r] = b->h - b->base - 1;
            if (b->h > 1)
                tall = 1;
        }
    /*
     * Aligned equations sit flush (the "=" carries its own spaces); matrix
     * columns get two spaces; rows with tall cells get a blank row between.
     */
    int gap = m->mtype == MX_ALIGN ? 0 : 2, vsep = tall ? 1 : 0;
    int W = 0, H = 0;
    for (int c = 0; c < C; c++)
        W += cw[c] + (c ? gap : 0);
    for (int r = 0; r < R; r++)
        H += ra[r] + rb[r] + 1 + (r ? vsep : 0);
    Box *res = box_new(W, H, (H - 1) / 2);
    int y = 0;
    for (int r = 0; r < R; r++)
    {
        if (r)
            y += vsep;
        int x = 0;
        for (int c = 0; c < C; c++)
        {
            Box *b = cb[r * C + c];
            int bx;
            if (m->mtype == MX_ALIGN)
                bx = (c % 2 == 0) ? x + cw[c] - b->w : x;
            else if (m->mtype == MX_CASES)
                bx = x;
            else
                bx = x + (cw[c] - b->w) / 2;
            blit(res, b, bx, y + ra[r] - b->base);
            box_free(b);
            x += cw[c] + gap;
        }
        y += ra[r] + rb[r] + 1;
    }
    free(cb);
    free(cw);
    free(ra);
    free(rb);
    return res;
}

/**
 * Name:        layout
 *
 * @brief       Lay out any node.
 *
 * Description: The central dispatcher of the layout stage; see the file overview for the
 *              meaning of each node type.
 *
 * Inputs:
 * @param[in]     n          node (NULL gives an empty box).
 * @param[in]     cx         layout context.
 *
 * Outputs:
 * @return       New box.
 */
static Box *layout(MNode *n, Ctx cx)
{
    if (!n)
        return box_new(0, 1, 0);
    switch (n->type)
    {
    case M_SEQ:
        return layout_seq(n, cx);
    case M_SYM:
    {
        Box *b = box_str(n->text);
        if (n->comb && b->w)
            b->cell[b->w - 1].comb = n->comb;
        return b;
    }
    case M_TEXT:
        return box_str(n->text);
    case M_SPACE:
        return box_new(n->space, 1, 0);
    case M_FRAC:
    {
        Box *N = layout(n->a, cx), *D = layout(n->b, cx);
        if (cx.linear)
        {
            if (n->flag)
                return hcat(hcat(N, box_str(", ")), D);
            return hcat(hcat(paren_if(N, n->a), box_str("/")), paren_if(D, n->b));
        }
        if (n->flag)
        { /* binomial: no bar */
            Box *r = vstack(N, D, NULL, 0);
            r->base = (r->h - 1) / 2;
            return r;
        }
        int w = (N->w > D->w ? N->w : D->w) + 2;
        Box *bar = box_new(w, 1, 0);
        for (int i = 0; i < w; i++)
            bar->cell[i].c = 0x2500;
        return vstack(N, bar, D, 0);
    }
    case M_SQRT:
    {
        Box *B = layout(n->a, cx);
        Box *I = n->b ? layout(n->b, (Ctx){cx.linear, 1}) : NULL;
        Box *us = I ? to_script(I, 1) : NULL;
        if (cx.linear || (B->h == 1 && cx.script))
        {
            Box *r = us ? us : (I ? hcat(I, box_str("√")) : NULL);
            if (us)
            {
                box_free(I);
                r = hcat(r, box_str("√"));
            }
            if (!r)
                r = box_str("√");
            r = hcat(r, (B->w > 1 && !is_atomic(n->a)) ? hcat(hcat(box_str("("), B), box_str(")"))
                                                       : B);
            return r;
        }
        Box *r;
        if (B->h == 1)
        {
            r = box_new(B->w + 1, 2, 1);
            for (int i = 1; i <= B->w; i++)
                box_set(r, i, 0, '_');
            box_set(r, 0, 1, 0x221A);
            blit(r, B, 1, 1);
        }
        else
        {
            /*
             * Tall radical: a diagonal of ╱ climbs from a ╲╱ tick at the bottom
             * left up to the overbar, one column per row:
             *
             *        ___
             *       ╱ a
             *      ╱  ─
             *    ╲╱   b
             */
            int H = B->h + 1, L = H;
            r = box_new(L + B->w, H, B->base + 1);
            box_set(r, 0, H - 1, 0x2572);
            box_set(r, 1, H - 1, 0x2571);
            for (int row = H - 2; row >= 1; row--)
                box_set(r, (H - 1 - row) + 1, row, 0x2571);
            for (int i = L; i < L + B->w; i++)
                box_set(r, i, 0, '_');
            blit(r, B, L, 1);
        }
        box_free(B);
        if (I)
        {
            if (us && r->h == 2)
            {
                box_free(I);
                us->base = 0;
                Box *pre = box_new(us->w, 2, 1);
                blit(pre, us, 0, 1);
                box_free(us);
                r = hcat(pre, r);
            }
            else
            {
                box_free(us);
                Box *pre = box_new(I->w, r->h > I->h ? r->h : I->h + 1, 0);
                blit(pre, I, 0, 0);
                pre->base = r->base;
                box_free(I);
                r = hcat(pre, r);
            }
        }
        return r;
    }
    case M_SCRIPT:
    {
        Ctx sc = cx;
        sc.script = 1;
        Box *B = layout(n->a, cx);
        Box *S = n->b ? layout(n->b, sc) : NULL;
        Box *T = n->c ? layout(n->c, sc) : NULL;
        return attach(B, S, T, cx.linear);
    }
    case M_BIGOP:
    {
        Ctx sc = cx;
        sc.script = 1;
        Box *G = n->a ? layout(n->a, cx) : box_str(n->text);
        Box *S = n->b ? layout(n->b, sc) : NULL;
        Box *T = n->c ? layout(n->c, sc) : NULL;
        if (!S && !T)
            return G;
        if (cx.linear || cx.script)
            return attach(G, S, T, cx.linear);
        if (n->big == BIG_INT)
        {
            if (G->w == 1 && G->cell[0].c == 0x222B)
            {
                box_free(G);
                G = box_new(1, 3, 1);
                G->cell[0].c = 0x2320;
                G->cell[1].c = 0x23AE;
                G->cell[2].c = 0x2321;
            }
            return vstack(S, G, T, -1);
        }
        return vstack(S, G, T, 0);
    }
    case M_DELIM:
    {
        Box *B = layout(n->a, cx);
        if (cx.linear || B->h == 1)
        {
            Box *l = n->text && *n->text ? box_str(n->text) : NULL;
            Box *r = n->text2 && *n->text2 ? box_str(n->text2) : NULL;
            if (l)
                l->base = B->base;
            if (r)
                r->base = B->base;
            if (l && B->h > 1)
            {
                box_free(l);
                l = delim_col(n->text, B->h, B->base);
            }
            if (r && B->h > 1)
            {
                box_free(r);
                r = delim_col(n->text2, B->h, B->base);
            }
            return hcat(hcat(l, B), r);
        }
        Box *l = delim_col(n->text, B->h, B->base), *r = delim_col(n->text2, B->h, B->base);
        if (n->a && n->a->type == M_MATRIX)
        { /* breathing room inside matrix brackets */
            B = pad(B, 1, 1);
        }
        return hcat(hcat(l, B), r);
    }
    case M_ACCENT:
    {
        Box *B = layout(n->a, cx);
        if (n->acc == AC_COMB && B->w == 1 && B->h == 1 && !B->cell[0].comb)
        {
            B->cell[0].comb = n->comb;
            return B;
        }
        if (cx.linear || cx.script)
        {
            if (B->h == 1)
            {
                for (int i = 0; i < B->w; i++)
                    if (B->cell[i].c && !B->cell[i].comb)
                        B->cell[i].comb = n->comb;
                return B;
            }
        }
        int under = n->acc == AC_UNDER;
        Box *r = box_new(B->w, B->h + 1, B->base + (under ? 0 : 1));
        blit(r, B, 0, under ? 0 : 1);
        int row = under ? B->h : 0;
        for (int i = 0; i < B->w; i++)
        {
            uint32_t g = '_';
            if (under)
                g = 0x203E;
            else if (n->acc == AC_ARROW || n->comb == 0x20D7)
                g = (i == B->w - 1) ? 0x2192 : 0x2500;
            else if (n->acc == AC_HAT || n->comb == 0x302)
                g = (i == B->w / 2) ? '^' : 0;
            else if (n->acc == AC_TILDE || n->comb == 0x303)
                g = '~';
            else if (n->comb == 0x307)
                g = (i == B->w / 2) ? 0x2E33 : 0;
            if (g)
                box_set(r, i, row, g);
        }
        box_free(B);
        return r;
    }
    case M_MATRIX:
        return layout_matrix(n, cx);
    }
    return box_new(0, 1, 0);
}

/**
 * Name:        box_lines
 *
 * @brief       Convert a box into text lines.
 *
 * Description: Trailing blanks are trimmed and the common left margin removed, so callers can
 *              centre the result.
 *
 * Inputs:
 * @param[in]     b          box.
 * @param[in,out] out        receives one heap string per row.
 *
 * Outputs:
 *                out        (updated in place, see Inputs)
 * @return       Nothing.
 */
static void box_lines(Box *b, StrList *out)
{
    int lead = 1 << 30;
    StrList tmp = {0};
    for (int y = 0; y < b->h; y++)
    {
        Str s;
        str_init(&s);
        int lastnb = 0;
        for (int x = 0; x < b->w; x++)
        {
            MCell *c = at(b, x, y);
            if (c->c)
            {
                str_add_cp(&s, c->c);
                if (c->comb)
                    str_add_cp(&s, c->comb);
                lastnb = (int)s.len;
            }
            else
            {
                str_addc(&s, ' ');
            }
        }
        if (!s.s)
            str_add(&s, "");
        s.s[lastnb] = 0;
        int l = 0;
        while (s.s[l] == ' ')
            l++;
        if (s.s[l] && l < lead)
            lead = l;
        sl_push(&tmp, str_take(&s));
    }
    if (lead == 1 << 30)
        lead = 0;
    for (int i = 0; i < tmp.n; i++)
    {
        char *line = tmp.v[i];
        size_t len = strlen(line);
        sl_push(out, xstrdup(len >= (size_t)lead ? line + lead : ""));
    }
    sl_free(&tmp);
}

/**
 * Name:        math_render
 *
 * @brief       Render TeX as multi-line Unicode math.
 *
 * Inputs:
 * @param[in]     tex        TeX source.
 * @param[in,out] lines      receives the rendered rows.
 *
 * Outputs:
 *                lines      (updated in place, see Inputs)
 * @return       Number of rows added.
 */
int math_render(const char *tex, StrList *lines)
{
    MNode *n = math_parse(tex);
    Box *b = layout(n, (Ctx){0, 0});
    int before = lines->n;
    box_lines(b, lines);
    box_free(b);
    nfree(n);
    return lines->n - before;
}

/**
 * Name:        math_inline
 *
 * @brief       Render TeX on a single line.
 *
 * Inputs:
 * @param[in]     tex        TeX source.
 *
 * Outputs:
 * @return       New heap string.
 */
char *math_inline(const char *tex)
{
    MNode *n = math_parse(tex);
    Box *b = layout(n, (Ctx){1, 0});
    StrList l = {0};
    box_lines(b, &l);
    Str s;
    str_init(&s);
    for (int i = 0; i < l.n; i++)
    {
        if (i)
            str_addc(&s, ' ');
        str_add(&s, l.v[i]);
    }
    sl_free(&l);
    box_free(b);
    nfree(n);
    return str_take(&s);
}

/* ======================================================================== speech */

static void speak(MNode *n, Str *o);

/**
 * Name:        simple
 *
 * @brief       Whether a node is a single symbol (speech needs no "end of" pause).
 *
 * Inputs:
 * @param[in]     n          node.
 *
 * Outputs:
 * @return       1 if simple, else 0.
 */
static int simple(MNode *n)
{
    if (!n)
        return 1;
    if (n->type == M_SEQ)
        return n->nk <= 1 && (n->nk == 0 || simple(n->k[0]));
    return n->type == M_SYM || n->type == M_TEXT;
}

/**
 * Name:        say
 *
 * @brief       Append a word or phrase to speech output with a separating space.
 *
 * Inputs:
 * @param[in,out] o          output buffer.
 * @param[in]     w          words (NULL or empty is ignored).
 *
 * Outputs:
 *                o          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void say(Str *o, const char *w)
{
    if (!w || !*w)
        return;
    if (o->len && o->s[o->len - 1] != ' ')
        str_addc(o, ' ');
    str_add(o, w);
}

/**
 * Name:        text_eq
 *
 * @brief       Whether a node is exactly a given symbol or text.
 *
 * Inputs:
 * @param[in]     n          node (single-element sequences are looked through).
 * @param[in]     t          text to compare.
 *
 * Outputs:
 * @return       1 if equal, else 0.
 */
static int text_eq(MNode *n, const char *t)
{
    while (n && n->type == M_SEQ && n->nk == 1)
        n = n->k[0];
    return n && (n->type == M_SYM || n->type == M_TEXT) && n->text && !strcmp(n->text, t);
}

/**
 * Name:        speak
 *
 * @brief       Append the spoken form of a node.
 *
 * Description: Special cases make speech natural: ^2 "squared", ^3 "cubed", ^T "transpose",
 *              ^{-1} "inverse", |x| "the absolute value of x", `\sqrt[3]` "the cube root of",
 *              limits "from a to b", cases "x if condition".
 *
 * Inputs:
 * @param[in]     n          node.
 * @param[in,out] o          output buffer.
 *
 * Outputs:
 *                o          (updated in place, see Inputs)
 * @return       Nothing.
 */
static void speak(MNode *n, Str *o)
{
    if (!n)
        return;
    switch (n->type)
    {
    case M_SEQ:
        for (int i = 0; i < n->nk; i++)
            speak(n->k[i], o);
        break;
    case M_SYM:
        if (n->speak)
        {
            if (!strcmp(n->speak, ",") || !strcmp(n->speak, ";"))
                str_add(o, n->speak);
            else
                say(o, n->speak);
        }
        else
            say(o, n->text);
        if (n->comb == 0x338)
            say(o, "negated");
        break;
    case M_TEXT:
        say(o, n->speak ? n->speak : n->text2 ? n->text2 : n->text);
        break;
    case M_SPACE:
        break;
    case M_FRAC:
        if (n->flag)
        {
            speak(n->a, o);
            say(o, "choose");
            speak(n->b, o);
            break;
        }
        if (simple(n->a) && simple(n->b))
        {
            speak(n->a, o);
            say(o, "over");
            speak(n->b, o);
        }
        else
        {
            say(o, "the fraction");
            speak(n->a, o);
            str_add(o, ",");
            say(o, "over");
            speak(n->b, o);
            str_add(o, ",");
        }
        break;
    case M_SQRT:
        if (!n->b)
            say(o, "the square root of");
        else if (text_eq(n->b, "3"))
            say(o, "the cube root of");
        else
        {
            say(o, "the");
            speak(n->b, o);
            say(o, "th root of");
        }
        speak(n->a, o);
        if (!simple(n->a))
            str_add(o, ",");
        break;
    case M_SCRIPT:
        if (n->a && n->a->type == M_DELIM && n->b)
        {
            say(o, "the quantity");
            speak(n->a, o);
            str_add(o, ",");
        }
        else
            speak(n->a, o);
        if (n->c)
        {
            say(o, "sub");
            speak(n->c, o);
            if (!simple(n->c))
                str_add(o, ",");
        }
        if (n->b)
        {
            if (text_eq(n->b, "2"))
                say(o, "squared");
            else if (text_eq(n->b, "3"))
                say(o, "cubed");
            else if (text_eq(n->b, "T"))
                say(o, "transpose");
            else if (text_eq(n->b, "′"))
                say(o, "prime");
            else if (n->b->type == M_SEQ && n->b->nk == 2 && text_eq(n->b->k[0], "−") &&
                     text_eq(n->b->k[1], "1"))
                say(o, "inverse");
            else
            {
                say(o, "to the power");
                speak(n->b, o);
                if (!simple(n->b))
                    str_add(o, ",");
            }
        }
        break;
    case M_BIGOP:
        if (n->a)
        { /* overset / underset */
            speak(n->a, o);
            if (n->b)
            {
                say(o, "with");
                speak(n->b, o);
                say(o, "above");
            }
            if (n->c)
            {
                say(o, "with");
                speak(n->c, o);
                say(o, "below");
            }
            break;
        }
        say(o, n->speak);
        if (n->big == BIG_LIM)
        {
            if (n->c)
            {
                say(o, "as");
                speak(n->c, o);
            }
            if (!strcmp(n->text, "lim") || !strncmp(n->text, "lim ", 4) || n->c)
                say(o, "of");
        }
        else
        {
            if (n->c && n->b)
            {
                say(o, "from");
                speak(n->c, o);
                say(o, "to");
                speak(n->b, o);
            }
            else if (n->c)
            {
                say(o, "over");
                speak(n->c, o);
            }
            say(o, "of");
        }
        break;
    case M_DELIM:
        if (n->text && !strcmp(n->text, "|") && n->text2 && !strcmp(n->text2, "|") &&
            !(n->a && n->a->type == M_MATRIX))
        {
            say(o, "the absolute value of");
            speak(n->a, o);
            str_add(o, ",");
        }
        else if (n->text && !strcmp(n->text, "‖"))
        {
            say(o, "the norm of");
            speak(n->a, o);
            str_add(o, ",");
        }
        else if (n->text && !strcmp(n->text, "{") && n->a && n->a->type == M_MATRIX &&
                 n->a->mtype == MX_CASES)
        {
            speak(n->a, o);
        }
        else
        {
            speak(n->a, o);
        }
        break;
    case M_ACCENT:
        speak(n->a, o);
        say(o, n->speak);
        break;
    case M_MATRIX:
        if (n->mtype == MX_PLAIN)
            say(o, "the matrix with rows");
        for (int r = 0; r < n->rows; r++)
        {
            for (int c = 0; c < n->cols; c++)
            {
                MNode *cell = n->k[r * n->cols + c];
                if (n->mtype == MX_CASES && c == 1)
                {
                    MNode *f = cell;
                    while (f && f->type == M_SEQ && f->nk)
                        f = f->k[0];
                    int has_word = f && f->type == M_TEXT &&
                                   (strstr(f->text, "if") || strstr(f->text, "otherwise") ||
                                    strstr(f->text, "when"));
                    if (!has_word)
                        say(o, "if");
                }
                speak(cell, o);
                if (n->mtype == MX_PLAIN && c < n->cols - 1)
                    str_add(o, ",");
            }
            str_add(o, r < n->rows - 1 ? ";" : ".");
        }
        break;
    }
}

/**
 * Name:        math_speak
 *
 * @brief       Spoken form of a TeX formula.
 *
 * Description: After walking the tree, stray spaces before punctuation and doubled commas are
 *              tidied.
 *
 * Inputs:
 * @param[in]     tex        TeX source.
 *
 * Outputs:
 * @return       New heap string.
 */
char *math_speak(const char *tex)
{
    MNode *n = math_parse(tex);
    Str o;
    str_init(&o);
    speak(n, &o);
    nfree(n);
    char *s = str_take(&o);
    /* tidy: "x ," -> "x," and double spaces */
    char *w = s;
    for (char *r = s; *r; r++)
    {
        if (*r == ' ' && (r[1] == ',' || r[1] == ';' || r[1] == '.' || r[1] == ' '))
            continue;
        if (*r == ',' && (r[1] == ',' || r[1] == ';' || r[1] == '.' || r[1] == 0))
            continue;
        if (*r == ',' && w > s && (w[-1] == ',' || w[-1] == ';'))
            continue;
        *w++ = *r;
    }
    *w = 0;
    while (w > s && (w[-1] == ' ' || w[-1] == ','))
        *--w = 0;
    return s;
}

/* ======================================================================== text helpers */

/**
 * Name:        map_math_in_text
 *
 * @brief       Replace every $...$ and $$...$$ in text with fn(tex).
 *
 * Description: \$ is an escaped dollar sign.  An unmatched $ is left as is.
 *
 * Inputs:
 * @param[in]     s          text.
 * @param[in]     fn         converter applied to each formula's TeX.
 *
 * Outputs:
 * @return       New heap string.
 */
static char *map_math_in_text(const char *s, char *(*fn)(const char *))
{
    Str o;
    str_init(&o);
    while (*s)
    {
        if (s[0] == '\\' && s[1] == '$')
        {
            str_addc(&o, '$');
            s += 2;
            continue;
        }
        if (*s == '$')
        {
            int dbl = s[1] == '$';
            const char *st = s + (dbl ? 2 : 1);
            const char *e = st;
            while (*e && !(e[0] == '$' && (!dbl || e[1] == '$')))
            {
                if (e[0] == '\\' && e[1])
                    e++;
                e++;
            }
            if (*e)
            {
                char *tex = xstrndup(st, (size_t)(e - st));
                char *r = fn(tex);
                str_add(&o, r);
                free(r);
                free(tex);
                s = e + (dbl ? 2 : 1);
                continue;
            }
        }
        str_addc(&o, *s++);
    }
    return str_take(&o);
}

/**
 * Name:        math_inline_text
 *
 * @brief       Text with all math converted to its one-line rendering.
 *
 * Inputs:
 * @param[in]     s          text.
 *
 * Outputs:
 * @return       New heap string.
 */
char *math_inline_text(const char *s)
{
    return map_math_in_text(s, math_inline);
}

/**
 * Name:        math_speak_text
 *
 * @brief       Text with all math converted to words.
 *
 * Inputs:
 * @param[in]     s          text.
 *
 * Outputs:
 * @return       New heap string.
 */
char *math_speak_text(const char *s)
{
    return map_math_in_text(s, math_speak);
}
