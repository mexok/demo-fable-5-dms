/*
 * Workflow DSL parser — a small Lua-like domain language.
 *
 *   -- comments start with two dashes
 *   workflow "Invoice Approval"        -- optional header
 *
 *   class "Invoice"                    -- optional: bind to a document class
 *
 *   autostart "upload"                 -- optional auto-start triggers
 *   autostart "attribute" {
 *     attribute = "status"
 *     equals    = "approved"
 *   }
 *
 *   step "Review" {
 *     group       = "accounting"       -- user group that must complete it
 *     description = "Check the numbers"
 *   }
 *
 *   step "Attach delivery note" {
 *     group = "accounting"
 *     link  = "required"               -- completing requires linking a document
 *   }
 *
 *   parallel {                         -- BPM parallel gateway: these steps can
 *     step "Legal check"   { group = "legal" }     -- be completed in any order
 *     step "Finance check" { group = "finance" }
 *   }
 *
 *   step "Approve" {
 *     group = "management"
 *     back  = "Review"                 -- the completer may instead send the
 *   }                                  -- workflow back to step "Review"
 *
 * Steps must be completed in the order they are declared; steps inside a
 * parallel block share one position and can be completed in any order.
 */
#include "dms.h"
#include <stdio.h>
#include <string.h>
#include <ctype.h>

typedef struct {
    const char *s;
    size_t pos;
    int line;
    char err[256];
} lex;

typedef enum { T_EOF, T_IDENT, T_STRING, T_LBRACE, T_RBRACE, T_EQ, T_ERR } toktype;

typedef struct {
    toktype type;
    char text[256];
} token;

static void skip_ws_comments(lex *l)
{
    for (;;) {
        while (l->s[l->pos] == ' ' || l->s[l->pos] == '\t' ||
               l->s[l->pos] == '\r' || l->s[l->pos] == '\n') {
            if (l->s[l->pos] == '\n') l->line++;
            l->pos++;
        }
        if (l->s[l->pos] == '-' && l->s[l->pos + 1] == '-') {
            while (l->s[l->pos] && l->s[l->pos] != '\n') l->pos++;
            continue;
        }
        break;
    }
}

static token next_tok(lex *l)
{
    token t = { T_EOF, "" };
    skip_ws_comments(l);
    char c = l->s[l->pos];
    if (!c) return t;
    if (c == '{') { l->pos++; t.type = T_LBRACE; return t; }
    if (c == '}') { l->pos++; t.type = T_RBRACE; return t; }
    if (c == '=') { l->pos++; t.type = T_EQ; return t; }
    if (c == '"') {
        l->pos++;
        size_t o = 0;
        while (l->s[l->pos] && l->s[l->pos] != '"') {
            char ch = l->s[l->pos];
            if (ch == '\\' && l->s[l->pos + 1]) { l->pos++; ch = l->s[l->pos]; }
            if (ch == '\n') l->line++;
            if (o < sizeof t.text - 1) t.text[o++] = ch;
            l->pos++;
        }
        if (!l->s[l->pos]) {
            snprintf(l->err, sizeof l->err, "line %d: unterminated string", l->line);
            t.type = T_ERR;
            return t;
        }
        l->pos++;
        t.text[o] = 0;
        t.type = T_STRING;
        return t;
    }
    if (isalpha((unsigned char)c) || c == '_') {
        size_t o = 0;
        while (isalnum((unsigned char)l->s[l->pos]) || l->s[l->pos] == '_') {
            if (o < sizeof t.text - 1) t.text[o++] = l->s[l->pos];
            l->pos++;
        }
        t.text[o] = 0;
        t.type = T_IDENT;
        return t;
    }
    snprintf(l->err, sizeof l->err, "line %d: unexpected character '%c'", l->line, c);
    t.type = T_ERR;
    return t;
}

/* parse an optional { key = "value" ... } block.
 * Returns number of props (>=0), or -1 on error. The opening brace token
 * must already be consumed by the caller. */
typedef struct { char key[256]; char val[256]; } wf_prop;

