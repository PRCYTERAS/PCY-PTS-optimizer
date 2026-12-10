#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace pcycompiler {

namespace {

struct Token {
    std::string text;
    std::size_t offset = 0;
};

enum class ScalarType { Void, I8, U8, I16, U16, I32, U32, I64, U64, Bool };

static unsigned type_width(ScalarType type) {
    switch (type) {
    case ScalarType::Void: return 0;
    case ScalarType::I8:
    case ScalarType::U8: return 8;
    case ScalarType::I16:
    case ScalarType::U16: return 16;
    case ScalarType::I32:
    case ScalarType::U32:
    case ScalarType::Bool: return 32;
    case ScalarType::I64:
    case ScalarType::U64: return 64;
    }
    return 32;
}

static bool is_unsigned_type(ScalarType type) {
    return type == ScalarType::U8 || type == ScalarType::U16 ||
        type == ScalarType::U32 || type == ScalarType::U64 ||
        type == ScalarType::Bool;
}

static ScalarType promote_type(ScalarType type) {
    if (type == ScalarType::Void)
        return type;
    if (type == ScalarType::Bool)
        return ScalarType::I32;
    return type_width(type) < 32 ? ScalarType::I32 : type;
}

static ScalarType common_type(ScalarType left, ScalarType right) {
    left = promote_type(left);
    right = promote_type(right);
    const unsigned width = std::max(type_width(left), type_width(right));
    const bool use_unsigned = (type_width(left) == width && is_unsigned_type(left)) ||
        (type_width(right) == width && is_unsigned_type(right));
    if (width == 64)
        return use_unsigned ? ScalarType::U64 : ScalarType::I64;
    return use_unsigned ? ScalarType::U32 : ScalarType::I32;
}

static bool is_identifier_start(unsigned char c) {
    return std::isalpha(c) || c == '_';
}

static bool is_identifier_part(unsigned char c) {
    return std::isalnum(c) || c == '_';
}

static std::vector<Token> lex(const std::string& source, std::string& error) {
    std::vector<Token> tokens;
    for (std::size_t i = 0; i < source.size();) {
        const unsigned char c = static_cast<unsigned char>(source[i]);
        if (std::isspace(c)) {
            ++i;
            continue;
        }
        if (source[i] == '#' && (i == 0 || source[i - 1] == '\n')) {
            while (i < source.size() && source[i] != '\n')
                ++i;
            continue;
        }
        if (source.compare(i, 2, "//") == 0) {
            i = source.find('\n', i);
            if (i == std::string::npos)
                break;
            continue;
        }
        if (source.compare(i, 2, "/*") == 0) {
            const std::size_t end = source.find("*/", i + 2);
            if (end == std::string::npos) {
                error = "unterminated block comment";
                return {};
            }
            i = end + 2;
            continue;
        }
        if (is_identifier_start(c)) {
            const std::size_t start = i++;
            while (i < source.size() &&
                   is_identifier_part(static_cast<unsigned char>(source[i])))
                ++i;
            tokens.push_back({source.substr(start, i - start), start});
            continue;
        }
        if (std::isdigit(c)) {
            const std::size_t start = i++;
            while (i < source.size() &&
                   (std::isalnum(static_cast<unsigned char>(source[i])) ||
                    source[i] == '.'))
                ++i;
            tokens.push_back({source.substr(start, i - start), start});
            continue;
        }
        if (source[i] == '"') {
            error = "string literals are not supported by this compiler stage";
            return {};
        }
        if (source[i] == '\'') {
            const std::size_t start = i++;
            if (i >= source.size() || source[i] == '\'' || source[i] == '\n') {
                error = "empty or unterminated character literal at source offset " +
                    std::to_string(start);
                return {};
            }
            unsigned value = 0;
            if (source[i] == '\\') {
                if (++i >= source.size()) {
                    error = "unterminated character escape";
                    return {};
                }
                const char escape = source[i++];
                switch (escape) {
                case '\'': value = '\''; break;
                case '"': value = '"'; break;
                case '\\': value = '\\'; break;
                case 'a': value = '\a'; break;
                case 'b': value = '\b'; break;
                case 'f': value = '\f'; break;
                case 'n': value = '\n'; break;
                case 'r': value = '\r'; break;
                case 't': value = '\t'; break;
                case 'v': value = '\v'; break;
                case '0': value = 0; break;
                case 'x': {
                    unsigned digits = 0;
                    value = 0;
                    while (i < source.size() && digits < 2 &&
                           std::isxdigit(static_cast<unsigned char>(source[i]))) {
                        const unsigned char digit =
                            static_cast<unsigned char>(source[i++]);
                        value = value * 16 + (std::isdigit(digit)
                            ? digit - '0'
                            : static_cast<unsigned>(std::tolower(digit) - 'a' + 10));
                        ++digits;
                    }
                    if (digits == 0) {
                        error = "hex character escape requires at least one digit";
                        return {};
                    }
                    break;
                }
                default:
                    if (escape >= '1' && escape <= '7') {
                        value = static_cast<unsigned>(escape - '0');
                        unsigned digits = 1;
                        while (i < source.size() && digits < 3 &&
                               source[i] >= '0' && source[i] <= '7') {
                            value = value * 8 + static_cast<unsigned>(source[i++] - '0');
                            ++digits;
                        }
                    } else {
                        error = "unsupported character escape at source offset " +
                            std::to_string(start);
                        return {};
                    }
                }
            } else {
                value = static_cast<unsigned char>(source[i++]);
            }
            if (i >= source.size() || source[i] != '\'') {
                error = "multi-character literals are not supported at source offset " +
                    std::to_string(start);
                return {};
            }
            ++i;
            tokens.push_back({std::to_string(value), start});
            continue;
        }
        static const std::vector<std::string> operators = {
            "<<=", ">>=", "...", "==", "!=", "<=", ">=", "++", "--",
            "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "&&", "||",
            "<<", ">>", "->"
        };
        bool matched = false;
        for (const std::string& op : operators) {
            if (source.compare(i, op.size(), op) == 0) {
                tokens.push_back({op, i});
                i += op.size();
                matched = true;
                break;
            }
        }
        if (matched)
            continue;
        if (std::string("(){}[];,:?+-*/%<>=!&|^~.").find(source[i]) != std::string::npos) {
            tokens.push_back({source.substr(i, 1), i});
            ++i;
            continue;
        }
        error = "unsupported character at source offset " + std::to_string(i);
        return {};
    }
    tokens.push_back({"<eof>", source.size()});
    return tokens;
}

struct Expr {
    enum class Kind {
        Number, Variable, Index, Address, Dereference, Call, Unary, Binary,
        Assign, Conditional, Cast, Comma
    };
    Kind kind = Kind::Number;
    std::uint64_t number = 0;
    int slot = -1;
    ScalarType type = ScalarType::I32;
    bool is_pointer = false;
    std::unique_ptr<Expr> index;
    std::string op;
    std::string name;
    std::vector<std::unique_ptr<Expr>> arguments;
    std::unique_ptr<Expr> left;
    std::unique_ptr<Expr> right;
    std::unique_ptr<Expr> third;
};

struct Stmt {
    enum class Kind {
        Block, Declaration, Expression, Return, If, While, DoWhile, For,
        Switch, Case, Break, Continue, Empty
    };
    Kind kind = Kind::Empty;
    int slot = -1;
    ScalarType type = ScalarType::I32;
    bool is_pointer = false;
    std::uint32_t array_length = 0;
    std::int64_t case_value = 0;
    bool is_default_case = false;
    std::unique_ptr<Expr> expression;
    std::unique_ptr<Expr> condition;
    std::unique_ptr<Expr> step;
    std::unique_ptr<Stmt> initializer;
    std::unique_ptr<Stmt> body;
    std::unique_ptr<Stmt> alternative;
    std::vector<std::unique_ptr<Stmt>> statements;
    std::vector<std::unique_ptr<Expr>> array_initializers;
};

struct FunctionSignature {
    ScalarType result = ScalarType::I32;
    std::vector<ScalarType> parameters;
    std::vector<bool> parameter_pointers;
};

struct Function {
    std::string name;
    ScalarType result = ScalarType::I32;
    std::vector<int> parameter_slots;
    std::vector<ScalarType> parameter_types;
    std::vector<bool> parameter_pointers;
    std::unique_ptr<Stmt> body;
    int frame_size = 0;
    std::vector<int> slot_offsets;
    std::vector<ScalarType> slot_types;
    std::vector<bool> slot_pointers;
};

class Parser {
public:
    Parser(const std::vector<Token>& tokens, std::string& error)
        : tokens_(tokens), error_(error) {}

