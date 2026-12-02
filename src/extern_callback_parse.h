// An extern taking a callback (FastGoose, tools/extern_callbacks.md), the
// parser's part: included inside struct Parser.
//
//   extern fn run<F: fn(i64, u64) -> u64>(id: i64, regs: u64[:]) -> i64 = "c_run";
//
// becomes the C function, renamed and without the type parameter, and a Goose
// function under the declared name that calls it, checked as if C called the
// callback any number of times while it runs:
//
//   extern fn __cbx_run(id: i64, regs: u64[:]) -> i64 = "c_run";   // CB_EXTERN
//   fn run<F: fn(i64, u64) -> u64>(id: i64, regs: u64[:]) -> i64 {
//       var __r = default<i64>();
//       if __cbonce_k() {                          // CB_ONCE: emitted as 1
//           F(__cbarg_k_0(), __cbarg_k_1())        // the environment, a thunk
//           __r = __cbx_run(id, regs)              // the call, given both
//           while __cbloop_k() {                   // CB_LOOP: emitted as 0
//               F(__cbarg_k_0(), __cbarg_k_1())
//               __r = __cbx_run(id, regs)
//           }
//       }
//       __r
//   }
//
// The callback's parameters and result are scalars.

int cbcount = 0;

// Splits `s` at the commas outside brackets.
static vector<string> CbSplit(string_view s) {
    vector<string> out;
    int depth = 0;
    size_t b = 0;
    for (size_t i = 0; i <= s.size(); i++) {
        auto c = i < s.size() ? s[i] : ',';
        if (c == '(' || c == '[' || c == '<' || c == '{') depth++;
        else if ((c == ')' || c == ']' || c == '>' || c == '}') && !(c == '>' && i && s[i - 1] == '-'))
            depth--;
        else if (c == ',' && depth == 0) {
            auto t = string(s.substr(b, i - b));
            auto f = t.find_first_not_of(" \t\r\n"), l = t.find_last_not_of(" \t\r\n");
            if (f != string::npos) out.push_back(t.substr(f, l - f + 1));
            b = i + 1;
        }
    }
    return out;
}

static bool CbScalar(string_view t) {
    static const char *names[] = { "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64",
                                   "f32", "f64", "bool" };
    for (auto n : names) if (t == n) return true;
    return false;
}