static int parse_props(lex *l, const char *ctx, wf_prop *props, int max,
                       char *err, size_t errsz)
{
    int n = 0;
    for (;;) {
        token t = next_tok(l);
        if (t.type == T_RBRACE) return n;
        if (t.type != T_IDENT) {
            snprintf(err, errsz, "line %d: expected property name or '}' in %s", l->line, ctx);
            return -1;
        }
        if (n >= max) {
            snprintf(err, errsz, "line %d: too many properties in %s", l->line, ctx);
            return -1;
        }
        snprintf(props[n].key, sizeof props[n].key, "%s", t.text);
        t = next_tok(l);
        if (t.type != T_EQ) {
            snprintf(err, errsz, "line %d: expected '=' after '%s'", l->line, props[n].key);
            return -1;
        }
        t = next_tok(l);
        if (t.type != T_STRING) {
            snprintf(err, errsz, "line %d: expected string value for '%s'", l->line, props[n].key);
            return -1;
        }
        snprintf(props[n].val, sizeof props[n].val, "%s", t.text);
        n++;
    }
}

/* parse one `step "Name" { ... }`; the 'step' keyword is already consumed */
static int parse_step(lex *l, wf_def *def, int stage, char *err, size_t errsz)
{
    if (def->nsteps >= WF_MAX_STEPS) {
        snprintf(err, errsz, "too many steps (max %d)", WF_MAX_STEPS);
        return -1;
    }
    token t = next_tok(l);
    if (t.type != T_STRING || !t.text[0]) {
        snprintf(err, errsz, "line %d: expected step name string after 'step'", l->line);
        return -1;
    }
    wf_step *st = &def->steps[def->nsteps];
    memset(st, 0, sizeof *st);
    snprintf(st->name, sizeof st->name, "%s", t.text);
    st->stage = stage;

    t = next_tok(l);
    if (t.type != T_LBRACE) {
        snprintf(err, errsz, "line %d: expected '{' after step name", l->line);
        return -1;
    }
    char ctx[160];
    snprintf(ctx, sizeof ctx, "step \"%s\"", st->name);
    wf_prop props[8];
    int np = parse_props(l, ctx, props, 8, err, errsz);
    if (np < 0) return -1;
    for (int i = 0; i < np; i++) {
        if (!strcmp(props[i].key, "group"))
            snprintf(st->group, sizeof st->group, "%s", props[i].val);
        else if (!strcmp(props[i].key, "description"))
            snprintf(st->desc, sizeof st->desc, "%s", props[i].val);
        else if (!strcmp(props[i].key, "back"))
            snprintf(st->back, sizeof st->back, "%s", props[i].val);
        else if (!strcmp(props[i].key, "link")) {
            if (strcmp(props[i].val, "required")) {
                snprintf(err, errsz,
                         "step \"%s\": property 'link' only accepts \"required\"", st->name);
                return -1;
            }
            st->requires_link = 1;
        } else {
            snprintf(err, errsz,
                     "line %d: unknown property '%s' (expected 'group', 'description', 'link' or 'back')",
                     l->line, props[i].key);
            return -1;
        }
    }
    if (!st->group[0]) {
        snprintf(err, errsz, "step \"%s\": missing required property 'group'", st->name);
        return -1;
    }
    def->nsteps++;
    return 0;
}

