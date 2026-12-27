/* Translates a shader in Blender's shader syntax (a .bsl.hh file, as in Blender's gpu/shaders)
 * to MSL or HLSL: the subset gpu/shaders/bui_ui.bsl.hh uses, with the conventions of Blender's
 * source/blender/gpu/shader_tool:
 *
 * - Interface structs: [[attribute(n)]] vertex inputs, [[flat]] / [[smooth]] / [[no_perspective]]
 *   stage outputs, [[frag_color(n)]] fragment outputs.
 * - One resource table: a struct of [[uniform(n)]] constants and [[sampler(n)]] textures whose
 *   member functions read them, passed to a stage as [[resource_table]] const T &srt.
 * - [[vertex]] / [[fragment]] void functions with [[in]], [[out]], [[position]], [[frag_coord]],
 *   [[vertex_id]] and [[instance_id]] parameters, paired by PipelineGraphic name(vert, frag)
 *   into the entry points name_vert and name_frag.
 * - GLSL built-in names (mix, texelFetch, texture, floatBitsToUint, atan(y, x)) and
 *   gpu_discard_fragment().
 *
 * MSL keeps the C++ (minus namespaces); the prelude in gpu/shaders/compat defines the built-ins
 * and sampler types. HLSL (shader model 4, fxc) gets no preprocessor: the resource table becomes
 * globals and free functions, references become out / inout parameters, built-ins are rewritten,
 * and single-argument vector constructors become casts (HLSL has no float4(0.0f)).
 *
 * Bindings: uniform n is MSL buffer 1 + n (buffer 0 holds the vertices) and HLSL b<n>; sampler n
 * is texture n. Textures read with texture() also get a sampler, numbered in slot order among
 * them. Vertex inputs match by [[attribute(n)]] in MSL and by their upper-cased name as the HLSL
 * semantic. Textures are bound in the fragment stage only.
 *
 * Usage: shader_tool --msl|--hlsl [--prelude FILE] [--embed NAME] -o OUT SOURCE
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

enum class Kind { Space, Comment, Pre, Ident, Number, Punct };

struct Tok {
  Kind kind;
  std::string s;
  int line;
};

enum class Lang { Msl, Hlsl };

struct Attr {
  std::string name, arg;
};

struct Field {
  std::vector<Attr> attrs;
  std::string type, name;
};

struct StructInfo {
  std::string name;
  std::vector<Field> fields;
};

struct Param {
  std::vector<Attr> attrs;
  bool is_const = false, ref = false;
  std::string type, name;
};

struct Func {
  std::string stage; /* "vertex", "fragment" or empty */
  std::string ret, name;
  std::vector<Param> params;
  bool is_const = false;
  int body_begin = 0, body_end = 0; /* the tokens inside the braces */
};

struct Pipeline {
  std::string name, vert, frag;
};

std::string g_path;

[[noreturn]] void fail(int line, const std::string &msg)
{
  fprintf(stderr, "%s:%d: error: %s\n", g_path.c_str(), line, msg.c_str());
  exit(1);
}

std::string read_file(const std::string &path)
{
  std::string s;
  FILE *f = fopen(path.c_str(), "rb");
  if (f) {
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
      s.append(buf, n);
    }
  }
  if (!f || ferror(f)) { /* a directory opens, then fails to read */
    fprintf(stderr, "shader_tool: cannot read %s\n", path.c_str());
    exit(1);
  }
  fclose(f);
  return s;
}

/* Replaces `path` with `text`; on failure the old file stays. */
bool write_file(const std::string &path, const std::string &text)
{
  const std::string tmp = path + ".tmp";
  FILE *f = fopen(tmp.c_str(), "wb");
  bool ok = f && fwrite(text.data(), 1, text.size(), f) == text.size();
  if (f) {
    ok &= fclose(f) == 0; /* buffered bytes can fail here */
    ok = ok && rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) {
      remove(tmp.c_str());
    }
  }
  if (!ok) {
    fprintf(stderr, "shader_tool: cannot write %s\n", path.c_str());
  }
  return ok;
}

/* -------------------------------------------------------------------- */
/** \name Tokens
 * \{ */

