/* rt_ai.c — std.ai: structured tool-calling and self-healing helpers. */
#include "lyn_runtime.h"

LynJson *lyn_ai_tool(LynStr *name, LynStr *desc, LynJson *params) {
    LynJson *fn = lyn_json_obj();
    LynStr *k_name = lyn_str_new("name");
    LynStr *k_desc = lyn_str_new("description");
    LynStr *k_params = lyn_str_new("parameters");
    lyn_json_set_str(fn, k_name, name);
    lyn_json_set_str(fn, k_desc, desc);
    if (params) {
        lyn_json_set_json(fn, k_params, params);
    } else {
        LynJson *empty = lyn_json_obj();
        lyn_json_set_json(fn, k_params, empty);
        lyn_release_(empty);
    }

    LynJson *out = lyn_json_obj();
    LynStr *k_type = lyn_str_new("type");
    LynStr *v_fn = lyn_str_new("function");
    LynStr *k_fn = lyn_str_new("function");
    lyn_json_set_str(out, k_type, v_fn);
    lyn_json_set_json(out, k_fn, fn);

    lyn_release_(k_name);
    lyn_release_(k_desc);
    lyn_release_(k_params);
    lyn_release_(k_type);
    lyn_release_(v_fn);
    lyn_release_(k_fn);
    lyn_release_(fn);
    return out;
}

LynJson *lyn_ai_call(LynStr *name, LynJson *args) {
    LynJson *out = lyn_json_obj();
    LynStr *k1 = lyn_str_new("tool");
    LynStr *k2 = lyn_str_new("arguments");
    lyn_json_set_str(out, k1, name);
    if (args) {
        lyn_json_set_json(out, k2, args);
    } else {
        LynJson *empty = lyn_json_obj();
        lyn_json_set_json(out, k2, empty);
        lyn_release_(empty);
    }
    lyn_release_(k1);
    lyn_release_(k2);
    return out;
}

LynJson *lyn_ai_result(LynStr *name, bool ok, LynStr *out) {
    LynJson *j = lyn_json_obj();
    LynStr *k1 = lyn_str_new("tool");
    LynStr *k2 = lyn_str_new("ok");
    LynStr *k3 = lyn_str_new("output");
    lyn_json_set_str(j, k1, name);
    lyn_json_set_bool(j, k2, ok);
    lyn_json_set_str(j, k3, out);
    lyn_release_(k1);
    lyn_release_(k2);
    lyn_release_(k3);
    return j;
}

LynRes *lyn_ai_validate_args(LynJson *args, LynList *required) {
    if (!args || args->kind != 6)
        return lyn_res_err_owned(lyn_str_new("arguments must be a JSON object"));
    size_t cap = 128, n = 0;
    char *missing = (char *)malloc(cap);
    missing[0] = 0;
    int64_t nreq = required ? required->len : 0;
    for (int64_t i = 0; i < nreq; i++) {
        if (required->items[i].tag != LYN_TAG_PTR) continue;
        LynStr *k = (LynStr *)required->items[i].as.p;
        LynJson *v = lyn_json_get_key(args, k);
        if (!v || v->kind == 0) {
            size_t need = n + (size_t)k->len + 3;
            if (need > cap) {
                cap = need * 2;
                missing = (char *)realloc(missing, cap);
            }
            if (n) missing[n++] = ',';
            memcpy(missing + n, k->data, (size_t)k->len);
            n += (size_t)k->len;
            missing[n] = 0;
        }
    }
    LynRes *r;
    if (n == 0) {
        r = lyn_res_ok(lyn_val_bool(true));
    } else {
        char *msg = (char *)malloc(n + 64);
        snprintf(msg, n + 64, "missing required argument(s): %s", missing);
        r = lyn_res_err_owned(lyn_str_new(msg));
        free(msg);
    }
    free(missing);
    return r;
}

LynRes *lyn_ai_extract_json(LynStr *text) {
    if (!text) return lyn_res_err_owned(lyn_str_new("empty input"));
    int64_t start = -1;
    for (int64_t i = 0; i < text->len; i++) {
        if (text->data[i] == '{' || text->data[i] == '[') {
            start = i;
            break;
        }
    }
    if (start < 0) return lyn_res_err_owned(lyn_str_new("no JSON found in text"));
    int depth = 0;
    int in_str = 0, esc = 0;
    int64_t end = -1;
    for (int64_t i = start; i < text->len; i++) {
        char c = text->data[i];
        if (in_str) {
            if (esc) esc = 0;
            else if (c == '\\') esc = 1;
            else if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') {
            in_str = 1;
        } else if (c == '{' || c == '[') {
            depth++;
        } else if (c == '}' || c == ']') {
            depth--;
            if (depth == 0) {
                end = i;
                break;
            }
        }
    }
    if (end < 0) return lyn_res_err_owned(lyn_str_new("unbalanced JSON in text"));
    LynStr *slice = lyn_str_newn(text->data + start, (size_t)(end - start + 1));
    LynRes *r = lyn_json_decode(slice);
    lyn_release_(slice);
    return r;
}

LynStr *lyn_ai_repair(LynStr *diag) {
    LynStr *a = lyn_str_new(
        "The Lyn compiler rejected the previous output. Diagnostic: ");
    LynStr *b = lyn_str_new(
        ". Repair the code so the contract holds, then return the full file. "
        "Rules: `requires` guards the caller, `ensures` guards the callee, and "
        "`result` is bound in postconditions.");
    LynStr *t1 = lyn_str_concat(a, diag ? diag : lyn_str_empty());
    LynStr *out = lyn_str_concat(t1, b);
    lyn_release_(a);
    lyn_release_(b);
    lyn_release_(t1);
    return out;
}