int wf_parse(const char *script, wf_def *def, char *err, size_t errsz)
{
    lex l = { script ? script : "", 0, 1, "" };
    memset(def, 0, sizeof *def);
    int stage = 0;
    token t = next_tok(&l);

    while (t.type != T_EOF) {
        if (t.type == T_ERR) { snprintf(err, errsz, "%s", l.err); return -1; }
        if (t.type != T_IDENT) {
            snprintf(err, errsz, "line %d: expected 'workflow', 'class', 'autostart' or 'step'", l.line);
            return -1;
        }

        if (!strcmp(t.text, "workflow")) {
            t = next_tok(&l);
            if (t.type != T_STRING) {
                snprintf(err, errsz, "line %d: expected workflow name string after 'workflow'", l.line);
                return -1;
            }
            snprintf(def->title, sizeof def->title, "%s", t.text);
            t = next_tok(&l);
            continue;
        }

        if (!strcmp(t.text, "class")) {
            t = next_tok(&l);
            if (t.type != T_STRING || !t.text[0]) {
                snprintf(err, errsz, "line %d: expected class name string after 'class'", l.line);
                return -1;
            }
            if (def->class_name[0]) {
                snprintf(err, errsz, "line %d: 'class' may only be declared once", l.line);
                return -1;
            }
            snprintf(def->class_name, sizeof def->class_name, "%s", t.text);
            t = next_tok(&l);
            continue;
        }

        if (!strcmp(t.text, "autostart")) {
            t = next_tok(&l);
            if (t.type != T_STRING) {
                snprintf(err, errsz, "line %d: expected \"upload\" or \"attribute\" after 'autostart'", l.line);
                return -1;
            }
            if (!strcmp(t.text, "upload")) {
                def->on_upload = 1;
                t = next_tok(&l);
                if (t.type == T_LBRACE) { /* tolerate empty block */
                    wf_prop props[4];
                    if (parse_props(&l, "autostart \"upload\"", props, 4, err, errsz) < 0)
                        return -1;
                    t = next_tok(&l);
                }
                continue;
            }
            if (!strcmp(t.text, "attribute")) {
                t = next_tok(&l);
                if (t.type != T_LBRACE) {
                    snprintf(err, errsz, "line %d: expected '{' after autostart \"attribute\"", l.line);
                    return -1;
                }
                if (def->nconds >= WF_MAX_CONDS) {
                    snprintf(err, errsz, "too many autostart conditions (max %d)", WF_MAX_CONDS);
                    return -1;
                }
                wf_cond *c = &def->conds[def->nconds];
                wf_prop props[8];
                int np = parse_props(&l, "autostart \"attribute\"", props, 8, err, errsz);
                if (np < 0) return -1;
                for (int i = 0; i < np; i++) {
                    if (!strcmp(props[i].key, "attribute"))
                        snprintf(c->attr, sizeof c->attr, "%s", props[i].val);
                    else if (!strcmp(props[i].key, "equals") || !strcmp(props[i].key, "value"))
                        snprintf(c->value, sizeof c->value, "%s", props[i].val);
                    else {
                        snprintf(err, errsz,
                                 "autostart \"attribute\": unknown property '%s' (expected 'attribute' and 'equals')",
                                 props[i].key);
                        return -1;
                    }
                }
                if (!c->attr[0]) {
                    snprintf(err, errsz, "autostart \"attribute\": missing required property 'attribute'");
                    return -1;
                }
                def->nconds++;
                t = next_tok(&l);
                continue;
            }
            snprintf(err, errsz, "line %d: unknown autostart trigger \"%s\" (expected \"upload\" or \"attribute\")",
                     l.line, t.text);
            return -1;
        }

        if (!strcmp(t.text, "step")) {
            if (parse_step(&l, def, stage++, err, errsz) < 0) return -1;
            t = next_tok(&l);
            continue;
        }

        if (!strcmp(t.text, "parallel")) {
            t = next_tok(&l);
            if (t.type == T_STRING) t = next_tok(&l); /* optional block title */
            if (t.type != T_LBRACE) {
                snprintf(err, errsz, "line %d: expected '{' after 'parallel'", l.line);
                return -1;
            }
            int n_in_block = 0;
            for (;;) {
                t = next_tok(&l);
                if (t.type == T_RBRACE) break;
                if (t.type != T_IDENT || strcmp(t.text, "step")) {
                    snprintf(err, errsz,
                             "line %d: only 'step' declarations are allowed inside 'parallel'", l.line);
                    return -1;
                }
                if (parse_step(&l, def, stage, err, errsz) < 0) return -1;
                n_in_block++;
            }
            if (!n_in_block) {
                snprintf(err, errsz, "line %d: 'parallel' block declares no steps", l.line);
                return -1;
            }
            stage++;
            t = next_tok(&l);
            continue;
        }

        snprintf(err, errsz, "line %d: unexpected '%s' (expected 'workflow', 'class', 'autostart', 'step' or 'parallel')",
                 l.line, t.text);
        return -1;
    }
    if (def->nsteps == 0) {
        snprintf(err, errsz, "workflow script defines no steps");
        return -1;
    }
    /* validate back-references: the target must be an earlier step */
    for (int i = 0; i < def->nsteps; i++) {
        if (!def->steps[i].back[0]) continue;
        int found = 0;
        for (int j = 0; j < i && !found; j++)
            if (!strcmp(def->steps[j].name, def->steps[i].back) &&
                def->steps[j].stage < def->steps[i].stage)
                found = 1;
        if (!found) {
            snprintf(err, errsz,
                     "step \"%s\": back target \"%s\" must name an earlier step",
                     def->steps[i].name, def->steps[i].back);
            return -1;
        }
    }
    return 0;
}

/* ---------------- downloadable DSL documentation ---------------- */