std::vector<Tok> lex(const std::string &src)
{
  static const char *const puncts[] = {"<<=", ">>=", "::", "->", "&&", "||", "==", "!=", "<=",
                                       ">=",  "<<",  ">>", "+=", "-=", "*=", "/=", "&=", "|=",
                                       "^=",  "++",  "--"};
  std::vector<Tok> out;
  size_t i = 0;
  int line = 1;
  bool line_start = true;
  while (i < src.size()) {
    const size_t b = i;
    const int l = line;
    const char c = src[i];
    Kind kind;
    if (isspace((unsigned char)c)) {
      while (i < src.size() && isspace((unsigned char)src[i])) {
        line_start |= src[i] == '\n';
        line += src[i++] == '\n';
      }
      out.push_back({Kind::Space, src.substr(b, i - b), l});
      continue;
    }
    if (c == '#' && line_start) {
      while (i < src.size() && src[i] != '\n') {
        if (src[i] == '\\' && i + 1 < src.size() && src[i + 1] == '\n') {
          line++;
          i++;
        }
        i++;
      }
      kind = Kind::Pre;
    }
    else if (src.compare(i, 2, "//") == 0) {
      while (i < src.size() && src[i] != '\n') {
        i++;
      }
      kind = Kind::Comment;
    }
    else if (src.compare(i, 2, "/*") == 0) {
      const size_t e = src.find("*/", i + 2);
      if (e == std::string::npos) {
        fail(line, "unterminated comment");
      }
      for (; i < e + 2; i++) {
        line += src[i] == '\n';
      }
      kind = Kind::Comment;
    }
    else if (isalpha((unsigned char)c) || c == '_') {
      while (i < src.size() && (isalnum((unsigned char)src[i]) || src[i] == '_')) {
        i++;
      }
      kind = Kind::Ident;
    }
    else if (isdigit((unsigned char)c) || (c == '.' && isdigit((unsigned char)src[i + 1]))) {
      const bool hex = src.compare(i, 2, "0x") == 0 || src.compare(i, 2, "0X") == 0;
      while (i < src.size() &&
             (isalnum((unsigned char)src[i]) || src[i] == '.' ||
              (!hex && (src[i] == '+' || src[i] == '-') &&
               (src[i - 1] == 'e' || src[i - 1] == 'E'))))
      {
        i++;
      }
      kind = Kind::Number;
    }
    else {
      size_t len = 1;
      for (const char *p : puncts) {
        if (src.compare(i, strlen(p), p) == 0) {
          len = strlen(p);
          break;
        }
      }
      i += len;
      kind = Kind::Punct;
    }
    line_start = false;
    out.push_back({kind, src.substr(b, i - b), l});
  }
  return out;
}

bool trivia(const Tok &t)
{
  return t.kind == Kind::Space || t.kind == Kind::Comment;
}

struct Parser {
  std::vector<Tok> t;

  int next(int i) const
  {
    i++;
    while (i < (int)t.size() && trivia(t[i])) {
      i++;
    }
    return i;
  }
  int skip(int i) const /* i, or the first significant token after it */
  {
    while (i < (int)t.size() && trivia(t[i])) {
      i++;
    }
    return i;
  }
  bool is(int i, const char *s) const
  {
    return i < (int)t.size() && t[i].s == s;
  }
  void expect(int i, const char *s) const
  {
    if (!is(i, s)) {
      fail(i < (int)t.size() ? t[i].line : t.back().line,
           std::string("expected '") + s + "'" +
               (i < (int)t.size() ? ", got '" + t[i].s + "'" : ""));
    }
  }
  /* The first token from i on, before `end`, that is one of `stops`. */
  int until(int i, int end, std::initializer_list<const char *> stops) const
  {
    for (int j = skip(i); j < end; j = next(j)) {
      for (const char *s : stops) {
        if (is(j, s)) {
          return j;
        }
      }
    }
    std::string msg;
    for (const char *s : stops) {
      msg += std::string(msg.empty() ? "expected '" : " or '") + s + "'";
    }
    fail(i < (int)t.size() ? t[i].line : t.back().line, msg);
  }
  int until(int i, std::initializer_list<const char *> stops) const
  {
    return until(i, (int)t.size(), stops);
  }
  const std::string &ident(int i) const
  {
    if (i >= (int)t.size() || t[i].kind != Kind::Ident) {
      fail(i < (int)t.size() ? t[i].line : t.back().line, "expected a name");
    }
    return t[i].s;
  }
  /* The token closing the bracket at i. */
  int close(int i) const
  {
    int depth = 0;
    for (int j = i; j < (int)t.size(); j++) {
      const std::string &s = t[j].s;
      if (t[j].kind != Kind::Punct) {
        continue;
      }
      if (s == "(" || s == "[" || s == "{") {
        depth++;
      }
      else if (s == ")" || s == "]" || s == "}") {
        if (--depth == 0) {
          return j;
        }
      }
    }
    fail(t[i].line, "unbalanced '" + t[i].s + "'");
  }
  bool attr_start(int i) const
  {
    return is(i, "[") && i + 1 < (int)t.size() && is(i + 1, "[");
  }
  /* Reads [[a, b(c)]] [[d]] ... from i; returns the first token after them. */
  int attrs(int i, std::vector<Attr> &out) const
  {
    i = skip(i);
    while (attr_start(i)) {
      const int end = close(i);
      for (int j = next(i + 1); j < end - 1;) {
        Attr a{t[j].s, ""};
        j = next(j);
        if (is(j, "(")) {
          const int c = close(j);
          for (int k = j + 1; k < c; k++) {
            if (!trivia(t[k])) {
              a.arg += t[k].s;
            }
          }
          j = next(c);
        }
        out.push_back(a);
        if (is(j, ",")) {
          j = next(j);
        }
      }
      i = next(end);
    }
    return i;
  }
  /* Text of the significant tokens in [b, e), single-spaced between words. */
  std::string text(int b, int e) const
  {
    std::string s;
    for (int i = b; i < e; i++) {
      if (trivia(t[i])) {
        continue;
      }
      if (!s.empty() && (isalnum((unsigned char)s.back()) || s.back() == '_') &&
          (isalnum((unsigned char)t[i].s[0]) || t[i].s[0] == '_'))
      {
        s += ' ';
      }
      s += t[i].s;
    }
    return s;
  }
};

