// vise-skate: a small JSON reader for plugins\skate\rails\custom.json (2026-12-08, PORT.md section 24).
// Values: null, bool, number, string (\" \\ \/ \b \f \n \r \t and \uXXXX below 0x80 kept, others -> '?'), array,
// object. Comments are not JSON, but lines starting with // are skipped as whitespace (hand-edited files).
// Errors carry the byte offset and line. No natives, no allocation beyond the value tree.
#pragma once

#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace mini_json {

struct Value {
    enum Kind { Null, Bool, Number, String, Array, Object } kind = Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Value> arr;
    std::vector<std::pair<std::string, Value>> obj;  // file order kept

    const Value* get(const char* key) const {
        if (kind != Object) return nullptr;
        for (const auto& kv : obj)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
    double num_or(const char* key, double def) const {
        const Value* v = get(key);
        return v && v->kind == Number ? v->num : def;
    }
    bool bool_or(const char* key, bool def) const {
        const Value* v = get(key);
        return v && v->kind == Bool ? v->b : def;
    }
    std::string str_or(const char* key, const char* def) const {
        const Value* v = get(key);
        return v && v->kind == String ? v->str : std::string(def);
    }
};

class Parser {
public:
    explicit Parser(const std::string& text) : s_(text) {}

    bool parse(Value& out, std::string& err) {
        pos_ = 0;
        if (!value(out, 0)) {
            err = err_;
            return false;
        }
        ws();
        if (pos_ != s_.size()) {
            fail("trailing characters after the top-level value");
            err = err_;
            return false;
        }
        return true;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;
    std::string err_;

    bool fail(const char* what) {
        int line = 1;
        for (size_t i = 0; i < pos_ && i < s_.size(); ++i)
            if (s_[i] == '\n') ++line;
        err_ = std::string(what) + " at line " + std::to_string(line) + " (byte " + std::to_string(pos_) + ")";
        return false;
    }
    void ws() {
        for (;;) {
            while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n'))
                ++pos_;
            if (pos_ + 1 < s_.size() && s_[pos_] == '/' && s_[pos_ + 1] == '/') {
                while (pos_ < s_.size() && s_[pos_] != '\n') ++pos_;
                continue;
            }
            if (pos_ + 2 < s_.size() && static_cast<unsigned char>(s_[pos_]) == 0xEF &&
                static_cast<unsigned char>(s_[pos_ + 1]) == 0xBB && static_cast<unsigned char>(s_[pos_ + 2]) == 0xBF) {
                pos_ += 3;  // UTF-8 BOM
                continue;
            }
            return;
        }
    }
    bool lit(const char* w) {
        size_t n = 0;
        while (w[n]) ++n;
        if (s_.compare(pos_, n, w) != 0) return false;
        pos_ += n;
        return true;
    }
    bool string(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return fail("expected a string");
        ++pos_;
        while (pos_ < s_.size() && s_[pos_] != '"') {
            char c = s_[pos_++];
            if (c == '\\') {
                if (pos_ >= s_.size()) return fail("bad escape");
                const char e = s_[pos_++];
                switch (e) {
                    case '"': c = '"'; break;
                    case '\\': c = '\\'; break;
                    case '/': c = '/'; break;
                    case 'b': c = '\b'; break;
                    case 'f': c = '\f'; break;
                    case 'n': c = '\n'; break;
                    case 'r': c = '\r'; break;
                    case 't': c = '\t'; break;
                    case 'u': {
                        if (pos_ + 4 > s_.size()) return fail("bad \\u escape");
                        const long cp = std::strtol(s_.substr(pos_, 4).c_str(), nullptr, 16);
                        pos_ += 4;
                        c = cp > 0 && cp < 0x80 ? static_cast<char>(cp) : '?';
                        break;
                    }
                    default: return fail("bad escape");
                }
            }
            out.push_back(c);
        }
        if (pos_ >= s_.size()) return fail("unterminated string");
        ++pos_;
        return true;
    }
    bool value(Value& v, int depth) {
        if (depth > 32) return fail("nesting too deep");
        ws();
        if (pos_ >= s_.size()) return fail("unexpected end");
        const char c = s_[pos_];
        if (c == '{') {
            ++pos_;
            v.kind = Value::Object;
            ws();
            if (pos_ < s_.size() && s_[pos_] == '}') return ++pos_, true;
            for (;;) {
                ws();
                std::string key;
                if (!string(key)) return false;
                ws();
                if (pos_ >= s_.size() || s_[pos_] != ':') return fail("expected ':'");
                ++pos_;
                Value item;
                if (!value(item, depth + 1)) return false;
                v.obj.emplace_back(std::move(key), std::move(item));
                ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    ws();
                    if (pos_ < s_.size() && s_[pos_] == '}') return ++pos_, true;  // tolerate a trailing comma
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == '}') return ++pos_, true;
                return fail("expected ',' or '}'");
            }
        }
        if (c == '[') {
            ++pos_;
            v.kind = Value::Array;
            ws();
            if (pos_ < s_.size() && s_[pos_] == ']') return ++pos_, true;
            for (;;) {
                Value item;
                if (!value(item, depth + 1)) return false;
                v.arr.push_back(std::move(item));
                ws();
                if (pos_ < s_.size() && s_[pos_] == ',') {
                    ++pos_;
                    ws();
                    if (pos_ < s_.size() && s_[pos_] == ']') return ++pos_, true;
                    continue;
                }
                if (pos_ < s_.size() && s_[pos_] == ']') return ++pos_, true;
                return fail("expected ',' or ']'");
            }
        }
        if (c == '"') {
            v.kind = Value::String;
            return string(v.str);
        }
        if (lit("true")) return v.kind = Value::Bool, v.b = true, true;
        if (lit("false")) return v.kind = Value::Bool, v.b = false, true;
        if (lit("null")) return v.kind = Value::Null, true;
        const char* b = s_.c_str() + pos_;
        char* e = nullptr;
        const double d = std::strtod(b, &e);
        if (e == b) return fail("unexpected character");
        pos_ += static_cast<size_t>(e - b);
        v.kind = Value::Number;
        v.num = d;
        return true;
    }
};

}  // namespace mini_json
