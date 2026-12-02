// An extern taking a callback (FastGoose, tools/extern_callbacks.md),
// codegen's part: included inside struct CodeGen. The parser lowered the
// declaration into a Goose wrapper around the C function
// (extern_callback_parse.h). Here its stand-ins become constants, the
// callback's call in the branch that runs becomes an environment and a
// thunk C calls through, and the C function gets both as two more arguments:
//
//   if (1) {
//       gs_cbenv_1 gs_cbev_1; ...           // the call's arguments but C's
//       r = c_run(id, regs, (void *)gs_cbthunk_1, (void *)&gs_cbev_1);
//       gs_cbtop = gs_cbev_1.gs_prev;
//       while (0) { ... }                   // checked only
//   }
//
// The environments of the extern calls running on a thread are a chain from
// gs_cbtop; a thunk finds its own there before it reads it, so a callback C
// kept past its extern call, or calls from another thread, stops the program
// instead of reading an environment that is gone.

int cbenvs = 0;
// The environment and thunk of the callback being emitted, and whether the
// next call of a specialization is its call (a CB_ONCE was just emitted).
string cbenv, cbthunk;
bool cbpending = false;

// A stand-in's value; false for any other extern.
bool EmitCbStandIn(FnSpec *sp, vector<string> &rets) {
    switch (sp->sf->cbrole) {
        case CB_ONCE:
            cbpending = true;
            rets.push_back("1");
            return true;
        case CB_LOOP:
            if (!cbenv.empty()) L("gs_cbtop = ", cbenv, ".gs_prev;");
            rets.push_back("0");
            return true;
        case CB_ARG:
            // The callback's parameter where C supplies it; a zero in the
            // branch that never runs.
            rets.push_back(cbpending ? cat("gs_cba", sp->sf->cbindex)
                                     : cat("((", CT(sp->rets[0]), ")0)"));
            return true;
    }
    return false;
}

// The C function's two more arguments, and its prototype's two more parameters.
string CbArgs() {
    return cbenv.empty() ? string("0, 0") : cat("(void *)", cbthunk, ", (void *)&", cbenv);
}

// The callback's call with the C arguments `args`: the environment holding
// them all but C's, and the thunk C calls with its own.
void EmitCbSite(FnSpec *sp, const vector<string> &args, Line ln, string &retout, bool declret) {
    cbpending = false;
    auto &ki = sinfo[sp];
    if (ki.hasrf)
        Fail(ln, "a callback C calls cannot leave the extern call: it may not return from a "
                 "function around it (tools/extern_callbacks.md)");
    auto sig = SigParams(sp, false);
    vector<string> fields;
    for (size_t b = 0; !sig.empty();) {
        auto e = sig.find(", ", b);
        fields.push_back(sig.substr(b, e == string::npos ? e : e - b));
        if (e == string::npos) break;
        b = e + 2;
    }
    if (fields.size() != args.size()) Fail(ln, "internal: a callback's arguments");
    auto nameof = [](const string &d) { return d.substr(d.find_last_of(" *") + 1); };
    auto k = ++cbenvs;
    cbenv = cat("gs_cbev_", k);
    cbthunk = cat("gs_cbthunk_", k);
    auto envt = cat("gs_cbenv_", k);
    if (k == 1) Append(data, "static GS_TLS void *gs_cbtop;\n");
    string decl = "typedef struct {\n    void *gs_prev;\n";
    string set, call, params;
    for (size_t i = 0; i < fields.size(); i++) {
        if (i) call += ", ";
        if (args[i].rfind("gs_cba", 0) == 0) {
            auto ty = fields[i].substr(0, fields[i].size() - nameof(fields[i]).size());
            Append(params, ", ", ty, args[i]);
            call += args[i];
            continue;
        }
        auto f = nameof(fields[i]);
        Append(decl, "    ", fields[i], ";\n");
        Append(set, " ", cbenv, ".", f, " = ", args[i], ";");
        Append(call, "e->", f);
    }
    auto rt = ki.cret >= 0 ? CT(sp->rets[ki.cret]) : string("void");
    Append(code, decl, "} ", envt, ";\n\n");
    Append(code, "static ", rt, " ", cbthunk, "(void *gs_ev", params, ") {\n",
           "    void *gs_p = gs_cbtop;\n",
           "    while (gs_p && gs_p != gs_ev) gs_p = *(void **)gs_p;\n",
           "    if (!gs_p)\n",
           "        gs_panic(\"a callback was called after its extern call returned, or on \"\n",
           "                 \"another thread\");\n",
           "    ", envt, " *e = (", envt, " *)gs_ev;\n",
           "    ", rt == "void" ? "" : "return ", ki.cname, "(", call, ");\n}\n\n");
    L(envt, " ", cbenv, "; ", cbenv, ".gs_prev = gs_cbtop;", set, " gs_cbtop = &", cbenv, ";");
    if (ki.cret >= 0) {
        if (declret) {
            retout = T();
            L(rt, " ", retout, " = 0;");
        } else {
            L(retout, " = 0;");
        }
    }
}