const Attr *find(const std::vector<Attr> &attrs, const char *name)
{
  for (const Attr &a : attrs) {
    if (a.name == name) {
      return &a;
    }
  }
  return nullptr;
}

std::string upper(std::string s)
{
  for (char &c : s) {
    c = (char)toupper((unsigned char)c);
  }
  return s;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Translation
 * \{ */

struct Translator {
  Parser p;
  Lang lang;
  std::map<std::string, StructInfo> structs;
  std::string res_name; /* the resource table's struct */
  std::vector<Field> res;
  std::vector<std::string> sampled; /* textures read with texture(), in slot order */
  std::map<std::string, Func> funcs;
  std::vector<Pipeline> pipelines;
  std::set<std::string> srt_names; /* parameters that are the resource table */
  std::string out;

  bool hlsl() const
  {
    return lang == Lang::Hlsl;
  }

  /* --- Pre-pass: what the rewrites need to know before emitting. */

  void scan()
  {
    const std::vector<Tok> &t = p.t;
    std::set<std::string> read_by_texture;
    for (int i = 0; i < (int)t.size(); i++) {
      if (t[i].kind != Kind::Ident) {
        continue;
      }
      if (t[i].s == "texture" && p.is(p.next(i), "(")) {
        int j = p.next(p.next(i));
        if (p.is(p.next(j), ".") || p.is(p.next(j), "->")) {
          j = p.next(p.next(j));
        }
        read_by_texture.insert(p.ident(j));
      }
      if (t[i].s == "resource_table") {
        /* [[resource_table]] const T &name */
        int name = p.until(i, {",", ")"}) - 1;
        while (trivia(t[name])) {
          name--;
        }
        srt_names.insert(p.ident(name));
      }
    }
    std::multimap<int, std::string> by_slot;
    for (const Field &f : res) {
      const Attr *s = find(f.attrs, "sampler");
      if (s && read_by_texture.count(f.name)) {
        by_slot.emplace(atoi(s->arg.c_str()), f.name);
      }
    }
    for (const auto &[slot, name] : by_slot) {
      sampled.push_back(name);
    }
  }

  /* Struct and resource table layouts, read before anything is emitted. */
  void collect()
  {
    const std::vector<Tok> &t = p.t;
    for (int i = 0; i < (int)t.size(); i++) {
      if (t[i].kind != Kind::Ident || t[i].s != "struct") {
        continue;
      }
      std::vector<Attr> sattrs;
      int j = p.attrs(p.next(i), sattrs);
      StructInfo info{p.ident(j), {}};
      j = p.next(j);
      p.expect(j, "{");
      const int end = p.close(j);
      bool is_res = false;
      for (j = p.next(j); j < end;) {
        Field f;
        j = p.attrs(j, f.attrs);
        const int k = p.until(j, end, {"(", ";"});
        if (p.is(k, "(")) { /* a member function */
          int body = p.next(p.close(k));
          if (p.is(body, "const")) {
            body = p.next(body);
          }
          p.expect(body, "{");
          j = p.next(p.close(body));
          continue;
        }
        int name = k - 1;
        while (trivia(t[name])) {
          name--;
        }
        f.name = t[name].s;
        f.type = p.text(j, name);
        if (f.type.rfind("const ", 0) == 0) {
          f.type = f.type.substr(6);
        }
        if (find(f.attrs, "uniform") || find(f.attrs, "sampler")) {
          is_res = true;
        }
        info.fields.push_back(f);
        j = p.next(k);
      }
      if (is_res) {
        if (!res_name.empty() && res_name != info.name) {
          fail(t[i].line, "more than one resource table");
        }
        res_name = info.name;
        res = info.fields;
      }
      structs[info.name] = info;
    }
  }

  int sampler_index(const std::string &tex) const
  {
    for (size_t i = 0; i < sampled.size(); i++) {
      if (sampled[i] == tex) {
        return (int)i;
      }
    }
    return -1;
  }

  /* --- Expressions and statements */

  /* Splits the call arguments of the '(' at i: [b, e) ranges, and the closing ')'. */
  std::vector<std::pair<int, int>> args(int i, int &close) const
  {
    std::vector<std::pair<int, int>> r;
    close = p.close(i);
    int b = i + 1, depth = 0;
    for (int j = i + 1; j < close; j++) {
      const std::string &s = p.t[j].s;
      if (p.t[j].kind != Kind::Punct) {
        continue;
      }
      if (s == "(" || s == "[" || s == "{") {
        depth++;
      }
      else if (s == ")" || s == "]" || s == "}") {
        depth--;
      }
      else if (s == "," && depth == 0) {
        r.push_back({b, j});
        b = j + 1;
      }
    }
    if (p.skip(b) < close) {
      r.push_back({b, close});
    }
    return r;
  }

  static std::string trim(const std::string &s)
  {
    const size_t b = s.find_first_not_of(" \t\n");
    const size_t e = s.find_last_not_of(" \t\n");
    return b == std::string::npos ? "" : s.substr(b, e - b + 1);
  }

  static bool vector_type(const std::string &s)
  {
    static const std::set<std::string> v = {"float2", "float3", "float4", "int2", "int3",
                                            "int4",   "uint2",  "uint3",  "uint4", "bool2",
                                            "bool3",  "bool4"};
    return v.count(s) != 0;
  }

  /* The tokens [b, e) of a function body or expression, in the target language. */
  std::string rw(int b, int e) const
  {
    static const std::map<std::string, std::string> hlsl_names = {
        {"mix", "lerp"},
        {"fract", "frac"},
        {"floatBitsToUint", "asuint"},
        {"floatBitsToInt", "asint"},
        {"uintBitsToFloat", "asfloat"},
        {"inversesqrt", "rsqrt"},
        {"constexpr", "const"},
    };
    const std::vector<Tok> &t = p.t;
    std::string s;
    for (int i = b; i < e; i++) {
      const Tok &k = t[i];
      if (k.kind != Kind::Ident || !hlsl()) {
        s += k.s;
        continue;
      }
      const int n = p.next(i);
      if ((srt_names.count(k.s) && p.is(n, ".")) || (k.s == "this" && p.is(n, "->"))) {
        i = n; /* the table's members are globals */
        continue;
      }
      if (p.is(n, "(")) {
        int c;
        const auto a = args(n, c);
        auto arg = [&](int x) { return trim(rw(a[x].first, a[x].second)); };
        if (k.s == "atan" && a.size() == 2) {
          s += "atan2(" + arg(0) + ", " + arg(1) + ")";
          i = c;
          continue;
        }
        if (vector_type(k.s) && a.size() == 1) {
          s += "((" + k.s + ")(" + arg(0) + "))";
          i = c;
          continue;
        }
        if (k.s == "texelFetch") {
          if (a.size() != 3) {
            fail(k.line, "texelFetch takes 3 arguments");
          }
          s += arg(0) + ".Load(int3(" + arg(1) + ", " + arg(2) + "))";
          i = c;
          continue;
        }
        if (k.s == "texture") {
          if (a.size() != 2) {
            fail(k.line, "texture takes 2 arguments");
          }
          const std::string tex = arg(0);
          s += tex + ".Sample(" + tex + "_smp, " + arg(1) + ")";
          i = c;
          continue;
        }
        if (k.s == "gpu_discard_fragment") {
          s += "discard";
          i = c;
          continue;
        }
      }
      const auto r = hlsl_names.find(k.s);
      s += r != hlsl_names.end() ? r->second : k.s;
    }
    return s;
  }

  /* --- Declarations */

  /* A parameter list ( ... ) at i. */
  std::vector<Param> params(int i) const
  {
    std::vector<Param> r;
    int c;
    for (const auto &[b, e] : args(i, c)) {
      Param q;
      int j = p.attrs(b, q.attrs);
      if (p.is(j, "const")) {
        q.is_const = true;
        j = p.next(j);
      }
      int last = e - 1;
      while (trivia(p.t[last])) {
        last--;
      }
      q.name = p.t[last].s;
      int type_end = last;
      int amp = last - 1;
      while (trivia(p.t[amp])) {
        amp--;
      }
      if (p.t[amp].s == "&") {
        q.ref = true;
        type_end = amp;
      }
      q.type = p.text(j, type_end);
      r.push_back(q);
    }
    return r;
  }

  std::string param_decl(const Param &q) const
  {
    if (hlsl()) {
      if (find(q.attrs, "resource_table")) {
        return "";
      }
      const char *dir = "";
      if (q.ref && !q.is_const) {
        dir = find(q.attrs, "out") || find(q.attrs, "position") ? "out " : "inout ";
      }
      return dir + q.type + " " + q.name;
    }
    std::string d = q.ref ? "thread " : "";
    d += q.is_const ? "const " : "";
    return d + q.type + (q.ref ? " &" : " ") + q.name;
  }

  /* A function at i (its return type), member functions included; returns the token after it. */
  int function(int i, const std::string &stage, bool method)
  {
    Func f;
    f.stage = stage;
    const int paren = p.until(i, {"("});
    int name = paren - 1;
    while (trivia(p.t[name])) {
      name--;
    }
    f.name = p.t[name].s;
    f.ret = p.text(i, name);
    if (f.ret.rfind("static ", 0) == 0) {
      f.ret = f.ret.substr(7);
    }
    f.params = params(paren);
    int j = p.next(p.close(paren));
    if (p.is(j, "const")) {
      f.is_const = true;
      j = p.next(j);
    }
    p.expect(j, "{");
    const int end = p.close(j);
    f.body_begin = j + 1;
    f.body_end = end;

    const std::string indent = method && !hlsl() ? "  " : "";
    std::string sig = f.ret + " " + f.name + "(";
    bool first = true;
    for (const Param &q : f.params) {
      const std::string d = param_decl(q);
      if (d.empty()) {
        continue;
      }
      sig += (first ? "" : ", ") + d;
      first = false;
    }
    sig += ")";
    if (f.is_const && !hlsl()) {
      sig += " const";
    }
    out += sig + "\n" + indent + "{" + rw(f.body_begin, f.body_end) + "}";
    if (!stage.empty()) {
      funcs[f.name] = f;
    }
    return end + 1;
  }

  /* A struct at i ("struct"); returns the token after its ';'. */
  int structure(int i)
  {
    std::vector<Attr> sattrs;
    int j = p.attrs(p.next(i), sattrs);
    const std::string name = p.t[j].s;
    const bool is_res = name == res_name;
    j = p.next(j);
    const int end = p.close(j);
    if (!(is_res && hlsl())) {
      out += "struct " + name + " {";
    }
    /* HLSL: the table's members become globals and its functions follow them, each with the
     * comments before it, one level less indented. */
    const bool flatten = is_res && hlsl();
    std::string methods, pending;
    auto dedent = [](std::string x) {
      for (size_t at = 0; (at = x.find("\n  ", at)) != std::string::npos; at++) {
        x.erase(at + 1, 2);
      }
      return x;
    };
    for (j = j + 1; j < end;) {
      if (trivia(p.t[j])) {
        (flatten ? pending : out) += p.t[j++].s;
        continue;
      }
      Field f;
      const int decl = p.attrs(j, f.attrs);
      const int k = p.until(decl, end, {"(", ";"});
      if (p.is(k, "(")) {
        if (flatten) {
          std::string saved;
          saved.swap(out);
          j = function(decl, "", true);
          methods += dedent(pending + out);
          pending.clear();
          out.swap(saved);
        }
        else {
          j = function(decl, "", true);
        }
        continue;
      }
      int nm = k - 1;
      while (trivia(p.t[nm])) {
        nm--;
      }
      f.name = p.t[nm].s;
      int tb = decl;
      if (p.is(tb, "const")) {
        tb = p.next(tb);
      }
      f.type = p.text(tb, nm);
      if (flatten) {
        /* a trailing comment stays with its member */
        int c = k + 1;
        std::string tail;
        while (c < end && trivia(p.t[c]) && p.t[c].s.find('\n') == std::string::npos) {
          tail += p.t[c++].s;
        }
        const std::string d = field(f, is_res);
        const size_t nl = f.attrs.empty() || find(f.attrs, "uniform") ? std::string::npos :
                                                                         d.find('\n');
        out += dedent(pending) + d.substr(0, nl) + tail +
               (nl == std::string::npos ? "" : d.substr(nl));
        pending.clear();
        j = c;
        continue;
      }
      out += field(f, is_res);
      j = k + 1;
    }
    if (flatten) {
      out += methods + dedent(pending);
    }
    else {
      out += "};";
    }
    p.expect(p.next(end), ";");
    return p.next(end) + 1;
  }

  std::string field(const Field &f, bool is_res) const
  {
    if (is_res && hlsl()) {
      if (const Attr *u = find(f.attrs, "uniform")) {
        return "cbuffer " + f.name + "_ubo : register(b" + u->arg + ")\n{\n  " + f.type + " " +
               f.name + ";\n};";
      }
      if (const Attr *s = find(f.attrs, "sampler")) {
        const std::string el = f.type == "usampler2D" ? "uint4" :
                               f.type == "isampler2D" ? "int4" :
                                                        "float4";
        std::string d = "Texture2D<" + el + "> " + f.name + " : register(t" + s->arg + ");";
        const int smp = sampler_index(f.name);
        if (smp >= 0) {
          d += "\nSamplerState " + f.name + "_smp : register(s" + std::to_string(smp) + ");";
        }
        return d;
      }
      fail(0, "resource table member " + f.name + " is neither [[uniform]] nor [[sampler]]");
    }
    std::string d = f.type + " " + f.name;
    if (const Attr *a = find(f.attrs, "attribute")) {
      d += hlsl() ? " : " + upper(f.name) : " [[attribute(" + a->arg + ")]]";
    }
    return d + ";";
  }

  /* static constexpr T NAME = value; at i. */
  int constant(int i)
  {
    int j = i;
    while (p.is(j, "static") || p.is(j, "constexpr") || p.is(j, "const")) {
      j = p.next(j);
    }
    const int semi = p.until(j, {";"});
    out += (hlsl() ? "static const " : "constant ") + trim(rw(j, semi)) + ";";
    return semi + 1;
  }

  /* --- The whole file */

  void translate()
  {
    collect();
    scan();
    const std::vector<Tok> &t = p.t;
    std::vector<int> ns_close; /* the '}' of each open namespace */
    for (int i = 0; i < (int)t.size();) {
      const Tok &k = t[i];
      if (trivia(k)) {
        out += k.s;
        i++;
        continue;
      }
      if (k.kind == Kind::Pre) {
        if (k.s.rfind("#pragma once", 0) != 0 && k.s.rfind("#include", 0) != 0) {
          out += k.s;
        }
        i++;
        continue;
      }
      if (!ns_close.empty() && i == ns_close.back()) {
        ns_close.pop_back();
        i++;
        /* and its "// namespace x" */
        const bool same_line = i < (int)t.size() && t[i].kind == Kind::Space &&
                               t[i].s.find('\n') == std::string::npos;
        const int c = same_line ? i + 1 : i;
        if (c < (int)t.size() && t[c].kind == Kind::Comment) {
          i = c + 1;
        }
        continue;
      }
      if (k.s == "namespace") {
        const int j = p.until(i, {"{"});
        ns_close.push_back(p.close(j));
        i = j + 1;
        continue;
      }
      if (k.s == "PipelineGraphic") {
        Pipeline pl;
        int j = p.next(i);
        pl.name = p.ident(j);
        p.expect(p.next(j), "(");
        int c;
        const auto a = args(p.next(j), c);
        if (a.size() != 2) {
          fail(k.line, "PipelineGraphic takes a vertex and a fragment function");
        }
        auto last_ident = [&](std::pair<int, int> r) {
          std::string s;
          for (int x = r.first; x < r.second; x++) {
            if (t[x].kind == Kind::Ident) {
              s = t[x].s;
            }
          }
          return s;
        };
        pl.vert = last_ident(a[0]);
        pl.frag = last_ident(a[1]);
        pipelines.push_back(pl);
        i = p.next(c) + 1;
        continue;
      }
      if (k.s == "struct") {
        i = structure(i);
        continue;
      }
      if (k.s == "static" || k.s == "constexpr") {
        if (p.is(p.next(i), "constexpr") || k.s == "constexpr") {
          i = constant(i);
          continue;
        }
      }
      std::vector<Attr> attrs;
      const int j = p.attrs(i, attrs);
      std::string stage;
      if (find(attrs, "vertex")) {
        stage = "vertex";
      }
      else if (find(attrs, "fragment")) {
        stage = "fragment";
      }
      i = function(j, stage, false);
    }
    for (const Pipeline &pl : pipelines) {
      entries(pl);
    }
  }

  /* --- Entry points */

  const Func &func(const std::string &name) const
  {
    const auto it = funcs.find(name);
    if (it == funcs.end()) {
      fail(0, "no stage function " + name);
    }
    return it->second;
  }

  const StructInfo &structure_of(const std::string &type) const
  {
    const auto it = structs.find(type);
    if (it == structs.end()) {
      fail(0, "no struct " + type);
    }
    return it->second;
  }

  static const Param *param_with(const Func &f, const char *attr)
  {
    for (const Param &q : f.params) {
      if (find(q.attrs, attr)) {
        return &q;
      }
    }
    return nullptr;
  }

  std::string interp(const Field &f) const
  {
    if (find(f.attrs, "flat")) {
      return hlsl() ? "nointerpolation " : " [[flat]]";
    }
    if (find(f.attrs, "no_perspective")) {
      return hlsl() ? "noperspective " : " [[center_no_perspective]]";
    }
    return "";
  }

  /* MSL: the resource arguments of an entry point and the code that fills the table. */
  void msl_resources(const Func &f, bool fragment, std::string &args, std::string &fill) const
  {
    const Param *srt = param_with(f, "resource_table");
    if (!srt) {
      return;
    }
    fill += "  " + res_name + " " + srt->name + ";\n";
    for (const Field &r : res) {
      if (const Attr *u = find(r.attrs, "uniform")) {
        args += "constant " + r.type + " &" + r.name + " [[buffer(" +
                std::to_string(1 + atoi(u->arg.c_str())) + ")]], ";
        fill += "  " + srt->name + "." + r.name + " = " + r.name + ";\n";
      }
      else if (const Attr *s = find(r.attrs, "sampler"); s && fragment) {
        const std::string el = r.type == "usampler2D" ? "uint" :
                               r.type == "isampler2D" ? "int" :
                                                        "float";
        args += "texture2d<" + el + "> " + r.name + " [[texture(" + s->arg + ")]], ";
        fill += "  " + srt->name + "." + r.name + ".tex = &" + r.name + ";\n";
        const int smp = sampler_index(r.name);
        if (smp >= 0) {
          args += "sampler " + r.name + "_smp [[sampler(" + std::to_string(smp) + ")]], ";
          fill += "  " + srt->name + "." + r.name + ".smp = &" + r.name + "_smp;\n";
        }
      }
    }
  }

  void entries(const Pipeline &pl)
  {
    const Func &v = func(pl.vert), &fr = func(pl.frag);
    const Param *vout = param_with(v, "out");
    if (!vout || !param_with(v, "position")) {
      fail(0, pl.vert + " has no [[out]] or [[position]] parameter");
    }
    const StructInfo &io = structure_of(vout->type);
    const std::string io_name = pl.name + "_io";

    out += "\n/* " + pl.name + ": entry points (shader_tool). */\n";
    out += "struct " + io_name + " {\n";
    out += hlsl() ? "  float4 pos : SV_Position;\n" : "  float4 pos [[position]];\n";
    for (const Field &f : io.fields) {
      out += hlsl() ? "  " + interp(f) + f.type + " " + f.name + " : " + upper(f.name) + ";\n" :
                      "  " + f.type + " " + f.name + interp(f) + ";\n";
    }
    out += "};\n";

    /* vertex */
    std::string args, fill, call;
    if (!hlsl()) {
      msl_resources(v, false, args, fill);
    }
    for (const Param &q : v.params) {
      std::string a;
      if (find(q.attrs, "resource_table")) {
        if (hlsl()) {
          continue;
        }
        a = q.name;
      }
      else if (find(q.attrs, "vertex_id") || find(q.attrs, "instance_id")) {
        const bool vid = find(q.attrs, "vertex_id") != nullptr;
        const char *sem = hlsl() ? (vid ? " : SV_VertexID, " : " : SV_InstanceID, ") :
                                   (vid ? " [[vertex_id]], " : " [[instance_id]], ");
        args += "uint " + q.name + sem;
        a = hlsl() ? "(" + q.type + ")" + q.name : q.type + "(" + q.name + ")";
      }
      else if (find(q.attrs, "in")) {
        args += q.type + " " + q.name + (hlsl() ? ", " : " [[stage_in]], ");
        a = q.name;
      }
      else if (find(q.attrs, "out") || find(q.attrs, "position")) {
        fill += "  " + q.type + " " + q.name + ";\n";
        a = q.name;
      }
      else {
        fail(0, pl.vert + ": unsupported parameter " + q.name);
      }
      call += (call.empty() ? "" : ", ") + a;
    }
    if (args.size() >= 2) {
      args.resize(args.size() - 2);
    }
    const Param *pos = param_with(v, "position");
    out += std::string(hlsl() ? "" : "vertex ") + io_name + " " + pl.name + "_vert(" + args +
           ")\n{\n" + fill + "  " + v.name + "(" + call + ");\n  " + io_name + " io;\n  io.pos = " +
           pos->name + ";\n";
    for (const Field &f : io.fields) {
      out += "  io." + f.name + " = " + vout->name + "." + f.name + ";\n";
    }
    out += "  return io;\n}\n";

    /* fragment */
    const Param *fout = param_with(fr, "out");
    if (!fout) {
      fail(0, pl.frag + " has no [[out]] parameter");
    }
    const StructInfo &fo = structure_of(fout->type);
    const std::string fo_name = pl.name + "_frag_out";
    out += "struct " + fo_name + " {\n";
    for (const Field &f : fo.fields) {
      const Attr *c = find(f.attrs, "frag_color");
      if (!c) {
        fail(0, fout->type + "." + f.name + " is not a [[frag_color]]");
      }
      out += "  " + f.type + " " + f.name +
             (hlsl() ? " : SV_Target" + c->arg : " [[color(" + c->arg + ")]]") + ";\n";
    }
    out += "};\n";
    args.clear();
    fill.clear();
    call.clear();
    if (!hlsl()) {
      msl_resources(fr, true, args, fill);
    }
    args += io_name + " io" + (hlsl() ? "" : " [[stage_in]]");
    for (const Param &q : fr.params) {
      std::string a;
      if (find(q.attrs, "resource_table")) {
        if (hlsl()) {
          continue;
        }
        a = q.name;
      }
      else if (find(q.attrs, "frag_coord")) {
        a = "io.pos";
      }
      else if (find(q.attrs, "in")) {
        if (q.type != vout->type) {
          fail(0, pl.frag + " reads " + q.type + ", " + pl.vert + " writes " + vout->type);
        }
        fill += "  " + q.type + " " + q.name + ";\n";
        for (const Field &f : io.fields) {
          fill += "  " + q.name + "." + f.name + " = io." + f.name + ";\n";
        }
        a = q.name;
      }
      else if (find(q.attrs, "out")) {
        fill += "  " + q.type + " " + q.name + ";\n";
        a = q.name;
      }
      else {
        fail(0, pl.frag + ": unsupported parameter " + q.name);
      }
      call += (call.empty() ? "" : ", ") + a;
    }
    out += std::string(hlsl() ? "" : "fragment ") + fo_name + " " + pl.name + "_frag(" + args +
           ")\n{\n" + fill + "  " + fr.name + "(" + call + ");\n  " + fo_name + " r;\n";
    for (const Field &f : fo.fields) {
      out += "  r." + f.name + " = " + fout->name + "." + f.name + ";\n";
    }
    out += "  return r;\n}\n";
  }
};

/** \} */

std::string embed(const std::string &name, const std::string &text)
{
  std::string s = "/* Generated by gpu/shader_tool. Do not edit. */\nstatic const char " + name +
                  "[] = {\n ";
  char buf[8];
  for (size_t i = 0; i < text.size(); i++) {
    snprintf(buf, sizeof(buf), " 0x%02x,", (unsigned char)text[i]);
    s += buf;
    if (i % 16 == 15) {
      s += "\n ";
    }
  }
  return s + " 0x00\n};\n";
}

}  // namespace

int main(int argc, char **argv)
{
  Lang lang = Lang::Msl;
  bool have_lang = false;
  std::string prelude, embed_name, out_path, src_path;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    if (a == "--msl" || a == "--hlsl") {
      lang = a == "--msl" ? Lang::Msl : Lang::Hlsl;
      have_lang = true;
    }
    else if (a == "--prelude" && i + 1 < argc) {
      prelude = argv[++i];
    }
    else if (a == "--embed" && i + 1 < argc) {
      embed_name = argv[++i];
    }
    else if (a == "-o" && i + 1 < argc) {
      out_path = argv[++i];
    }
    else if (src_path.empty() && a[0] != '-') {
      src_path = a;
    }
    else {
      src_path.clear();
      break;
    }
  }
  if (!have_lang || out_path.empty() || src_path.empty()) {
    fprintf(stderr,
            "usage: shader_tool --msl|--hlsl [--prelude FILE] [--embed NAME] -o OUT SOURCE\n");
    return 2;
  }
  g_path = src_path;
  Translator tr;
  tr.lang = lang;
  tr.p.t = lex(read_file(src_path));
  tr.translate();
  std::string text = (prelude.empty() ? "" : read_file(prelude) + "\n") + tr.out;
  if (!embed_name.empty()) {
    text = embed(embed_name, text);
  }
  return write_file(out_path, text) ? 0 : 1;
}