// The declaration parsed as `sf`, from `text`, its source: lowers it as above,
// leaving `sf` the C function and adding the rest to the top-level declarations.
void ExternCallbackLower(SFunction *sf, string_view text) {
    // At the declaration, which the lexer is past.
    auto fail = [&](const string &why) {
        auto ls = text.data();
        while (ls > lex.source && ls[-1] != '\n') ls--;
        lex.ErrorAt(cat("extern fn ", sf->name, " taking a callback: ", why,
                        " (tools/extern_callbacks.md)"),
                    sf->line.line, ls, text.data());
    };
    if (sf->generics.size() != 1 || !sf->generics[0].bound)
        fail("it takes one type parameter, the callback, bound by its type: <F: fn(i64) -> u64>");
    if (!sf->dylib.empty()) fail("it cannot be bound from a shared library");
    if (sf->rets.size() > 1) fail("it returns at most one value");
    // The source's pieces: the type parameter's bound, the parameter list and
    // the result.
    auto skipstr = [&](size_t &i) {
        if (text[i] != '"') return false;
        for (i++; i < text.size() && text[i] != '"'; i++) if (text[i] == '\\') i++;
        return true;
    };
    auto close = [&](size_t i, char open, char shut) {
        int depth = 0;
        for (; i < text.size(); i++) {
            if (skipstr(i)) continue;
            if (text[i] == '-' && i + 1 < text.size() && text[i + 1] == '>') { i++; continue; }
            if (text[i] == open) depth++;
            else if (text[i] == shut && --depth == 0) return i;
        }
        fail("its declaration could not be read back");
        return i;
    };
    auto lt = text.find('<');
    auto gt = close(lt, '<', '>');
    auto gen = text.substr(lt + 1, gt - lt - 1);
    auto lp = text.find('(', gt);
    auto rp = close(lp, '(', ')');
    auto params = text.substr(lp + 1, rp - lp - 1);
    string ret;
    auto rest = text.substr(rp + 1);
    if (auto a = rest.find("->"); a != string_view::npos) {
        auto e = rest.find_first_of("=;", a);
        ret = string(rest.substr(a + 2, e - a - 2));
        while (!ret.empty() && isspace((unsigned char)ret.back())) ret.pop_back();
        while (!ret.empty() && isspace((unsigned char)ret.front())) ret.erase(0, 1);
    }
    // The bound: fn(P, ...) or fn(P, ...) -> R, of scalars.
    auto colon = gen.find(':');
    auto bound = gen.substr(colon + 1);
    auto fp = bound.find("fn");
    auto bl = bound.find('(', fp);
    if (fp == string_view::npos || bl == string_view::npos)
        fail("the callback's bound is a function type: <F: fn(i64) -> u64>");
    size_t depth = 0, br = bl;
    for (; br < bound.size(); br++) {
        if (bound[br] == '(') depth++;
        else if (bound[br] == ')' && --depth == 0) break;
    }
    auto cbparams = CbSplit(bound.substr(bl + 1, br - bl - 1));
    for (auto &p : cbparams)
        if (!CbScalar(p)) fail(cat("a callback parameter is a scalar, not ", p));
    auto cbret = string(bound.substr(br + 1));
    if (auto a = cbret.find("->"); a != string::npos) {
        cbret = cbret.substr(a + 2);
        while (!cbret.empty() && isspace((unsigned char)cbret.back())) cbret.pop_back();
        while (!cbret.empty() && isspace((unsigned char)cbret.front())) cbret.erase(0, 1);
        if (!CbScalar(cbret)) fail(cat("the callback returns a scalar or nothing, not ", cbret));
    }
    auto F = string(sf->generics[0].name);
    auto name = string(sf->name);
    auto k = cat(lex.fileidx, "_", ++cbcount);
    auto cname = cat("__cbx", k, "_", name);
    // The C function.
    sf->name = ast.Intern(cname);
    sf->qname = ast.QualifiedName(sf->ns, sf->name);
    sf->generics.clear();
    sf->cbrole = CB_EXTERN;
    // C runs Goose code, which may move any stack top.
    sf->readsalltops = true;
    // The stand-ins and the wrapper.
    string src = cat("extern pure fn __cbonce", k, "() -> bool;\n",
                     "extern pure fn __cbloop", k, "() -> bool;\n");
    string args;
    for (size_t i = 0; i < cbparams.size(); i++) {
        Append(src, "extern pure fn __cbarg", k, "_", i, "() -> ", cbparams[i], ";\n");
        Append(args, i ? ", " : "", "__cbarg", k, "_", i, "()");
    }
    string pass;
    for (size_t i = 0; i < sf->params.size(); i++) Append(pass, i ? ", " : "", sf->params[i].name);
    auto call = cat(cname, "(", pass, ")");
    auto set = ret.empty() ? call : cat("__r = ", call);
    // A block is expanded where it is called; C calls a function, so the
    // callback is called through a nested one, which is not inlined into the
    // wrapper (Optimizer::TryInline).
    string fps, fas;
    for (size_t i = 0; i < cbparams.size(); i++) {
        Append(fps, i ? ", " : "", "a", i, ": ", cbparams[i]);
        Append(fas, i ? ", " : "", "a", i);
    }
    auto hasret = bound.substr(br + 1).find("->") != string_view::npos;
    Append(src, sf->isdeprecated ? "deprecated " : "", "fn ", name, "<", gen, ">(", params, ")",
           ret.empty() ? "" : cat(" -> ", ret), " {\n",
           "    fn __cbfn(", fps, ")", hasret ? cat(" -> ", cbret) : "", " { ",
           hasret ? "return " : "", F, "(", fas, "); }\n",
           ret.empty() ? "" : cat("    var __r = default<", ret, ">();\n"),
           "    if __cbonce", k, "() {\n",
           "        __cbfn(", args, ");\n",
           "        ", set, ";\n",
           "        while __cbloop", k, "() {\n",
           "            __cbfn(", args, ");\n",
           "            ", set, ";\n",
           "        }\n",
           "    }\n",
           ret.empty() ? "" : "    __r\n",
           "}\n");
    // On one line, the declaration's, which every node of it carries.
    for (auto &c : src) if (c == '\n') c = ' ';
    static std::deque<string> texts;
    auto &t = texts.emplace_back(src);
    auto saved = lex;
    auto savedfn = curfn;
    lex = Lexer(saved.filename, t.c_str(), saved.fileidx);
    lex.line = lex.tokline = lex.prevendline = sf->line.line;
    try {
        curfn = nullptr;
        vector<FnDecl *> decls;
        while (lex.tok != T_EOF) {
            auto d = ParseFnDecl(false);
            decls.push_back(d);
        }
        for (auto d : decls) {
            auto g = d->sf;
            auto n = string_view(g->name);
            if (n.substr(0, 8) == "__cbonce") g->cbrole = CB_ONCE;
            else if (n.substr(0, 8) == "__cbloop") g->cbrole = CB_LOOP;
            else if (n.substr(0, 7) == "__cbarg") {
                g->cbrole = CB_ARG;
                g->cbindex = atoi(string(n.substr(n.rfind('_') + 1)).c_str());
            } else {
                g->cbwrapper = true;
                g->doc = sf->doc;
            }
            ast.topdecls.push_back(d);
        }
    } catch (...) {
        lex = saved;
        curfn = savedfn;
        throw;
    }
    lex = saved;
    curfn = savedfn;
}
