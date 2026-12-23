/* t2inputscript.c: see t2inputscript.h. */
#include "t2inputscript.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int frame, last;    /* inclusive */
    unsigned short button;
    int axis;           /* 0 = button, 1 = stick X, 2 = stick Y */
    int value;
    int pad;            /* controller, 0..3 */
} Press;

static Press *sScript;
static int sCount, sCap;
static unsigned sPads = 1;     /* bit per connected controller */

static int parse_item(const char *item) {
    static const struct { const char *name; unsigned short bit; } buttons[] = {
        { "A", 0x8000 },  { "B", 0x4000 },  { "Z", 0x2000 },  { "START", 0x1000 }, { "DU", 0x0800 },
        { "DD", 0x0400 }, { "DL", 0x0200 }, { "DR", 0x0100 }, { "L", 0x0020 },     { "R", 0x0010 },
        { "CU", 0x0008 }, { "CD", 0x0004 }, { "CL", 0x0002 }, { "CR", 0x0001 } };
    const char *at, *eq;
    char *end;
    Press p;
    size_t i;
    memset(&p, 0, sizeof p);
    if (item[0] >= '1' && item[0] <= '4' && item[1] == ':') {
        p.pad = item[0] - '1';
        item += 2;
    }
    at = strchr(item, '@');
    eq = strchr(item, '=');
    if (at == NULL)
        return -1;
    p.frame = (int) strtol(at + 1, &end, 10);
    if (end == at + 1)
        return -1;
    p.last = p.frame + T2_INPUT_HOLD - 1;
    if (strncmp(end, "..", 2) == 0) {
        const char *last = end + 2;
        p.last = (int) strtol(last, &end, 10);
        if (end == last || p.last < p.frame)
            return -1;
    }
    if (*end != 0)
        return -1;
    if (eq != NULL && eq < at) {
        p.axis = strncmp(item, "SX=", 3) == 0 ? 1 : strncmp(item, "SY=", 3) == 0 ? 2 : 0;
        p.value = (int) strtol(eq + 1, &end, 10);
        if (p.axis == 0 || end == eq + 1 || end != at || p.value < -128 || p.value > 127)
            return -1;
    } else {
        for (i = 0; i < sizeof buttons / sizeof buttons[0]; i++)
            if (strlen(buttons[i].name) == (size_t) (at - item) && strncmp(item, buttons[i].name, at - item) == 0)
                p.button = buttons[i].bit;
        if (p.button == 0)
            return -1;
    }
    if (sCount == sCap) {
        Press *n = (Press *) realloc(sScript, (sCap ? sCap * 2 : 32) * sizeof *n);
        if (n == NULL)
            return -1;
        sScript = n;
        sCap = sCap ? sCap * 2 : 32;
    }
    sScript[sCount++] = p;
    sPads |= 1u << p.pad;
    return 0;
}

static int parse_items(char *text) {
    static const char sep[] = ", \t\r\n";
    while (*(text += strspn(text, sep)) != 0) {
        size_t n = strcspn(text, sep);
        int more = text[n] != 0;
        text[n] = 0;
        if (parse_item(text) != 0) {
            fprintf(stderr, "input script: bad entry '%s'\n", text);
            return -1;
        }
        text += n + more;
    }
    return 0;
}

int T2Input_Parse(const char *spec) {
    char line[512];
    int rc = 0;
    if (spec[0] == '@') {
        FILE *f = fopen(spec + 1, "r");
        if (f == NULL) {
            fprintf(stderr, "input script: cannot open %s\n", spec + 1);
            return -1;
        }
        while (rc == 0 && fgets(line, sizeof line, f) != NULL) {
            line[strcspn(line, "#")] = 0;
            rc = parse_items(line);
        }
        fclose(f);
    } else {
        char *copy = (char *) malloc(strlen(spec) + 1);
        if (copy == NULL)
            return -1;
        rc = parse_items(strcpy(copy, spec));
        free(copy);
    }
    return rc;
}

unsigned T2Input_Pads(void) { return sPads; }

unsigned short T2Input_Buttons(int pad, int frame) {
    unsigned short b = 0;
    int i;
    for (i = 0; i < sCount; i++)
        if (sScript[i].pad == pad && sScript[i].axis == 0 && frame >= sScript[i].frame && frame <= sScript[i].last)
            b |= sScript[i].button;
    return b;
}

int T2Input_Stick(int pad, int frame, signed char *x, signed char *y) {
    int i, any = 0;
    for (i = 0; i < sCount; i++)
        if (sScript[i].pad == pad && sScript[i].axis != 0 && frame >= sScript[i].frame && frame <= sScript[i].last) {
            *(sScript[i].axis == 1 ? x : y) = (signed char) sScript[i].value;
            any = 1;
        }
    return any;
}