    std::vector<Function> parse_program() {
        std::vector<Function> functions;
        std::unordered_map<std::string, bool> definitions;
        while (!peek("<eof>") && error_.empty()) {
            bool ignored_const = false;
            ScalarType result = ScalarType::I32;
            if (!parse_scalar_type(result, ignored_const))
                break;
            if (current().text.empty() ||
                !is_identifier_start(static_cast<unsigned char>(current().text[0]))) {
                fail("expected function name");
                break;
            }
            const std::string name = current().text;
            ++position_;
            if (!expect("("))
                break;

            FunctionSignature signature;
            signature.result = result;
            std::vector<std::string> parameter_names;
            if (!match(")")) {
                if (peek("void") && position_ + 1 < tokens_.size() &&
                    tokens_[position_ + 1].text == ")") {
                    position_ += 2;
                } else {
                    do {
                        bool parameter_const = false;
                        ScalarType parameter_type = ScalarType::I32;
                        if (!parse_scalar_type(parameter_type, parameter_const))
                            break;
                        const bool parameter_pointer = match("*");
                        if (match("*")) {
                            fail("pointer-to-pointer parameters are not supported yet");
                            break;
                        }
                        std::string parameter_name;
                        if (!peek(",") && !peek(")")) {
                            parameter_name = current().text;
                            if (parameter_name.empty() ||
                                !is_identifier_start(static_cast<unsigned char>(
                                    parameter_name[0]))) {
                                fail("expected parameter name");
                                break;
                            }
                            ++position_;
                        }
                        signature.parameters.push_back(parameter_type);
                        signature.parameter_pointers.push_back(parameter_pointer);
                        parameter_names.push_back(parameter_name);
                    } while (match(","));
                    if (!expect(")"))
                        break;
                }
            }
            const auto prior = signatures_.find(name);
            if (prior != signatures_.end() &&
                (prior->second.result != signature.result ||
                 prior->second.parameters != signature.parameters ||
                 prior->second.parameter_pointers != signature.parameter_pointers)) {
                fail("conflicting declaration for function '" + name + "'");
                break;
            }
            signatures_[name] = signature;
            if (match(";"))
                continue;
            if (!peek("{")) {
                fail("expected function body or ';' after declaration");
                break;
            }
            if (definitions[name]) {
                fail("duplicate function definition '" + name + "'");
                break;
            }
            definitions[name] = true;
            if (parameter_names.size() != signature.parameters.size()) {
                fail("invalid function parameter list");
                break;
            }

            reset_function_state(result);
            scopes_.emplace_back();
            Function function;
            function.name = name;
            function.result = result;
            bool valid_parameters = true;
            for (std::size_t i = 0; i < signature.parameters.size(); ++i) {
                if (parameter_names[i].empty()) {
                    fail("function definitions require parameter names");
                    valid_parameters = false;
                    break;
                }
                const std::string& parameter_name = parameter_names[i];
                if (scopes_.back().count(parameter_name)) {
                    fail("duplicate parameter name '" + parameter_name + "'");
                    valid_parameters = false;
                    break;
                }
                const int slot = next_slot_++;
                next_stack_offset_ = (next_stack_offset_ + 7) & ~7;
                next_stack_offset_ += 8;
                slot_offsets_.push_back(next_stack_offset_);
                slot_types_.push_back(signature.parameters[i]);
                slot_pointers_.push_back(signature.parameter_pointers[i]);
                const_slots_.push_back(false);
                array_lengths_.push_back(0);
                scopes_.back()[parameter_name] = slot;
                function.parameter_slots.push_back(slot);
                function.parameter_types.push_back(signature.parameters[i]);
                function.parameter_pointers.push_back(
                    signature.parameter_pointers[i]);
            }
            if (!valid_parameters)
                break;
            function.body = parse_block();
            if (!function.body)
                break;
            scopes_.pop_back();
            function.frame_size = next_stack_offset_;
            function.slot_offsets = slot_offsets_;
            function.slot_types = slot_types_;
            function.slot_pointers = slot_pointers_;
            functions.push_back(std::move(function));
        }

        const auto main = std::find_if(functions.begin(), functions.end(),
            [](const Function& function) { return function.name == "main"; });
        if (error_.empty() && main == functions.end())
            fail("program must define int main()");
        if (error_.empty() && main != functions.end() &&
            (main->result != ScalarType::I32 || !main->parameter_types.empty()))
            fail("entry point must be int main() or int main(void)");
        for (const auto& entry : signatures_) {
            if (error_.empty() && !definitions[entry.first])
                fail("function '" + entry.first + "' is declared but not defined");
        }
        return functions;
    }

private:
    const std::vector<Token>& tokens_;
    std::string& error_;
    std::size_t position_ = 0;
    int next_stack_offset_ = 0;
    int next_slot_ = 0;
    unsigned loop_depth_ = 0;
    unsigned switch_depth_ = 0;
    ScalarType current_return_type_ = ScalarType::I32;
    std::vector<std::unordered_set<std::int64_t>> switch_case_values_;
    std::vector<bool> switch_has_default_;
    std::unordered_map<std::string, FunctionSignature> signatures_;
    std::vector<bool> const_slots_;
    std::vector<int> slot_offsets_;
    std::vector<ScalarType> slot_types_;
    std::vector<bool> slot_pointers_;
    std::vector<std::uint32_t> array_lengths_;
    std::vector<std::unordered_map<std::string, int>> scopes_;

    const Token& current() const {
        return tokens_[std::min(position_, tokens_.size() - 1)];
    }

    bool peek(const std::string& text) const {
        return current().text == text;
    }

    void reset_function_state(ScalarType return_type) {
        next_stack_offset_ = 0;
        next_slot_ = 0;
        loop_depth_ = 0;
        switch_depth_ = 0;
        switch_case_values_.clear();
        switch_has_default_.clear();
        current_return_type_ = return_type;
        const_slots_.clear();
        slot_offsets_.clear();
        slot_types_.clear();
        slot_pointers_.clear();
        array_lengths_.clear();
        scopes_.clear();
    }

    bool match(const std::string& text) {
        if (!peek(text))
            return false;
        ++position_;
        return true;
    }

    bool expect(const std::string& text) {
        if (match(text))
            return true;
        fail("expected '" + text + "' near '" + current().text + "'");
        return false;
    }

    void fail(const std::string& message) {
        if (error_.empty())
            error_ = message + " at source offset " + std::to_string(current().offset);
    }

    bool is_type_start() const {
        return peek("int") || peek("const") || peek("volatile") ||
            peek("signed") || peek("unsigned") || peek("short") ||
            peek("long") || peek("char") || peek("bool") || peek("_Bool") ||
            peek("float") || peek("double") || peek("void");
    }

    std::unique_ptr<Stmt> parse_block() {
        if (!expect("{"))
            return {};
        scopes_.emplace_back();
        auto block = std::make_unique<Stmt>();
        block->kind = Stmt::Kind::Block;
        while (!peek("}") && !peek("<eof>") && error_.empty()) {
            auto statement = parse_statement();
            if (!statement)
                break;
            block->statements.push_back(std::move(statement));
        }
        if (!expect("}"))
            return {};
        scopes_.pop_back();
        return block;
    }

    std::unique_ptr<Stmt> parse_statement() {
        if (peek("{"))
            return parse_block();
        if (match(";"))
            return std::make_unique<Stmt>();
        if (is_type_start())
            return parse_declaration(true);
        if (match("return")) {
            auto statement = std::make_unique<Stmt>();
            statement->kind = Stmt::Kind::Return;
            if (peek(";")) {
                if (current_return_type_ != ScalarType::Void) {
                    fail("non-void function must return a value");
                    return {};
                }
            } else {
                if (current_return_type_ == ScalarType::Void) {
                    fail("void function cannot return a value");
                    return {};
                }
                statement->expression = parse_expression();
            }
            if (!expect(";"))
                return {};
            return statement;
        }
        if (match("break") || match("continue")) {
            const std::string keyword = tokens_[position_ - 1].text;
            if (keyword == "break" && loop_depth_ == 0 && switch_depth_ == 0) {
                fail("break statement is not inside a loop or switch");
                return {};
            }
            if (keyword == "continue" && loop_depth_ == 0) {
                fail(keyword + " statement is not inside a loop");
                return {};
            }
            auto statement = std::make_unique<Stmt>();
            statement->kind = keyword == "break"
                ? Stmt::Kind::Break : Stmt::Kind::Continue;
            if (!expect(";"))
                return {};
            return statement;
        }
        if (match("switch")) {
            auto statement = std::make_unique<Stmt>();
            statement->kind = Stmt::Kind::Switch;
            if (!expect("("))
                return {};
            statement->condition = parse_expression();
            if (!statement->condition || !expect(")"))
                return {};
            ++switch_depth_;
            switch_case_values_.emplace_back();
            switch_has_default_.push_back(false);
            statement->body = parse_statement();
            switch_case_values_.pop_back();
            switch_has_default_.pop_back();
            --switch_depth_;
            return statement->body ? std::move(statement) : nullptr;
        }
        if (match("case") || match("default")) {
            const bool is_default = tokens_[position_ - 1].text == "default";
            if (switch_depth_ == 0) {
                fail("case label is not inside a switch");
                return {};
            }
            auto statement = std::make_unique<Stmt>();
            statement->kind = Stmt::Kind::Case;
            statement->is_default_case = is_default;
            if (is_default) {
                if (switch_has_default_.back()) {
                    fail("duplicate default label in switch");
                    return {};
                }
                switch_has_default_.back() = true;
            }
            if (!is_default) {
                bool negative = match("-");
                if (current().text.empty() ||
                    !std::isdigit(static_cast<unsigned char>(current().text[0]))) {
                    fail("case label must be an integer constant");
                    return {};
                }
                try {
                    const std::uint64_t value = std::stoull(current().text, nullptr, 0);
                    if (value > static_cast<std::uint64_t>(INT64_MAX)) {
                        fail("case label is outside supported range");
                        return {};
                    }
                    statement->case_value = negative
                        ? -static_cast<std::int64_t>(value)
                        : static_cast<std::int64_t>(value);
                    if (!switch_case_values_.back().insert(statement->case_value).second) {
                        fail("duplicate case label in switch");
                        return {};
                    }
                } catch (...) {
                    fail("invalid case label");
                    return {};
                }
                ++position_;
            }
            if (!expect(":"))
                return {};
            statement->body = parse_statement();
            return statement->body ? std::move(statement) : nullptr;
        }
        if (match("if")) {
            auto statement = std::make_unique<Stmt>();
            statement->kind = Stmt::Kind::If;
            if (!expect("("))
                return {};
            statement->condition = parse_expression();
            if (!statement->condition || !expect(")"))
                return {};
            statement->body = parse_statement();
            if (!statement->body)
                return {};
            if (match("else")) {
                statement->alternative = parse_statement();
                if (!statement->alternative)
                    return {};
            }
            return statement;
        }
        if (match("while")) {
            auto statement = std::make_unique<Stmt>();
            statement->kind = Stmt::Kind::While;
            if (!expect("("))
                return {};
            statement->condition = parse_expression();
            if (!statement->condition || !expect(")"))
                return {};
            ++loop_depth_;
            statement->body = parse_statement();
            --loop_depth_;
            return statement->body ? std::move(statement) : nullptr;
        }
        if (match("do")) {
            auto statement = std::make_unique<Stmt>();
            statement->kind = Stmt::Kind::DoWhile;
            ++loop_depth_;
            statement->body = parse_statement();
            --loop_depth_;
            if (!statement->body || !expect("while") || !expect("("))
                return {};
            statement->condition = parse_expression();
            if (!statement->condition || !expect(")") || !expect(";"))
                return {};
            return statement;
        }
        if (match("for"))
            return parse_for();
        auto statement = std::make_unique<Stmt>();
        statement->kind = Stmt::Kind::Expression;
        statement->expression = parse_expression();
        if (!statement->expression || !expect(";"))
            return {};
        return statement;
    }