const char WF_DSL_DOC[] =
"# DMS Workflow DSL\n"
"\n"
"Workflows are standalone entities written in a small Lua-like domain\n"
"language. A workflow is a sequence of **steps**; each step must be completed\n"
"in order by a member of a certain **user group** (administrators may always\n"
"complete steps). Instances of a workflow are started on a document — either\n"
"manually by a user with access to the document, or automatically via\n"
"`autostart` triggers.\n"
"\n"
"Comments start with two dashes: `-- like this`.\n"
"\n"
"## Full example\n"
"\n"
"```lua\n"
"workflow \"Invoice Approval\"          -- optional display title\n"
"\n"
"-- Bind the workflow to a document class (optional).\n"
"-- It then applies to documents of that class and all its subclasses.\n"
"-- Without a class binding the workflow can be started on any document.\n"
"class \"Invoice\"\n"
"\n"
"-- Automatically start an instance when a document of the class is\n"
"-- created or a new file version is uploaded:\n"
"autostart \"upload\"\n"
"\n"
"-- Automatically start an instance when a document attribute has a\n"
"-- certain value (checked on document creation and on attribute change).\n"
"-- Several autostart blocks are OR-ed.\n"
"autostart \"attribute\" {\n"
"  attribute = \"Status\"\n"
"  equals    = \"approved\"\n"
"}\n"
"\n"
"step \"Review\" {\n"
"  group       = \"accounting\"        -- required: group that must complete it\n"
"  description = \"Check the numbers\" -- optional\n"
"}\n"
"\n"
"step \"Attach delivery note\" {\n"
"  group = \"accounting\"\n"
"  link  = \"required\"                -- completing this step requires linking\n"
"                                     -- another document (e.g. an additional\n"
"                                     -- uploaded file) to this document\n"
"}\n"
"\n"
"-- BPM parallel gateway: steps inside a parallel block share one position\n"
"-- in the sequence and can be completed in any order (by their groups).\n"
"-- The workflow only moves on when all of them are done.\n"
"parallel {\n"
"  step \"Legal check\"   { group = \"legal\" }\n"
"  step \"Finance check\" { group = \"finance\" }\n"
"}\n"
"\n"
"step \"Approve\" {\n"
"  group = \"management\"\n"
"  back  = \"Review\"                   -- BPM loop-back: instead of completing,\n"
"                                     -- the assignee may send the workflow\n"
"                                     -- back to the earlier step \"Review\"\n"
"}\n"
"```\n"
"\n"
"## Statements\n"
"\n"
"| Statement | Meaning |\n"
"|---|---|\n"
"| `workflow \"Title\"` | Optional display title. |\n"
"| `class \"Name\"` | Optional, at most once. Restricts the workflow to documents of this class (subclasses included). |\n"
"| `autostart \"upload\"` | Start automatically when a document is created or a new version is uploaded. Skipped while an instance of this workflow is still active on the document. |\n"
"| `autostart \"attribute\" { attribute = \"A\" equals = \"V\" }` | Start automatically when attribute `A` has value `V` (checked on creation and on every attribute change). Runs at most once per document. |\n"
"| `step \"Name\" { ... }` | Declare a step. Steps are completed strictly in declaration order. |\n"
"| `parallel { step ... step ... }` | Declare parallel steps (BPM parallel gateway). They occupy one position in the sequence and may be completed in any order; the workflow continues when all are done. |\n"
"\n"
"## Step properties\n"
"\n"
"| Property | Meaning |\n"
"|---|---|\n"
"| `group = \"g\"` | **Required.** Only members of group `g` (or administrators) may complete the step. |\n"
"| `description = \"...\"` | Optional free-text description. |\n"
"| `link = \"required\"` | The step can only be completed together with a link to another document — use this when the workflow needs action on different files, e.g. uploading an additional document and linking it. |\n"
"| `back = \"Step\"` | BPM loop-back: instead of completing the step, the assignee may send the workflow back to the named earlier step. That step and everything after it become pending again. |\n"
"\n"
"## Instance lifecycle\n"
"\n"
"Running workflow instances can be **cancelled**, **restarted** (all steps\n"
"become pending again) and **deleted** on the document page (or via\n"
"`POST /api/instances/:id/cancel`, `POST /api/instances/:id/restart`,\n"
"`DELETE /api/instances/:id`).\n"
"\n"
"Scripts are validated when the workflow is saved; syntax errors are reported\n"
"with line numbers.\n";