    std::unique_ptr<Stmt> parse_declaration(bool consume_semicolon) {
        bool is_const = false;
        ScalarType type = ScalarType::I32;
        if (!parse_scalar_type(type, is_const))
            return {};
        if (type == ScalarType::Void) {
            fail("void variables are not supported");
            return {};
        }
        std::vector<std::unique_ptr<Stmt>> declarations;
        do {
            bool is_pointer = match("*");
            if (match("*")) {
                fail("pointer-to-pointer declarations are not supported yet");
                return {};
            }
            if (current().text.empty() ||
                !is_identifier_start(static_cast<unsigned char>(current().text[0]))) {
                fail("expected variable name");
                return {};
            }
            const std::string name = current().text;
            ++position_;
            if (scopes_.empty())
                scopes_.emplace_back();
            if (scopes_.back().count(name)) {
                fail("duplicate variable declaration '" + name + "'");
                return {};
            }
            std::uint32_t array_length = 0;
            if (match("[")) {
                if (current().text.empty() ||
                    !std::isdigit(static_cast<unsigned char>(current().text[0]))) {
                    fail("local array bound must be an integer constant");
                    return {};
                }
                try {
                    const unsigned long long parsed = std::stoull(current().text, nullptr, 0);
                    if (parsed == 0 || parsed > 1048576) {
                        fail("local array bound is outside supported range");
                        return {};
                    }
                    array_length = static_cast<std::uint32_t>(parsed);
                } catch (...) {
                    fail("invalid local array bound");
                    return {};
                }
                ++position_;
                if (!expect("]"))
                    return {};
            }
            if (is_pointer && array_length != 0) {
                fail("arrays of pointers are not supported yet");
                return {};
            }
            const std::uint32_t element_size = is_pointer ? 8 : type_width(type) / 8;
            const std::uint64_t allocation =
                array_length ? static_cast<std::uint64_t>(array_length) * element_size : 8;
            if (allocation > 8 * 1024 * 1024 ||
                next_stack_offset_ > 64 * 1024 * 1024 - allocation) {
                fail("local stack allocation exceeds compiler limit");
                return {};
            }
            next_stack_offset_ += static_cast<int>(allocation);
            if (!array_length)
                next_stack_offset_ = (next_stack_offset_ + 7) & ~7;
            const int slot = next_slot_++;
            const_slots_.push_back(is_const);
            slot_offsets_.push_back(next_stack_offset_);
            slot_types_.push_back(type);
            slot_pointers_.push_back(is_pointer);
            array_lengths_.push_back(array_length);
            scopes_.back()[name] = slot;
            auto declaration = std::make_unique<Stmt>();
            declaration->kind = Stmt::Kind::Declaration;
            declaration->slot = slot;
            declaration->type = type;
            declaration->is_pointer = is_pointer;
            declaration->array_length = array_length;
            if (!array_length && match("=")) {
                declaration->expression = parse_expression(2);
                if (!declaration->expression)
                    return {};
            } else if (array_length && match("=")) {
                if (!expect("{"))
                    return {};
                if (!peek("}")) {
                    do {
                        auto initializer = parse_expression(2);
                        if (!initializer)
                            return {};
                        declaration->array_initializers.push_back(
                            std::move(initializer));
                    } while (match(",") && !peek("}"));
                }
                if (!expect("}"))
                    return {};
                if (declaration->array_initializers.size() > array_length) {
                    fail("too many initializers for local array");
                    return {};
                }
            } else if (is_const) {
                fail("const local variables require an initializer");
                return {};
            }
            declarations.push_back(std::move(declaration));
        } while (match(","));
        if (consume_semicolon && !expect(";"))
            return {};
        if (declarations.size() == 1)
            return std::move(declarations.front());
        auto list = std::make_unique<Stmt>();
        list->kind = Stmt::Kind::Block;
        list->statements = std::move(declarations);
        return list;
    }

    bool parse_scalar_type(ScalarType& type, bool& is_const) {
        bool is_unsigned = false;
        bool is_signed = false;
        unsigned short_count = 0;
        unsigned long_count = 0;
        std::string base;
        while (true) {
            if (match("const")) {
                is_const = true;
            } else if (match("volatile")) {
            } else if (match("unsigned")) {
                is_unsigned = true;
            } else if (match("signed")) {
                is_signed = true;
            } else if (match("short")) {
                ++short_count;
            } else if (match("long")) {
                ++long_count;
            } else if (match("int")) {
                if (!base.empty()) {
                    fail("invalid combination in integer type");
                    return false;
                }
                base = "int";
            } else if (match("char")) {
                if (!base.empty()) {
                    fail("invalid combination in character type");
                    return false;
                }
                base = "char";
            } else if (match("bool") || match("_Bool")) {
                if (!base.empty()) {
                    fail("invalid combination in bool type");
                    return false;
                }
                base = "bool";
            } else if (match("void")) {
                if (!base.empty()) {
                    fail("invalid combination in void type");
                    return false;
                }
                base = "void";
            } else if (peek("float") || peek("double")) {
                fail("floating-point types are not supported by this compiler stage");
                return false;
            } else {
                break;
            }
        }

        if (is_signed && is_unsigned) {
            fail("a type cannot be both signed and unsigned");
            return false;
        }
        if (base.empty() && short_count == 0 && long_count == 0 &&
            !is_signed && !is_unsigned) {
            fail("expected a supported scalar type");
            return false;
        }
        if (base == "bool") {
            if (short_count || long_count || is_signed || is_unsigned) {
                fail("invalid bool type modifiers");
                return false;
            }
            type = ScalarType::Bool;
            return true;
        }
        if (base == "void") {
            if (short_count || long_count || is_signed || is_unsigned) {
                fail("invalid void type modifiers");
                return false;
            }
            type = ScalarType::Void;
            return true;
        }
        if (base == "char") {
            if (short_count || long_count) {
                fail("invalid char type modifiers");
                return false;
            }
            type = is_unsigned ? ScalarType::U8 : ScalarType::I8;
            return true;
        }
        if (!base.empty() && base != "int") {
            fail("unsupported scalar type");
            return false;
        }
        if (short_count > 1 || long_count > 2 || (short_count && long_count)) {
            fail("invalid short/long integer type");
            return false;
        }
        if (short_count)
            type = is_unsigned ? ScalarType::U16 : ScalarType::I16;
        else if (long_count > 1)
            type = is_unsigned ? ScalarType::U64 : ScalarType::I64;
        else
            type = is_unsigned ? ScalarType::U32 : ScalarType::I32;
        return true;
    }

    std::unique_ptr<Stmt> parse_for() {
        auto statement = std::make_unique<Stmt>();
        statement->kind = Stmt::Kind::For;
        if (!expect("("))
            return {};
        scopes_.emplace_back();
        if (is_type_start()) {
            statement->initializer = parse_declaration(true);
        } else if (!match(";")) {
            statement->initializer = std::make_unique<Stmt>();
            statement->initializer->kind = Stmt::Kind::Expression;
            statement->initializer->expression = parse_expression();
            if (!statement->initializer->expression || !expect(";"))
                return {};
        }
        if (!peek(";")) {
            statement->condition = parse_expression();
            if (!statement->condition)
                return {};
        }
        if (!expect(";"))
            return {};
        if (!peek(")")) {
            statement->step = parse_expression();
            if (!statement->step)
                return {};
        }
        if (!expect(")"))
            return {};
        ++loop_depth_;
        statement->body = parse_statement();
        --loop_depth_;
        if (!statement->body)
            return {};
        scopes_.pop_back();
        return statement;
    }

    static int precedence(const std::string& op) {
        if (op == ",") return 1;
        if (op == "=" || op == "+=" || op == "-=" || op == "*=" ||
            op == "/=" || op == "%=" || op == "&=" || op == "|=" ||
            op == "^=" || op == "<<=" || op == ">>=") return 2;
        if (op == "||") return 4;
        if (op == "&&") return 5;
        if (op == "|") return 6;
        if (op == "^") return 7;
        if (op == "&") return 8;
        if (op == "==" || op == "!=") return 9;
        if (op == "<" || op == "<=" || op == ">" || op == ">=") return 10;
        if (op == "<<" || op == ">>") return 11;
        if (op == "+" || op == "-") return 12;
        if (op == "*" || op == "/" || op == "%") return 13;
        return 0;
    }

    std::unique_ptr<Expr> parse_expression(int minimum = 1) {
        auto left = parse_unary();
        if (!left)
            return {};
        while (precedence(current().text) >= minimum) {
            const std::string op = current().text;
            const int level = precedence(op);
            ++position_;
            const bool assignment = level == 2;
            auto right = parse_expression(level + (assignment ? 0 : 1));
            if (!right)
                return {};
            auto expression = std::make_unique<Expr>();
            expression->kind = op == "," ? Expr::Kind::Comma :
                assignment ? Expr::Kind::Assign : Expr::Kind::Binary;
            expression->op = op;
            expression->left = std::move(left);
            expression->right = std::move(right);
            if (assignment && expression->left->kind != Expr::Kind::Variable &&
                expression->left->kind != Expr::Kind::Index &&
                expression->left->kind != Expr::Kind::Dereference) {
                fail("assignment target must be a local variable, array element, or dereference");
                return {};
            }
            if (assignment &&
                (expression->left->kind == Expr::Kind::Variable ||
                 expression->left->kind == Expr::Kind::Index) &&
                const_slots_[expression->left->slot]) {
                fail("cannot assign to a const local variable");
                return {};
            }
            if (assignment && expression->left->is_pointer &&
                expression->op != "=") {
                fail("compound assignment on pointers is not supported yet");
                return {};
            }
            if (assignment && expression->left->is_pointer &&
                !expression->right->is_pointer &&
                !(expression->right->kind == Expr::Kind::Number &&
                  expression->right->number == 0)) {
                fail("pointer assignment requires a compatible pointer or null constant");
                return {};
            }
            if (assignment && !expression->left->is_pointer &&
                expression->right->is_pointer) {
                fail("cannot assign a pointer to a non-pointer variable");
                return {};
            }
            if (op == ",")
                expression->type = expression->right->type;
            else if (assignment)
                expression->type = expression->left->type;
            if (assignment)
                expression->is_pointer = expression->left->is_pointer;
            else if (op == "&&" || op == "||" || op == "==" || op == "!=" ||
                     op == "<" || op == "<=" || op == ">" || op == ">=")
                expression->type = ScalarType::I32;
            else if (op == "<<" || op == ">>")
                expression->type = promote_type(expression->left->type);
            else
                expression->type = common_type(expression->left->type,
                                               expression->right->type);
            if (!assignment && expression->left->is_pointer &&
                op != "==" && op != "!=" && op != "<" && op != "<=" &&
                op != ">" && op != ">=") {
                fail("pointer arithmetic is not supported yet");
                return {};
            }
            if (!assignment && (op == "==" || op == "!=") &&
                expression->left->is_pointer && expression->right->is_pointer)
                expression->is_pointer = false;
            left = std::move(expression);
        }
        if (minimum <= 3 && match("?")) {
            auto expression = std::make_unique<Expr>();
            expression->kind = Expr::Kind::Conditional;
            expression->left = std::move(left);
            expression->right = parse_expression();
            if (!expression->right || !expect(":"))
                return {};
            expression->third = parse_expression(2);
            if (!expression->third)
                return {};
            expression->type = common_type(expression->right->type,
                                           expression->third->type);
            left = std::move(expression);
        }
        return left;
    }

    static bool is_type_token(const std::string& token) {
        return token == "const" || token == "volatile" || token == "signed" ||
            token == "unsigned" || token == "short" || token == "long" ||
            token == "int" || token == "char" || token == "bool" ||
            token == "_Bool" || token == "void";
    }

    std::unique_ptr<Expr> parse_unary() {
        if (match("sizeof")) {
            std::uint64_t size = 0;
            if (match("(")) {
                if (position_ < tokens_.size() && is_type_token(current().text)) {
                    ScalarType operand_type = ScalarType::I32;
                    bool ignored_const = false;
                    if (!parse_scalar_type(operand_type, ignored_const))
                        return {};
                    const bool pointer = match("*");
                    if (match("*")) {
                        fail("pointer-to-pointer types are not supported yet");
                        return {};
                    }
                    if (!expect(")"))
                        return {};
                    size = pointer ? 8 : type_width(operand_type) / 8;
                } else if (position_ + 1 < tokens_.size() &&
                           is_identifier_start(static_cast<unsigned char>(
                               current().text.empty() ? '\0' : current().text[0])) &&
                           tokens_[position_ + 1].text == ")") {
                    const std::string name = current().text;
                    int symbol = -1;
                    for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
                        const auto found = scope->find(name);
                        if (found != scope->end()) {
                            symbol = found->second;
                            break;
                        }
                    }
                    if (symbol >= 0 && array_lengths_[symbol] != 0) {
                        size = static_cast<std::uint64_t>(array_lengths_[symbol]) *
                            (slot_pointers_[symbol] ? 8 :
                             type_width(slot_types_[symbol]) / 8);
                        ++position_;
                        if (!expect(")"))
                            return {};
                    } else {
                        auto operand = parse_expression();
                        if (!operand || !expect(")"))
                            return {};
                        size = operand->is_pointer ? 8 :
                            type_width(operand->type) / 8;
                    }
                } else {
                    auto operand = parse_expression();
                    if (!operand || !expect(")"))
                        return {};
                    size = operand->is_pointer ? 8 :
                        type_width(operand->type) / 8;
                }
            } else {
                auto operand = parse_unary();
                if (!operand)
                    return {};
                size = operand->is_pointer ? 8 :
                    type_width(operand->type) / 8;
            }
            auto expression = std::make_unique<Expr>();
            expression->kind = Expr::Kind::Number;
            expression->number = size;
            expression->type = ScalarType::U64;
            return expression;
        }
        if (peek("(") && position_ + 1 < tokens_.size()) {
            std::size_t lookahead = position_ + 1;
            while (lookahead < tokens_.size() &&
                   (is_type_token(tokens_[lookahead].text) ||
                    tokens_[lookahead].text == "*"))
                ++lookahead;
            if (lookahead > position_ + 1 && lookahead < tokens_.size() &&
                tokens_[lookahead].text == ")") {
                ++position_;
                ScalarType target = ScalarType::I32;
                bool ignored_const = false;
                if (!parse_scalar_type(target, ignored_const))
                    return {};
                const bool pointer = match("*");
                if (match("*")) {
                    fail("pointer-to-pointer casts are not supported yet");
                    return {};
                }
                if (!expect(")"))
                    return {};
                auto expression = std::make_unique<Expr>();
                expression->kind = Expr::Kind::Cast;
                expression->type = target;
                expression->is_pointer = pointer;
                expression->left = parse_unary();
                return expression->left ? std::move(expression) : nullptr;
            }
        }
        if (peek("&") || peek("*")) {
            const std::string op = current().text;
            ++position_;
            auto operand = parse_unary();
            if (!operand)
                return {};
            auto expression = std::make_unique<Expr>();
            expression->left = std::move(operand);
            if (op == "&") {
                if (expression->left->kind != Expr::Kind::Variable &&
                    expression->left->kind != Expr::Kind::Index &&
                    expression->left->kind != Expr::Kind::Dereference) {
                    fail("address-of requires an lvalue");
                    return {};
                }
                if (expression->left->is_pointer) {
                    fail("pointer-to-pointer expressions are not supported yet");
                    return {};
                }
                expression->kind = Expr::Kind::Address;
                expression->is_pointer = true;
                expression->type = expression->left->type;
            } else {
                if (!expression->left->is_pointer) {
                    fail("cannot dereference a non-pointer expression");
                    return {};
                }
                expression->kind = Expr::Kind::Dereference;
                expression->is_pointer = false;
                expression->type = expression->left->type;
            }
            return expression;
        }
        if (peek("+") || peek("-") || peek("!") || peek("~") ||
            peek("++") || peek("--")) {
            const std::string op = current().text;
            ++position_;
            auto expression = std::make_unique<Expr>();
            expression->kind = Expr::Kind::Unary;
            expression->op = op;
            expression->left = parse_unary();
            if (!expression->left)
                return {};
            if ((op == "++" || op == "--") &&
                expression->left->kind != Expr::Kind::Variable) {
                fail("increment target must be a local variable");
                return {};
            }
            if ((op == "++" || op == "--") &&
                const_slots_[expression->left->slot]) {
                fail("cannot modify a const local variable");
                return {};
            }
            if ((op == "++" || op == "--") && expression->left->is_pointer) {
                fail("pointer arithmetic is not supported yet");
                return {};
            }
            expression->type = (op == "++" || op == "--")
                ? expression->left->type
                : op == "!" ? ScalarType::Bool : promote_type(expression->left->type);
            return expression;
        }

        auto expression = parse_primary();
        if (expression && (match("++") || match("--"))) {
            const std::string op = tokens_[position_ - 1].text;
            if (expression->kind != Expr::Kind::Variable) {
                fail("increment target must be a local variable");
                return {};
            }
            if (const_slots_[expression->slot]) {
                fail("cannot modify a const local variable");
                return {};
            }
            if (expression->is_pointer) {
                fail("pointer arithmetic is not supported yet");
                return {};
            }
            auto postfix = std::make_unique<Expr>();
            postfix->kind = Expr::Kind::Unary;
            postfix->op = op == "++" ? "post++" : "post--";
            postfix->type = expression->type;
            postfix->left = std::move(expression);
            return postfix;
        }
        return expression;
    }

    std::unique_ptr<Expr> parse_primary() {
        if (match("(")) {
            auto expression = parse_expression();
            if (!expression || !expect(")"))
                return {};
            return expression;
        }
        const Token token = current();
        if (!token.text.empty() && std::isdigit(static_cast<unsigned char>(token.text[0]))) {
            ++position_;
            try {
                std::string digits = token.text;
                bool unsigned_suffix = false;
                unsigned long_suffix_count = 0;
                while (!digits.empty()) {
                    const char suffix = digits.back();
                    if (suffix == 'u' || suffix == 'U') {
                        unsigned_suffix = true;
                        digits.pop_back();
                    } else if (suffix == 'l' || suffix == 'L') {
                        ++long_suffix_count;
                        digits.pop_back();
                    } else {
                        break;
                    }
                }
                std::size_t used = 0;
                const std::uint64_t value = std::stoull(digits, &used, 0);
                const bool non_decimal = digits.size() > 1 && digits[0] == '0';
                if (used != digits.size() ||
                    (!unsigned_suffix && !non_decimal &&
                     value > static_cast<std::uint64_t>(INT64_MAX))) {
                    fail("invalid integer literal");
                    return {};
                }
                auto expression = std::make_unique<Expr>();
                expression->kind = Expr::Kind::Number;
                expression->number = value;
                if (unsigned_suffix || (non_decimal && value > INT32_MAX))
                    expression->type = value <= UINT32_MAX && long_suffix_count < 2
                        ? ScalarType::U32 : ScalarType::U64;
                else if (long_suffix_count >= 2 || value > INT32_MAX)
                    expression->type = ScalarType::I64;
                else
                    expression->type = ScalarType::I32;
                return expression;
            } catch (...) {
                fail("invalid integer literal");
                return {};
            }
        }
        if (!token.text.empty() &&
            is_identifier_start(static_cast<unsigned char>(token.text[0]))) {
            ++position_;
            const auto signature = signatures_.find(token.text);
            if (match("(")) {
                if (signature == signatures_.end()) {
                    fail("function '" + token.text + "' has no prior declaration");
                    return {};
                }
                auto call = std::make_unique<Expr>();
                call->kind = Expr::Kind::Call;
                call->name = token.text;
                call->type = signature->second.result;
                if (!peek(")")) {
                    do {
                        auto argument = parse_expression(2);
                        if (!argument)
                            return {};
                        call->arguments.push_back(std::move(argument));
                    } while (match(","));
                }
                if (!expect(")"))
                    return {};
                if (call->arguments.size() != signature->second.parameters.size()) {
                    fail("wrong number of arguments to function '" + token.text + "'");
                    return {};
                }
                if (call->arguments.size() > 4) {
                    fail("this compiler stage supports up to four function arguments");
                    return {};
                }
                for (std::size_t i = 0; i < call->arguments.size(); ++i) {
                    const Expr& argument = *call->arguments[i];
                    if (signature->second.parameter_pointers[i]) {
                        const bool null_pointer = argument.kind == Expr::Kind::Number &&
                            argument.number == 0;
                        if ((!argument.is_pointer && !null_pointer) ||
                            (argument.is_pointer &&
                             argument.type != signature->second.parameters[i])) {
                            fail("argument type does not match pointer parameter of function '" +
                                 token.text + "'");
                            return {};
                        }
                    } else if (argument.is_pointer) {
                        fail("pointer argument passed to non-pointer parameter of function '" +
                             token.text + "'");
                        return {};
                    }
                }
                return call;
            }
            for (auto scope = scopes_.rbegin(); scope != scopes_.rend(); ++scope) {
                const auto found = scope->find(token.text);
                if (found != scope->end()) {
                    auto expression = std::make_unique<Expr>();
                    expression->slot = found->second;
                    expression->type = slot_types_[found->second];
                    expression->is_pointer = slot_pointers_[found->second];
                    if (array_lengths_[found->second] != 0) {
                        if (!match("[")) {
                            fail("array value must be indexed in this compiler stage");
                            return {};
                        }
                        expression->kind = Expr::Kind::Index;
                        expression->index = parse_expression();
                        if (!expression->index || !expect("]"))
                            return {};
                        if (expression->index->type == ScalarType::I64 ||
                            expression->index->type == ScalarType::U64) {
                            fail("array indices must fit in 32 bits");
                            return {};
                        }
                    } else {
                        expression->kind = Expr::Kind::Variable;
                    }
                    return expression;
                }
            }
            fail("unknown variable '" + token.text + "'");
            return {};
        }
        fail("expected an integer expression near '" + token.text + "'");
        return {};
    }
};

class CodeGenerator {
public:
    CodeGenerator(ScalarType result_type, int frame_size,
                  const std::vector<int>& slot_offsets,
                  const std::vector<ScalarType>& slot_types,
                  const std::vector<bool>& slot_pointers)
        : result_type_(result_type), frame_size_(frame_size), slot_offsets_(slot_offsets),
          slot_types_(slot_types), slot_pointers_(slot_pointers) {}

    std::vector<std::uint8_t> generate(const Stmt& program,
                                       const std::vector<int>& parameter_slots) {
        emit8(0x55);
        emit_bytes({0x48, 0x89, 0xE5});
        const std::uint32_t stack_size =
            static_cast<std::uint32_t>((frame_size_ + 15) & ~15);
        if (stack_size) {
            emit_bytes({0x48, 0x81, 0xEC});
            emit32(stack_size);
        }
        for (std::size_t i = 0; i < parameter_slots.size(); ++i)
            emit_parameter_store(parameter_slots[i], slot_types_[parameter_slots[i]],
                                 slot_pointers_[parameter_slots[i]], i);
        emit_statement(program);
        emit_bytes({0x31, 0xC0});
        epilogue_ = code_.size();
        emit_bytes({0x48, 0x89, 0xEC, 0x5D, 0xC3});
        for (std::size_t displacement : returns_)
            patch_rel32(displacement, epilogue_);
        return code_;
    }

    const std::vector<std::pair<std::string, std::size_t>>& call_relocations() const {
        return call_relocations_;
    }

private:
    ScalarType result_type_;
    int frame_size_;
    const std::vector<int>& slot_offsets_;
    const std::vector<ScalarType>& slot_types_;
    const std::vector<bool>& slot_pointers_;
    std::vector<std::uint8_t> code_;
    std::vector<std::size_t> returns_;
    std::vector<std::pair<std::string, std::size_t>> call_relocations_;
    std::size_t temporary_stack_slots_ = 0;
    struct LoopContext {
        bool isLoop = false;
        std::vector<std::size_t> breaks;
        std::vector<std::size_t> continues;
    };
    std::vector<LoopContext> loops_;
    std::vector<std::unordered_map<const Stmt*, std::vector<std::size_t>>>
        switch_case_patches_;
    std::size_t epilogue_ = 0;

    void emit8(std::uint8_t value) { code_.push_back(value); }

    void emit32(std::uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            emit8(static_cast<std::uint8_t>(value >> (i * 8)));
    }

    void emit_bytes(std::initializer_list<std::uint8_t> bytes) {
        code_.insert(code_.end(), bytes.begin(), bytes.end());
    }

    void emit_push_rax() {
        emit8(0x50);
        ++temporary_stack_slots_;
    }

    void emit_pop_rax() {
        emit8(0x58);
        --temporary_stack_slots_;
    }

    void emit_push_r11() {
        emit_bytes({0x41, 0x53});
        ++temporary_stack_slots_;
    }

    void emit_pop_r11() {
        emit_bytes({0x41, 0x5B});
        --temporary_stack_slots_;
    }

    void emit_parameter_store(int slot, ScalarType type, bool is_pointer,
                              std::size_t index) {
        if (index >= 4)
            return;
        if (is_pointer || type_width(type) > 32) {
            emit8(index >= 2 ? 0x4C : 0x48);
            emit8(0x89);
            emit8(index == 0 ? 0xC8 : index == 1 ? 0xD0 :
                  index == 2 ? 0xC0 : 0xC8);
        } else {
            if (index >= 2)
                emit8(0x44);
            emit8(0x89);
            emit8(index == 0 ? 0xC8 : index == 1 ? 0xD0 :
                  index == 2 ? 0xC0 : 0xC8);
        }
        emit_variable_store(slot, type);
    }

    void emit_call(const Expr& expression) {
        for (auto argument = expression.arguments.rbegin();
             argument != expression.arguments.rend(); ++argument) {
            emit_expression(**argument);
            emit_push_rax();
        }
        static const std::uint8_t move32[] = {0xC1, 0xC2, 0xC0, 0xC1};
        static const std::uint8_t move64[] = {0xC1, 0xC2, 0xC0, 0xC1};
        for (std::size_t i = 0; i < expression.arguments.size(); ++i) {
            emit_pop_rax();
            if (expression.arguments[i]->is_pointer ||
                type_width(expression.arguments[i]->type) > 32) {
                if (i >= 2)
                    emit8(0x49);
                else
                    emit8(0x48);
                emit8(0x89);
                emit8(move64[i]);
            } else {
                if (i >= 2)
                    emit8(0x41);
                emit8(0x89);
                emit8(move32[i]);
            }
        }
        const std::uint8_t padding =
            static_cast<std::uint8_t>((temporary_stack_slots_ & 1) * 8);
        const std::uint8_t reserve = static_cast<std::uint8_t>(32 + padding);
        emit_bytes({0x48, 0x83, 0xEC, reserve});
        emit8(0xE8);
        const std::size_t displacement = code_.size();
        emit32(0);
        call_relocations_.push_back({expression.name, displacement});
        emit_bytes({0x48, 0x83, 0xC4, reserve});
    }

    std::size_t emit_jump(std::uint8_t condition = 0xE9) {
        emit8(condition);
        if (condition == 0x0F)
            emit8(0x84);
        const std::size_t displacement = code_.size();
        emit32(0);
        return displacement;
    }

    std::size_t emit_conditional_jump(std::uint8_t condition_opcode) {
        emit_bytes({0x0F, condition_opcode});
        const std::size_t displacement = code_.size();
        emit32(0);
        return displacement;
    }

    void patch_rel32(std::size_t displacement, std::size_t destination) {
        const std::int64_t relative =
            static_cast<std::int64_t>(destination) -
            static_cast<std::int64_t>(displacement + 4);
        const std::uint32_t value = static_cast<std::uint32_t>(relative);
        for (unsigned i = 0; i < 4; ++i)
            code_[displacement + i] = static_cast<std::uint8_t>(value >> (i * 8));
    }

    void emit_variable_load(int slot, ScalarType type, bool pointer = false) {
        const std::uint32_t displacement =
            static_cast<std::uint32_t>(-slot_offsets_[slot]);
        if (pointer) {
            emit_bytes({0x48, 0x8B, 0x85});
            emit32(displacement);
            return;
        }
        switch (type) {
        case ScalarType::I8:
            emit_bytes({0x0F, 0xBE, 0x85}); emit32(displacement); break;
        case ScalarType::U8:
        case ScalarType::Bool:
            emit_bytes({0x0F, 0xB6, 0x85}); emit32(displacement); break;
        case ScalarType::I16:
            emit_bytes({0x0F, 0xBF, 0x85}); emit32(displacement); break;
        case ScalarType::U16:
            emit_bytes({0x0F, 0xB7, 0x85}); emit32(displacement); break;
        case ScalarType::I32:
        case ScalarType::U32:
            emit_bytes({0x8B, 0x85}); emit32(displacement); break;
        case ScalarType::I64:
        case ScalarType::U64:
            emit_bytes({0x48, 0x8B, 0x85}); emit32(displacement); break;
        }
        emit_normalize(type);
    }

    void emit_test(ScalarType type, bool pointer = false) {
        if (pointer || type_width(type) > 32)
            emit_bytes({0x48, 0x85, 0xC0});
        else
            emit_bytes({0x85, 0xC0});
    }

    void emit_variable_store(int slot, ScalarType type, bool pointer = false) {
        if (pointer) {
            emit_bytes({0x48, 0x89, 0x85});
            emit32(static_cast<std::uint32_t>(-slot_offsets_[slot]));
            return;
        }
        emit_normalize(type);
        const std::uint32_t displacement =
            static_cast<std::uint32_t>(-slot_offsets_[slot]);
        switch (type) {
        case ScalarType::I8:
        case ScalarType::U8:
        case ScalarType::Bool:
            emit_bytes({0x88, 0x85}); emit32(displacement); break;
        case ScalarType::I16:
        case ScalarType::U16:
            emit_bytes({0x66, 0x89, 0x85}); emit32(displacement); break;
        case ScalarType::I32:
        case ScalarType::U32:
            emit_bytes({0x89, 0x85}); emit32(displacement); break;
        case ScalarType::I64:
        case ScalarType::U64:
            emit_bytes({0x48, 0x89, 0x85}); emit32(displacement); break;
        }
    }

    void emit_array_address(const Expr& expression) {
        emit_expression(*expression.index);
        emit_convert(expression.index->type, ScalarType::I32);
        const unsigned scale = type_width(expression.type) / 8;
        emit_bytes({0x4C, 0x8D, 0x9C});
        const std::uint8_t sib = static_cast<std::uint8_t>(
            ((scale == 8 ? 3 : scale == 4 ? 2 : scale == 2 ? 1 : 0) << 6) | 0x05);
        emit8(sib);
        emit32(static_cast<std::uint32_t>(-slot_offsets_[expression.slot]));
    }

    void emit_array_load(ScalarType type) {
        switch (type) {
        case ScalarType::I8: emit_bytes({0x41, 0x0F, 0xBE, 0x03}); break;
        case ScalarType::U8:
        case ScalarType::Bool: emit_bytes({0x41, 0x0F, 0xB6, 0x03}); break;
        case ScalarType::I16: emit_bytes({0x41, 0x0F, 0xBF, 0x03}); break;
        case ScalarType::U16: emit_bytes({0x41, 0x0F, 0xB7, 0x03}); break;
        case ScalarType::I32:
        case ScalarType::U32: emit_bytes({0x41, 0x8B, 0x03}); break;
        case ScalarType::I64:
        case ScalarType::U64: emit_bytes({0x49, 0x8B, 0x03}); break;
        }
        emit_normalize(type);
    }

    void emit_array_store(ScalarType type) {
        emit_normalize(type);
        switch (type) {
        case ScalarType::I8:
        case ScalarType::U8:
        case ScalarType::Bool: emit_bytes({0x41, 0x88, 0x03}); break;
        case ScalarType::I16:
        case ScalarType::U16: emit_bytes({0x66, 0x41, 0x89, 0x03}); break;
        case ScalarType::I32:
        case ScalarType::U32: emit_bytes({0x41, 0x89, 0x03}); break;
        case ScalarType::I64:
        case ScalarType::U64: emit_bytes({0x49, 0x89, 0x03}); break;
        }
    }

    void emit_normalize(ScalarType type) {
        switch (type) {
        case ScalarType::I8: emit_bytes({0x0F, 0xBE, 0xC0}); break;
        case ScalarType::U8: emit_bytes({0x0F, 0xB6, 0xC0}); break;
        case ScalarType::I16: emit_bytes({0x0F, 0xBF, 0xC0}); break;
        case ScalarType::U16: emit_bytes({0x0F, 0xB7, 0xC0}); break;
        case ScalarType::Bool:
            emit_bytes({0x85, 0xC0, 0x0F, 0x95, 0xC0, 0x0F, 0xB6, 0xC0});
            break;
        case ScalarType::I32:
        case ScalarType::U32:
        case ScalarType::I64:
        case ScalarType::U64:
            break;
        }
    }

    void emit_convert(ScalarType from, ScalarType to) {
        if (to == ScalarType::Bool) {
            emit_test(from);
            emit_bytes({0x0F, 0x95, 0xC0, 0x0F, 0xB6, 0xC0});
            return;
        }
        const unsigned from_width = type_width(from);
        const unsigned to_width = type_width(to);
        if (to_width > 32 && from_width <= 32) {
            if (is_unsigned_type(from))
                emit_bytes({0x89, 0xC0});
            else
                emit_bytes({0x48, 0x63, 0xC0});
        }
        emit_normalize(to);
    }

    void emit_convert(ScalarType from, bool from_pointer,
                      ScalarType to, bool to_pointer) {
        if (to_pointer) {
            if (!from_pointer)
                emit_bytes({0x89, 0xC0});
            return;
        }
        if (from_pointer && type_width(to) > 32)
            return;
        if (from_pointer) {
            emit_normalize(to);
            return;
        }
        emit_convert(from, to);
    }

    void emit_expression(const Expr& expression) {
        switch (expression.kind) {
        case Expr::Kind::Number:
            if (type_width(expression.type) > 32) {
                emit_bytes({0x48, 0xB8});
                for (unsigned i = 0; i < 8; ++i)
                    emit8(static_cast<std::uint8_t>(expression.number >> (i * 8)));
            } else {
                emit8(0xB8);
                emit32(static_cast<std::uint32_t>(expression.number));
            }
            break;
        case Expr::Kind::Variable:
            emit_variable_load(expression.slot, expression.type,
                               expression.is_pointer);
            break;
        case Expr::Kind::Index:
            emit_array_address(expression);
            emit_array_load(expression.type);
            break;
        case Expr::Kind::Address:
            if (expression.left->kind == Expr::Kind::Variable) {
                emit_bytes({0x48, 0x8D, 0x85});
                emit32(static_cast<std::uint32_t>(
                    -slot_offsets_[expression.left->slot]));
            } else if (expression.left->kind == Expr::Kind::Index) {
                emit_array_address(*expression.left);
                emit_bytes({0x49, 0x89, 0xD8});
            } else {
                emit_expression(*expression.left->left);
            }
            break;
        case Expr::Kind::Dereference:
            emit_expression(*expression.left);
            emit_bytes({0x49, 0x89, 0xC3});
            emit_array_load(expression.type);
            break;
        case Expr::Kind::Call:
            emit_call(expression);
            break;
        case Expr::Kind::Unary:
            emit_unary(expression);
            break;
        case Expr::Kind::Assign:
            emit_assignment(expression);
            break;
        case Expr::Kind::Binary:
            emit_binary(expression);
            break;
        case Expr::Kind::Conditional:
            emit_conditional(expression);
            break;
        case Expr::Kind::Cast:
            emit_expression(*expression.left);
            emit_convert(expression.left->type, expression.left->is_pointer,
                         expression.type, expression.is_pointer);
            break;
        case Expr::Kind::Comma:
            emit_expression(*expression.left);
            emit_expression(*expression.right);
            break;
        }
    }

    void emit_conditional(const Expr& expression) {
        emit_expression(*expression.left);
        emit_test(expression.left->type, expression.left->is_pointer);
        const std::size_t otherwise = emit_conditional_jump(0x84);
        emit_expression(*expression.right);
        emit_convert(expression.right->type, expression.right->is_pointer,
                     expression.type, expression.is_pointer);
        const std::size_t done = emit_jump();
        patch_rel32(otherwise, code_.size());
        emit_expression(*expression.third);
        emit_convert(expression.third->type, expression.third->is_pointer,
                     expression.type, expression.is_pointer);
        patch_rel32(done, code_.size());
    }

    void emit_unary(const Expr& expression) {
        const std::string& op = expression.op;
        if (op == "++" || op == "--" || op == "post++" || op == "post--") {
            const int slot = expression.left->slot;
            const ScalarType declared_type = expression.left->type;
            const ScalarType operation_type = promote_type(declared_type);
            emit_variable_load(slot, declared_type);
            if (op == "post++" || op == "post--")
                emit_push_rax();
            if (type_width(operation_type) > 32)
                emit_bytes(op == "++" || op == "post++"
                    ? std::initializer_list<std::uint8_t>{0x48, 0xFF, 0xC0}
                    : std::initializer_list<std::uint8_t>{0x48, 0xFF, 0xC8});
            else
                emit_bytes(op == "++" || op == "post++"
                    ? std::initializer_list<std::uint8_t>{0xFF, 0xC0}
                    : std::initializer_list<std::uint8_t>{0xFF, 0xC8});
            emit_variable_store(slot, declared_type);
            if (op == "post++" || op == "post--")
                emit_pop_rax();
            return;
        }
        emit_expression(*expression.left);
        if (op == "-")
            emit_bytes(type_width(expression.type) > 32
                ? std::initializer_list<std::uint8_t>{0x48, 0xF7, 0xD8}
                : std::initializer_list<std::uint8_t>{0xF7, 0xD8});
        else if (op == "!") {
            emit_test(expression.left->type, expression.left->is_pointer);
            emit_bytes({0x0F, 0x94, 0xC0, 0x0F, 0xB6, 0xC0});
        }
        else if (op == "~")
            emit_bytes(type_width(expression.type) > 32
                ? std::initializer_list<std::uint8_t>{0x48, 0xF7, 0xD0}
                : std::initializer_list<std::uint8_t>{0xF7, 0xD0});
    }

    void emit_assignment(const Expr& expression) {
        const int slot = expression.left->slot;
        const bool indexed = expression.left->kind == Expr::Kind::Index;
        const bool indirect = expression.left->kind == Expr::Kind::Dereference;
        if (indexed) {
            emit_array_address(*expression.left);
            emit_push_r11();
        } else if (indirect) {
            emit_expression(*expression.left->left);
            emit_bytes({0x49, 0x89, 0xC3});
            emit_push_r11();
        }
        if (expression.op != "=") {
            const ScalarType target_type = expression.left->type;
            const ScalarType operation_type =
                expression.op == "<<=" || expression.op == ">>="
                    ? promote_type(target_type)
                    : common_type(target_type, expression.right->type);
            if (indexed) {
                emit_array_load(target_type);
            } else if (indirect) {
                emit_array_load(target_type);
            } else {
                emit_variable_load(slot, target_type, expression.left->is_pointer);
            }
            emit_convert(target_type, expression.left->is_pointer,
                         operation_type, false);
            emit_push_rax();
            emit_expression(*expression.right);
            emit_convert(expression.right->type, expression.right->is_pointer,
                         operation_type, false);
            if (type_width(operation_type) > 32)
                emit_bytes({0x48, 0x89, 0xC1});
            else
                emit_bytes({0x89, 0xC1});
            emit_pop_rax();
            const std::string op = expression.op.substr(0, expression.op.size() - 1);
            emit_arithmetic(op, operation_type);
            emit_convert(operation_type, false, target_type,
                         expression.left->is_pointer);
        } else {
            emit_expression(*expression.right);
            emit_convert(expression.right->type, expression.right->is_pointer,
                         expression.left->type, expression.left->is_pointer);
        }
        if (indexed) {
            emit_pop_r11();
            emit_array_store(expression.left->type);
        } else if (indirect) {
            emit_pop_r11();
            emit_array_store(expression.left->type);
        } else {
            emit_variable_store(slot, expression.left->type,
                                expression.left->is_pointer);
        }
    }

    void emit_binary(const Expr& expression) {
        if (expression.op == "&&" || expression.op == "||") {
            emit_expression(*expression.left);
            emit_test(expression.left->type, expression.left->is_pointer);
            const std::size_t short_circuit = emit_conditional_jump(
                expression.op == "&&" ? 0x84 : 0x85);
            emit_expression(*expression.right);
            emit_test(expression.right->type, expression.right->is_pointer);
            emit_bytes({0x0F, 0x95, 0xC0, 0x0F, 0xB6, 0xC0});
            const std::size_t end = emit_jump();
            patch_rel32(short_circuit, code_.size());
            emit8(0xB8);
            emit32(expression.op == "&&" ? 0 : 1);
            patch_rel32(end, code_.size());
            return;
        }
        const ScalarType operation_type =
            (expression.left->is_pointer || expression.right->is_pointer)
                ? ScalarType::U64
                : (expression.op == "<<" || expression.op == ">>")
                ? promote_type(expression.left->type)
                : common_type(expression.left->type, expression.right->type);
        emit_expression(*expression.left);
        emit_convert(expression.left->type, expression.left->is_pointer,
                     operation_type, false);
        emit_push_rax();
        emit_expression(*expression.right);
        if (expression.op == "<<" || expression.op == ">>")
            emit_convert(expression.right->type, ScalarType::I32);
        else
            emit_convert(expression.right->type, expression.right->is_pointer,
                         operation_type, false);
        if (type_width(operation_type) > 32)
            emit_bytes({0x48, 0x89, 0xC1});
        else
            emit_bytes({0x89, 0xC1});
        emit_pop_rax();
        const bool wide = type_width(operation_type) > 32;
        if (expression.op == "+") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x01, 0xC8}
            : std::initializer_list<std::uint8_t>{0x01, 0xC8});
        else if (expression.op == "-") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x29, 0xC8}
            : std::initializer_list<std::uint8_t>{0x29, 0xC8});
        else if (expression.op == "*") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x0F, 0xAF, 0xC1}
            : std::initializer_list<std::uint8_t>{0x0F, 0xAF, 0xC1});
        else if (expression.op == "/") emit_division(operation_type, false);
        else if (expression.op == "%") {
            emit_division(operation_type, true);
        } else if (expression.op == "&") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x21, 0xC8}
            : std::initializer_list<std::uint8_t>{0x21, 0xC8});
        else if (expression.op == "|") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x09, 0xC8}
            : std::initializer_list<std::uint8_t>{0x09, 0xC8});
        else if (expression.op == "^") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x31, 0xC8}
            : std::initializer_list<std::uint8_t>{0x31, 0xC8});
        else if (expression.op == "<<") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0xD3, 0xE0}
            : std::initializer_list<std::uint8_t>{0xD3, 0xE0});
        else if (expression.op == ">>") {
            const bool arithmetic = !is_unsigned_type(operation_type);
            if (wide)
                emit_bytes(arithmetic
                    ? std::initializer_list<std::uint8_t>{0x48, 0xD3, 0xF8}
                    : std::initializer_list<std::uint8_t>{0x48, 0xD3, 0xE8});
            else
                emit_bytes(arithmetic
                    ? std::initializer_list<std::uint8_t>{0xD3, 0xF8}
                    : std::initializer_list<std::uint8_t>{0xD3, 0xE8});
        }
        else {
            emit_bytes(wide
                ? std::initializer_list<std::uint8_t>{0x48, 0x39, 0xC8}
                : std::initializer_list<std::uint8_t>{0x39, 0xC8});
            std::uint8_t setcc = 0x94;
            if (expression.op == "==") setcc = 0x94;
            else if (expression.op == "!=") setcc = 0x95;
            else if (expression.op == "<") setcc = is_unsigned_type(operation_type) ? 0x92 : 0x9C;
            else if (expression.op == "<=") setcc = is_unsigned_type(operation_type) ? 0x96 : 0x9E;
            else if (expression.op == ">") setcc = is_unsigned_type(operation_type) ? 0x97 : 0x9F;
            else if (expression.op == ">=") setcc = is_unsigned_type(operation_type) ? 0x93 : 0x9D;
            emit_bytes({0x0F, setcc, 0xC0, 0x0F, 0xB6, 0xC0});
        }
    }

    void emit_division(ScalarType type, bool remainder) {
        const bool wide = type_width(type) > 32;
        const bool unsigned_operation = is_unsigned_type(type);
        if (wide)
            emit_bytes(unsigned_operation
                ? std::initializer_list<std::uint8_t>{0x31, 0xD2}
                : std::initializer_list<std::uint8_t>{0x48, 0x99});
        else
            emit_bytes(unsigned_operation
                ? std::initializer_list<std::uint8_t>{0x31, 0xD2}
                : std::initializer_list<std::uint8_t>{0x99});
        if (wide)
            emit_bytes(unsigned_operation
                ? std::initializer_list<std::uint8_t>{0x48, 0xF7, 0xF1}
                : std::initializer_list<std::uint8_t>{0x48, 0xF7, 0xF9});
        else
            emit_bytes(unsigned_operation
                ? std::initializer_list<std::uint8_t>{0xF7, 0xF1}
                : std::initializer_list<std::uint8_t>{0xF7, 0xF9});
        if (remainder)
            emit_bytes(wide
                ? std::initializer_list<std::uint8_t>{0x48, 0x89, 0xD0}
                : std::initializer_list<std::uint8_t>{0x89, 0xD0});
    }

    void emit_arithmetic(const std::string& op, ScalarType type) {
        const bool wide = type_width(type) > 32;
        if (op == "+") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x01, 0xC8}
            : std::initializer_list<std::uint8_t>{0x01, 0xC8});
        else if (op == "-") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x29, 0xC8}
            : std::initializer_list<std::uint8_t>{0x29, 0xC8});
        else if (op == "*") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x0F, 0xAF, 0xC1}
            : std::initializer_list<std::uint8_t>{0x0F, 0xAF, 0xC1});
        else if (op == "/") emit_division(type, false);
        else if (op == "%") emit_division(type, true);
        else if (op == "&") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x21, 0xC8}
            : std::initializer_list<std::uint8_t>{0x21, 0xC8});
        else if (op == "|") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x09, 0xC8}
            : std::initializer_list<std::uint8_t>{0x09, 0xC8});
        else if (op == "^") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0x31, 0xC8}
            : std::initializer_list<std::uint8_t>{0x31, 0xC8});
        else if (op == "<<") emit_bytes(wide
            ? std::initializer_list<std::uint8_t>{0x48, 0xD3, 0xE0}
            : std::initializer_list<std::uint8_t>{0xD3, 0xE0});
        else if (op == ">>") {
            const bool arithmetic = !is_unsigned_type(type);
            if (wide)
                emit_bytes(arithmetic
                    ? std::initializer_list<std::uint8_t>{0x48, 0xD3, 0xF8}
                    : std::initializer_list<std::uint8_t>{0x48, 0xD3, 0xE8});
            else
                emit_bytes(arithmetic
                    ? std::initializer_list<std::uint8_t>{0xD3, 0xF8}
                    : std::initializer_list<std::uint8_t>{0xD3, 0xE8});
        }
    }

    void emit_statement(const Stmt& statement) {
        switch (statement.kind) {
        case Stmt::Kind::Block:
            for (const auto& child : statement.statements)
                emit_statement(*child);
            break;
        case Stmt::Kind::Declaration:
            if (statement.array_length != 0) {
                for (std::uint32_t i = 0; i < statement.array_length; ++i) {
                    Expr element;
                    element.kind = Expr::Kind::Index;
                    element.slot = statement.slot;
                    element.type = statement.type;
                    element.index = std::make_unique<Expr>();
                    element.index->kind = Expr::Kind::Number;
                    element.index->number = i;
                    emit_array_address(element);
                    emit_push_r11();
                    if (i < statement.array_initializers.size()) {
                        const Expr& initializer = *statement.array_initializers[i];
                        emit_expression(initializer);
                        emit_convert(initializer.type, initializer.is_pointer,
                                     statement.type, statement.is_pointer);
                    } else {
                        emit_bytes({0x31, 0xC0});
                    }
                    emit_pop_r11();
                    emit_array_store(statement.type);
                }
            } else if (statement.expression) {
                emit_expression(*statement.expression);
                emit_convert(statement.expression->type, statement.expression->is_pointer,
                             statement.type, statement.is_pointer);
                emit_variable_store(statement.slot, statement.type,
                                    statement.is_pointer);
            }
            break;
        case Stmt::Kind::Expression:
            if (statement.expression)
                emit_expression(*statement.expression);
            break;
        case Stmt::Kind::Return: {
            if (statement.expression) {
                emit_expression(*statement.expression);
                emit_convert(statement.expression->type, result_type_);
            } else {
                emit_bytes({0x31, 0xC0});
            }
            returns_.push_back(emit_jump());
            break;
        }
        case Stmt::Kind::If: {
            emit_expression(*statement.condition);
            emit_test(statement.condition->type, statement.condition->is_pointer);
            const std::size_t otherwise = emit_conditional_jump(0x84);
            emit_statement(*statement.body);
            if (statement.alternative) {
                const std::size_t done = emit_jump();
                patch_rel32(otherwise, code_.size());
                emit_statement(*statement.alternative);
                patch_rel32(done, code_.size());
            } else {
                patch_rel32(otherwise, code_.size());
            }
            break;
        }
        case Stmt::Kind::While: {
            const std::size_t start = code_.size();
            emit_expression(*statement.condition);
            emit_test(statement.condition->type, statement.condition->is_pointer);
            const std::size_t done = emit_conditional_jump(0x84);
            loops_.emplace_back();
            loops_.back().isLoop = true;
            emit_statement(*statement.body);
            LoopContext context = std::move(loops_.back());
            loops_.pop_back();
            patch_rel32(emit_jump(), start);
            const std::size_t end = code_.size();
            patch_rel32(done, end);
            for (std::size_t branch : context.breaks)
                patch_rel32(branch, end);
            for (std::size_t branch : context.continues)
                patch_rel32(branch, start);
            break;
        }
        case Stmt::Kind::DoWhile: {
            const std::size_t body_start = code_.size();
            loops_.emplace_back();
            loops_.back().isLoop = true;
            emit_statement(*statement.body);
            LoopContext context = std::move(loops_.back());
            loops_.pop_back();
            const std::size_t condition_start = code_.size();
            for (std::size_t branch : context.continues)
                patch_rel32(branch, condition_start);
            emit_expression(*statement.condition);
            emit_test(statement.condition->type, statement.condition->is_pointer);
            const std::size_t repeat = emit_conditional_jump(0x85);
            patch_rel32(repeat, body_start);
            const std::size_t end = code_.size();
            for (std::size_t branch : context.breaks)
                patch_rel32(branch, end);
            break;
        }
        case Stmt::Kind::For: {
            if (statement.initializer)
                emit_statement(*statement.initializer);
            const std::size_t start = code_.size();
            std::size_t done = 0;
            if (statement.condition) {
                emit_expression(*statement.condition);
                emit_test(statement.condition->type, statement.condition->is_pointer);
                done = emit_conditional_jump(0x84);
            }
            loops_.emplace_back();
            loops_.back().isLoop = true;
            emit_statement(*statement.body);
            LoopContext context = std::move(loops_.back());
            loops_.pop_back();
            const std::size_t step = code_.size();
            for (std::size_t branch : context.continues)
                patch_rel32(branch, step);
            if (statement.step)
                emit_expression(*statement.step);
            patch_rel32(emit_jump(), start);
            const std::size_t end = code_.size();
            if (statement.condition)
                patch_rel32(done, end);
            for (std::size_t branch : context.breaks)
                patch_rel32(branch, end);
            break;
        }
        case Stmt::Kind::Switch:
            emit_switch(statement);
            break;
        case Stmt::Kind::Case:
            if (!switch_case_patches_.empty()) {
                auto found = switch_case_patches_.back().find(&statement);
                if (found != switch_case_patches_.back().end()) {
                    for (std::size_t branch : found->second)
                        patch_rel32(branch, code_.size());
                }
            }
            if (statement.body)
                emit_statement(*statement.body);
            break;
        case Stmt::Kind::Break:
            if (!loops_.empty())
                loops_.back().breaks.push_back(emit_jump());
            break;
        case Stmt::Kind::Continue:
            for (auto context = loops_.rbegin(); context != loops_.rend(); ++context) {
                if (context->isLoop) {
                    context->continues.push_back(emit_jump());
                    break;
                }
            }
            break;
        case Stmt::Kind::Empty:
            break;
        }
    }

    void collect_switch_cases(
        const Stmt& statement, std::vector<const Stmt*>& labels) const {
        if (statement.kind == Stmt::Kind::Switch)
            return;
        if (statement.kind == Stmt::Kind::Case)
            labels.push_back(&statement);
        for (const auto& child : statement.statements)
            collect_switch_cases(*child, labels);
        if (statement.body)
            collect_switch_cases(*statement.body, labels);
        if (statement.alternative)
            collect_switch_cases(*statement.alternative, labels);
    }

    void emit_switch(const Stmt& statement) {
        std::vector<const Stmt*> labels;
        collect_switch_cases(*statement.body, labels);
        emit_expression(*statement.condition);
        const bool wide = type_width(statement.condition->type) > 32;
        if (wide)
            emit_bytes({0x49, 0x89, 0xC2});
        else
            emit_bytes({0x41, 0x89, 0xC2});
        switch_case_patches_.emplace_back();
        const Stmt* default_case = nullptr;
        for (const Stmt* label : labels) {
            if (label->is_default_case) {
                default_case = label;
                continue;
            }
            if (wide) {
                emit_bytes({0x49, 0xBB});
                const std::uint64_t value =
                    static_cast<std::uint64_t>(label->case_value);
                for (unsigned i = 0; i < 8; ++i)
                    emit8(static_cast<std::uint8_t>(value >> (i * 8)));
                emit_bytes({0x4D, 0x39, 0xDA});
            } else {
                emit_bytes({0x41, 0x81, 0xFA});
                emit32(static_cast<std::uint32_t>(label->case_value));
            }
            switch_case_patches_.back()[label].push_back(
                emit_conditional_jump(0x84));
        }
        const std::size_t no_match = emit_jump();
        if (default_case)
            switch_case_patches_.back()[default_case].push_back(no_match);
        loops_.emplace_back();
        emit_statement(*statement.body);
        LoopContext context = std::move(loops_.back());
        loops_.pop_back();
        const std::size_t end = code_.size();
        if (!default_case)
            patch_rel32(no_match, end);
        for (std::size_t branch : context.breaks)
            patch_rel32(branch, end);
        switch_case_patches_.pop_back();
    }
};

static void put16(std::vector<std::uint8_t>& bytes, std::size_t offset,
                  std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 8);
}

static void put32(std::vector<std::uint8_t>& bytes, std::size_t offset,
                  std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}

static void put64(std::vector<std::uint8_t>& bytes, std::size_t offset,
                  std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}

static std::uint32_t align_up(std::uint32_t value, std::uint32_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static bool write_pe_x64(const std::vector<std::uint8_t>& code,
                         std::uint32_t entry_offset,
                         const std::filesystem::path& output,
                         std::string& error) {
    constexpr std::uint32_t file_alignment = 0x200;
    constexpr std::uint32_t section_alignment = 0x1000;
    constexpr std::size_t dos_size = 0x80;
    constexpr std::size_t coff_size = 20;
    constexpr std::size_t optional_size = 240;
    constexpr std::size_t section_size = 40;
    constexpr std::uint32_t headers_size = static_cast<std::uint32_t>(
        ((dos_size + 4 + coff_size + optional_size + section_size +
          file_alignment - 1) / file_alignment) * file_alignment);
    std::vector<std::uint8_t> image(dos_size, 0);
    image[0] = 'M';
    image[1] = 'Z';
    put32(image, 0x3C, static_cast<std::uint32_t>(dos_size));
    image.insert(image.end(), {'P', 'E', 0, 0});
    const std::size_t coff = image.size();
    image.resize(image.size() + coff_size, 0);
    put16(image, coff, 0x8664);
    put16(image, coff + 2, 1);
    put16(image, coff + 16, static_cast<std::uint16_t>(optional_size));
    put16(image, coff + 18, 0x0022);

    const std::size_t optional = image.size();
    image.resize(image.size() + optional_size, 0);
    put16(image, optional, 0x020B);
    image[optional + 2] = 14;
    const std::uint32_t raw_size =
        align_up(static_cast<std::uint32_t>(code.size()), file_alignment);
    put32(image, optional + 4, raw_size);
    put32(image, optional + 16, section_alignment + entry_offset);
    put32(image, optional + 20, section_alignment);
    put64(image, optional + 24, 0x140000000ULL);
    put32(image, optional + 32, section_alignment);
    put32(image, optional + 36, file_alignment);
    put16(image, optional + 40, 6);
    put16(image, optional + 48, 6);
    put16(image, optional + 50, 0);
    put32(image, optional + 56,
          align_up(section_alignment + static_cast<std::uint32_t>(code.size()),
                   section_alignment));
    put16(image, optional + 68, 3);
    put16(image, optional + 70, 0x0100);
    put64(image, optional + 72, 0x100000);
    put64(image, optional + 80, 0x1000);
    put64(image, optional + 88, 0x100000);
    put64(image, optional + 96, 0x1000);
    put32(image, optional + 108, 16);

    const std::size_t section = image.size();
    image.resize(image.size() + section_size, 0);
    image[section] = '.';
    image[section + 1] = 't';
    image[section + 2] = 'e';
    image[section + 3] = 'x';
    image[section + 4] = 't';
    put32(image, section + 8, static_cast<std::uint32_t>(code.size()));
    put32(image, section + 12, section_alignment);
    put32(image, section + 16, raw_size);
    put32(image, section + 20, headers_size);
    put32(image, section + 36, 0x60000020);

    put32(image, optional + 60, headers_size);
    image.resize(headers_size, 0);
    image.insert(image.end(), code.begin(), code.end());
    image.resize(headers_size + raw_size, 0);

    std::error_code fs_error;
    if (!output.parent_path().empty())
        std::filesystem::create_directories(output.parent_path(), fs_error);
    if (fs_error) {
        error = "cannot create output directory: " + fs_error.message();
        return false;
    }
    std::ofstream stream(output, std::ios::binary | std::ios::trunc);
    if (!stream) {
        error = "cannot open executable output file";
        return false;
    }
    stream.write(reinterpret_cast<const char*>(image.data()),
                 static_cast<std::streamsize>(image.size()));
    if (!stream) {
        error = "failed while writing executable";
        return false;
    }
    return true;
}

} // namespace

bool compile_cpp20_subset_to_exe(const std::string& source,
                                 const std::filesystem::path& output,
                                 std::string& error) {
    const auto tokens = lex(source, error);
    if (!error.empty())
        return false;
    Parser parser(tokens, error);
    std::vector<Function> functions = parser.parse_program();
    if (functions.empty() || !error.empty())
        return false;
    struct Relocation {
        std::string function;
        std::size_t displacement;
    };
    std::unordered_map<std::string, std::uint32_t> function_offsets;
    std::vector<Relocation> relocations;
    std::vector<std::uint8_t> code;
    std::uint32_t entry_offset = 0;
    for (const Function& function : functions) {
        if (function.parameter_slots.size() > 4) {
            error = "this compiler stage supports up to four function parameters";
            return false;
        }
        CodeGenerator generator(function.result, function.frame_size, function.slot_offsets,
                                function.slot_types, function.slot_pointers);
        std::vector<std::uint8_t> body =
            generator.generate(*function.body, function.parameter_slots);
        function_offsets[function.name] = static_cast<std::uint32_t>(code.size());
        if (function.name == "main")
            entry_offset = static_cast<std::uint32_t>(code.size());
        for (const auto& relocation : generator.call_relocations())
            relocations.push_back({relocation.first,
                code.size() + relocation.second});
        code.insert(code.end(), body.begin(), body.end());
    }
    for (const Relocation& relocation : relocations) {
        const auto target = function_offsets.find(relocation.function);
        if (target == function_offsets.end()) {
            error = "function '" + relocation.function +
                "' is declared but has no definition";
            return false;
        }
        const std::int64_t relative =
            static_cast<std::int64_t>(target->second) -
            static_cast<std::int64_t>(relocation.displacement + 4);
        const std::uint32_t value = static_cast<std::uint32_t>(relative);
        for (unsigned i = 0; i < 4; ++i)
            code[relocation.displacement + i] =
                static_cast<std::uint8_t>(value >> (i * 8));
    }
    return write_pe_x64(code, entry_offset, output, error);
}

} // namespace pcycompiler
