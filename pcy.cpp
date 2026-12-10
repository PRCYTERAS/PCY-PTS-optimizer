#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace fs = std::filesystem;

struct Stats {
    std::size_t constants = 0;
    std::size_t allocas = 0;
    std::size_t dead = 0;
    std::size_t branches = 0;
    std::size_t blocks = 0;
    std::size_t cse = 0;
    std::size_t inlined = 0;
    std::size_t licm = 0;
    std::size_t unrolled = 0;
    std::size_t seriesReduced = 0;
    std::size_t xorshiftLoops = 0;
};

struct Options {
    fs::path input;
    fs::path output;
    bool stats = false;
    bool verbose = false;
    bool help = false;
    bool llvmMode = false;
    bool exeOutput = false;
    bool cppInput = false;
    std::vector<std::wstring> zig_args;
};

static std::string trim(const std::string& value) {
    const std::size_t first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

static std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        lines.push_back(line);
    }
    if (!text.empty() && text.back() == '\n')
        lines.emplace_back();
    return lines;
}

static std::string join_lines(const std::vector<std::string>& lines) {
    std::string result;
    for (const std::string& line : lines) {
        result += line;
        result += '\n';
    }
    return result;
}

static bool is_identifier_char(char c) {
    const unsigned char value = static_cast<unsigned char>(c);
    return std::isalnum(value) || c == '_' || c == '$' || c == '.' || c == '-';
}

static std::string lhs_name(const std::string& line) {
    static const std::regex lhs(R"(^\s*(%[-a-zA-Z$._0-9]+)\s*=\s*)");
    std::smatch match;
    return std::regex_search(line, match, lhs) ? match[1].str() : std::string();
}

static std::string opcode(const std::string& line) {
    const std::string lhs = lhs_name(line);
    if (lhs.empty())
        return {};
    std::string rest = line.substr(line.find('=') + 1);
    rest = trim(rest);
    std::istringstream stream(rest);
    std::string op;
    stream >> op;
    if (op == "icmp" || op == "fcmp") {
        std::string predicate;
        stream >> predicate;
        return op + " " + predicate;
    }
    return op;
}

static bool pure_instruction(const std::string& line) {
    static const std::unordered_set<std::string> pure = {
        "add", "sub", "mul", "udiv", "sdiv", "urem", "srem",
        "and", "or", "xor", "shl", "lshr", "ashr",
        "icmp eq", "icmp ne", "icmp ugt", "icmp uge", "icmp ult", "icmp ule",
        "icmp sgt", "icmp sge", "icmp slt", "icmp sle",
        "fadd", "fsub", "fmul", "fdiv", "frem",
        "fcmp false", "fcmp oeq", "fcmp ogt", "fcmp oge", "fcmp olt",
        "fcmp ole", "fcmp one", "fcmp ord", "fcmp uno", "fcmp ueq",
        "fcmp ugt", "fcmp uge", "fcmp ult", "fcmp ule", "fcmp une",
        "fcmp true", "select", "phi", "trunc", "zext", "sext", "fptrunc",
        "fpext", "fptoui", "fptosi", "uitofp", "sitofp", "ptrtoint",
        "inttoptr", "bitcast", "addrspacecast", "getelementptr",
        "extractvalue", "insertvalue"
    };
    return pure.count(opcode(line)) != 0;
}

static std::string replace_values(const std::string& line,
                                  const std::unordered_map<std::string, std::string>& values) {
    const std::string text = trim(line);
    if (text.empty() || text.front() == '!' ||
        line.find("@llvm.dbg.") != std::string::npos)
        return line;
    std::string output;
    output.reserve(line.size());
    for (std::size_t i = 0; i < line.size();) {
        if (line[i] != '%') {
            output += line[i++];
            continue;
        }
        std::size_t end = i + 1;
        while (end < line.size() && is_identifier_char(line[end]))
            ++end;
        const std::string name = line.substr(i, end - i);
        const auto found = values.find(name);
        output += found == values.end() ? name : found->second;
        i = end;
    }
    return output;
}

static std::size_t reference_count(const std::vector<std::string>& lines,
                                   const std::string& name) {
    std::size_t count = 0;
    for (const std::string& line : lines) {
        for (std::size_t at = line.find(name); at != std::string::npos;
             at = line.find(name, at + name.size())) {
            const std::size_t end = at + name.size();
            if ((at == 0 || !is_identifier_char(line[at - 1])) &&
                (end == line.size() || !is_identifier_char(line[end])))
                ++count;
        }
    }
    return count;
}

static bool has_debug_reference(const std::vector<std::string>& lines,
                                const std::string& name) {
    return std::any_of(lines.begin(), lines.end(), [&](const std::string& line) {
        return line.find("@llvm.dbg.") != std::string::npos &&
            reference_count({line}, name) != 0;
    });
}

static bool parse_integer(const std::string& text, std::uint64_t& value) {
    std::string input = trim(text);
    if (input == "true") { value = 1; return true; }
    if (input == "false") { value = 0; return true; }
    if (input.empty())
        return false;
    try {
        std::size_t used = 0;
        const bool negative_hex = input.size() > 3 && input[0] == '-' &&
            input[1] == '0' && (input[2] == 'x' || input[2] == 'X');
        if (input[0] == '-') {
            const long long signed_value = std::stoll(input, &used, negative_hex ? 16 : 10);
            if (used != input.size())
                return false;
            value = static_cast<std::uint64_t>(signed_value);
        } else {
            const int base = input.size() > 2 && input[0] == '0' &&
                (input[1] == 'x' || input[1] == 'X') ? 16 : 10;
            value = std::stoull(input, &used, base);
            if (used != input.size())
                return false;
        }
        return true;
    } catch (...) {
        return false;
    }
}

static std::string int_constant(std::uint64_t value, unsigned width) {
    if (width < 64)
        value &= (std::uint64_t{1} << width) - 1;
    if (width == 1)
        return value ? "true" : "false";
    return std::to_string(value);
}

static std::int64_t signed_integer(std::uint64_t value, unsigned width) {
    if (width < 64) {
        const std::uint64_t sign_bit = std::uint64_t{1} << (width - 1);
        const std::uint64_t mask = (std::uint64_t{1} << width) - 1;
        value &= mask;
        if (value & sign_bit)
            value |= ~mask;
    }
    return static_cast<std::int64_t>(value);
}

static bool compare_integer(const std::string& predicate, std::uint64_t left,
                            std::uint64_t right, unsigned width) {
    const std::int64_t signed_left = signed_integer(left, width);
    const std::int64_t signed_right = signed_integer(right, width);
    if (predicate == "eq") return left == right;
    if (predicate == "ne") return left != right;
    if (predicate == "ugt") return left > right;
    if (predicate == "uge") return left >= right;
    if (predicate == "ult") return left < right;
    if (predicate == "ule") return left <= right;
    if (predicate == "sgt") return signed_left > signed_right;
    if (predicate == "sge") return signed_left >= signed_right;
    if (predicate == "slt") return signed_left < signed_right;
    if (predicate == "sle") return signed_left <= signed_right;
    return false;
}

static bool fold_integer_instruction(const std::string& line,
                                     std::string& result_value) {
    static const std::regex binary(
        R"(^\s*%[-a-zA-Z$._0-9]+\s*=\s*(add|sub|mul|udiv|sdiv|urem|srem|and|or|xor|shl|lshr|ashr)\s+(?:(?:nuw|nsw|exact)\s+)*(i[0-9]+)\s+([^,]+),\s*([^,]+)(?:,.*)?$)");
    static const std::regex compare(
        R"(^\s*%[-a-zA-Z$._0-9]+\s*=\s*icmp\s+(eq|ne|ugt|uge|ult|ule|sgt|sge|slt|sle)\s+(i[0-9]+)\s+([^,]+),\s*([^,]+)(?:,.*)?$)");
    std::smatch match;
    if (std::regex_match(line, match, compare)) {
        unsigned width = 0;
        try {
            const unsigned long parsed_width = std::stoul(match[2].str().substr(1));
            if (parsed_width > 64)
                return false;
            width = static_cast<unsigned>(parsed_width);
        } catch (...) {
            return false;
        }
        if (width == 0)
            return false;
        std::uint64_t left = 0, right = 0;
        if (!parse_integer(match[3].str(), left) || !parse_integer(match[4].str(), right))
            return false;
        if (width < 64) {
            const std::uint64_t mask = (std::uint64_t{1} << width) - 1;
            left &= mask;
            right &= mask;
        }
        result_value = compare_integer(match[1].str(), left, right, width) ? "true" : "false";
        return true;
    }
    if (!std::regex_match(line, match, binary))
        return false;

    const std::string op = match[1].str();
    const std::string width_text = match[2].str().substr(1);
    unsigned width = 0;
    try {
        const unsigned long parsed_width = std::stoul(width_text);
        if (parsed_width > 64)
            return false;
        width = static_cast<unsigned>(parsed_width);
    } catch (...) {
        return false;
    }
    if (width == 0 || width > 64)
        return false;
    std::uint64_t left = 0, right = 0;
    if (!parse_integer(match[3].str(), left) || !parse_integer(match[4].str(), right))
        return false;
    if (width < 64) {
        const std::uint64_t mask = (std::uint64_t{1} << width) - 1;
        left &= mask;
        right &= mask;
    }

    if ((op == "udiv" || op == "sdiv" || op == "urem" || op == "srem") && right == 0)
        return false;
    const std::int64_t signed_left = signed_integer(left, width);
    const std::int64_t signed_right = signed_integer(right, width);
    const std::int64_t signed_minimum = width == 64
        ? std::numeric_limits<std::int64_t>::min()
        : -(std::int64_t{1} << (width - 1));
    if ((op == "sdiv" || op == "srem") && signed_left == signed_minimum &&
        signed_right == -1)
        return false;
    if ((op == "shl" || op == "lshr" || op == "ashr") && right >= width)
        return false;

    if (op == "add") left += right;
    else if (op == "sub") left -= right;
    else if (op == "mul") left *= right;
    else if (op == "udiv") left /= right;
    else if (op == "sdiv") left = static_cast<std::uint64_t>(signed_left / signed_right);
    else if (op == "urem") left %= right;
    else if (op == "srem") left = static_cast<std::uint64_t>(signed_left % signed_right);
    else if (op == "and") left &= right;
    else if (op == "or") left |= right;
    else if (op == "xor") left ^= right;
    else if (op == "shl") left <<= right;
    else if (op == "lshr") left >>= right;
    else if (op == "ashr") left = static_cast<std::uint64_t>(signed_left >> right);
    result_value = int_constant(left, width);
    return true;
}

static bool simplify_identity(const std::string& line, std::string& replacement) {
    static const std::regex binary(
        R"(^\s*%[-a-zA-Z$._0-9]+\s*=\s*(add|sub|mul|and|or|xor)\s+(?:(?:nuw|nsw)\s+)*(i[0-9]+)\s+([^,]+),\s*([^,]+)(?:,.*)?$)");
    std::smatch match;
    if (!std::regex_match(line, match, binary))
        return false;
    const std::string op = match[1].str();
    const std::string left = trim(match[3].str());
    const std::string right = trim(match[4].str());
    if ((op == "add" || op == "or" || op == "xor") && right == "0")
        replacement = left;
    else if ((op == "add" || op == "or" || op == "xor") && left == "0")
        replacement = right;
    else if (op == "sub" && right == "0")
        replacement = left;
    else if (op == "mul" && right == "1")
        replacement = left;
    else if (op == "mul" && left == "1")
        replacement = right;
    else if (op == "mul" && (left == "0" || right == "0"))
        replacement = "0";
    else if (op == "and" && (left == "0" || right == "0"))
        replacement = "0";
    else
        return false;
    return true;
}

static std::string block_name(const std::string& line) {
    const std::string value = trim(line);
    if (value.empty() || value.front() == ';')
        return {};
    const std::size_t end = value.find_first_of(" \t;");
    const std::string label = value.substr(0, end);
    if (label.size() < 2 || label.back() != ':')
        return {};
    return label.substr(0, label.size() - 1);
}

static std::size_t block_index(const std::vector<std::string>& lines, std::size_t at) {
    std::size_t result = 0;
    for (std::size_t i = 0; i <= at && i < lines.size(); ++i)
        if (!block_name(lines[i]).empty())
            result = i;
    return result;
}

static std::size_t block_number(const std::vector<std::string>& lines, std::size_t at) {
    std::size_t result = 0;
    for (std::size_t i = 0; i <= at && i < lines.size(); ++i)
        if (!block_name(lines[i]).empty())
            ++result;
    return result == 0 ? 0 : result - 1;
}

static std::string first_ssa(const std::string& text) {
    const std::size_t at = text.find('%');
    if (at == std::string::npos)
        return {};
    std::size_t end = at + 1;
    while (end < text.size() && is_identifier_char(text[end]))
        ++end;
    return text.substr(at, end - at);
}

static bool promote_single_store_allocas(std::vector<std::string>& lines, Stats& stats) {
    bool changed = false;
    std::unordered_map<std::string, std::string> replacements;
    std::unordered_set<std::size_t> removed;
    auto pointer_operand = [](const std::string& line, const std::string& opcode_text) {
        const std::string text = trim(line);
        const std::size_t at = text.find(opcode_text);
        if (at == std::string::npos)
            return std::string();
        const std::size_t comma = text.find(',', at + opcode_text.size());
        if (comma == std::string::npos)
            return std::string();
        const std::size_t metadata = text.find(", !", comma + 1);
        const std::string address = text.substr(comma + 1,
            (metadata == std::string::npos ? text.size() : metadata) - comma - 1);
        if (address.find("volatile") != std::string::npos ||
            address.find("atomic") != std::string::npos)
            return std::string();
        return first_ssa(address);
    };

    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string pointer = lhs_name(lines[i]);
        if (pointer.empty() || trim(lines[i]).find("= alloca ") == std::string::npos)
            continue;
        static const std::regex scalar_alloca(
            R"(=\s*alloca\s+(?:i[0-9]+|half|bfloat|float|double|ptr)\b)");
        if (!std::regex_search(lines[i], scalar_alloca) ||
            lines[i].find("!dbg") != std::string::npos)
            continue;
        const std::size_t alloca_block = block_index(lines, i);
        std::size_t store_at = lines.size();
        std::string stored_value;
        std::vector<std::pair<std::size_t, std::string>> loads;
        bool supported = true;
        for (std::size_t j = 0; j < lines.size(); ++j) {
            if (j == i || reference_count({lines[j]}, pointer) == 0)
                continue;
            const std::string text = trim(lines[j]);
            if (text.rfind("store ", 0) == 0 &&
                text.find("volatile") == std::string::npos &&
                text.find("atomic") == std::string::npos &&
                text.find("!dbg") == std::string::npos &&
                pointer_operand(text, "store") == pointer) {
                if (store_at != lines.size() || block_index(lines, j) != alloca_block) {
                    supported = false;
                    break;
                }
                store_at = j;
                const std::size_t comma = text.find(',');
                const std::string value = text.substr(0, comma);
                const std::size_t last_space = value.find_last_of(" \t");
                stored_value = trim(value.substr(last_space == std::string::npos
                    ? 0 : last_space + 1));
                if (stored_value.find_first_of(" \t{}[](),") != std::string::npos) {
                    supported = false;
                    break;
                }
            } else if (text.find("= load ") != std::string::npos &&
                       text.find("volatile") == std::string::npos &&
                       text.find("atomic") == std::string::npos &&
                       text.find("!dbg") == std::string::npos &&
                       pointer_operand(text, "load") == pointer) {
                if (block_index(lines, j) != alloca_block) {
                    supported = false;
                    break;
                }
                loads.emplace_back(j, lhs_name(text));
                for (const std::string& candidate : lines) {
                    if (candidate.find("@llvm.dbg.") != std::string::npos &&
                        reference_count({candidate}, loads.back().second) != 0)
                        supported = false;
                }
            } else {
                supported = false;
                break;
            }
        }
        if (!supported || store_at == lines.size() || store_at <= i)
            continue;
        for (const auto& load : loads) {
            if (load.first <= store_at) {
                supported = false;
                break;
            }
        }
        if (!supported)
            continue;
        removed.insert(i);
        removed.insert(store_at);
        for (const auto& load : loads) {
            removed.insert(load.first);
            replacements[load.second] = stored_value;
        }
        ++stats.allocas;
        changed = true;
    }

    if (!changed)
        return false;
    std::vector<std::string> output;
    output.reserve(lines.size());
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (removed.count(i))
            continue;
        output.push_back(replace_values(lines[i], replacements));
    }
    lines.swap(output);
    return true;
}

static bool fold_and_propagate(std::vector<std::string>& lines, Stats& stats) {
    bool changed = false;
    std::unordered_map<std::string, std::string> values;
    std::vector<std::string> output;
    output.reserve(lines.size());
    for (const std::string& original : lines) {
        std::string line = replace_values(original, values);
        const std::string result = lhs_name(line);
        if (!result.empty() && line.find("!dbg") == std::string::npos &&
            line.find("!llvm.loop") == std::string::npos &&
            !has_debug_reference(lines, result)) {
            std::string constant;
            std::string identity;
            if (fold_integer_instruction(line, constant) ||
                simplify_identity(line, identity)) {
                const std::string replacement = constant.empty() ? identity : constant;
                values[result] = replacement;
                ++stats.constants;
                changed = true;
                continue;
            }
        }
        output.push_back(line);
    }
    if (changed)
        lines.swap(output);
    return changed;
}

static bool eliminate_common_expressions(std::vector<std::string>& lines, Stats& stats) {
    bool changed = false;
    std::unordered_map<std::string, std::string> expressions;
    std::unordered_map<std::string, std::string> replacements;
    std::vector<std::string> output;
    for (const std::string& original : lines) {
        const std::string label = block_name(original);
        if (!label.empty()) {
            expressions.clear();
        }
        std::string line = replace_values(original, replacements);
        const std::string result = lhs_name(line);
        if (!result.empty() && pure_instruction(line) &&
            line.find("!dbg") == std::string::npos &&
            line.find("!llvm.loop") == std::string::npos &&
            !has_debug_reference(lines, result) &&
            opcode(line) != "freeze" && opcode(line) != "alloca") {
            const std::size_t equal = line.find('=');
            const std::string expression = trim(line.substr(equal + 1));
            const auto prior = expressions.find(expression);
            if (prior != expressions.end()) {
                replacements[result] = prior->second;
                ++stats.cse;
                changed = true;
                continue;
            }
            expressions[expression] = result;
        }
        output.push_back(line);
    }
    if (changed)
        lines.swap(output);
    return changed;
}

static bool eliminate_dead_instructions(std::vector<std::string>& lines, Stats& stats) {
    bool any = false;
    bool changed = true;
    while (changed) {
        changed = false;
        std::unordered_set<std::size_t> remove;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const std::string result = lhs_name(lines[i]);
            if (!result.empty() && pure_instruction(lines[i]) &&
                lines[i].find("!dbg") == std::string::npos &&
                lines[i].find("!llvm.loop") == std::string::npos &&
                reference_count(lines, result) == 1) {
                remove.insert(i);
            }
        }
        if (!remove.empty()) {
            std::vector<std::string> output;
            output.reserve(lines.size() - remove.size());
            for (std::size_t i = 0; i < lines.size(); ++i)
                if (!remove.count(i))
                    output.push_back(lines[i]);
            stats.dead += remove.size();
            lines.swap(output);
            changed = any = true;
        }
    }
    return any;
}

static std::vector<std::string> branch_targets(const std::string& line) {
    static const std::regex target(R"(label\s+(%[-a-zA-Z$._0-9]+))");
    std::vector<std::string> targets;
    for (std::sregex_iterator it(line.begin(), line.end(), target), end; it != end; ++it)
        targets.push_back((*it)[1].str().substr(1));
    return targets;
}

static bool simplify_cfg(std::vector<std::string>& lines, Stats& stats) {
    bool changed = false;
    if (std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
            return line.find("blockaddress") != std::string::npos;
        }))
        return false;
    const bool has_phi = std::any_of(lines.begin(), lines.end(), [](const std::string& line) {
        return opcode(line) == "phi";
    });
    if (has_phi)
        return false;

    for (std::string& line : lines) {
        const std::string text = trim(line);
        const bool true_branch = text.rfind("br i1 true, label ", 0) == 0;
        const bool false_branch = text.rfind("br i1 false, label ", 0) == 0;
        if (true_branch || false_branch) {
            const std::size_t first_label = text.find("label ") + 6;
            const std::size_t comma = text.find(',', first_label);
            const std::size_t second_label = comma == std::string::npos
                ? std::string::npos : text.find("label ", comma + 1);
            if (comma == std::string::npos || second_label == std::string::npos)
                continue;
            const std::size_t selected = true_branch ? first_label : second_label + 6;
            const std::size_t target_end = text.find_first_of(", \t", selected);
            const std::size_t second_end = text.find_first_of(", \t", second_label + 6);
            const std::string target = text.substr(selected,
                (target_end == std::string::npos ? text.size() : target_end) - selected);
            const std::size_t indent = line.find_first_not_of(" \t");
            line = (indent == std::string::npos ? std::string() : line.substr(0, indent)) +
                "br label " + target;
            if (second_end != std::string::npos)
                line += text.substr(second_end);
            ++stats.branches;
            changed = true;
        }
    }

    std::vector<std::size_t> labels;
    std::unordered_map<std::string, std::size_t> indices;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string label = block_name(lines[i]);
        if (!label.empty()) {
            labels.push_back(i);
            indices[label] = labels.size() - 1;
        }
    }
    if (labels.empty())
        return changed;
    std::vector<bool> reachable(labels.size(), false);
    std::vector<std::size_t> pending{0};
    bool supported = true;
    while (!pending.empty()) {
        const std::size_t block = pending.back();
        pending.pop_back();
        if (reachable[block])
            continue;
        reachable[block] = true;
        std::size_t end = block + 1 < labels.size() ? labels[block + 1] : lines.size();
        std::string terminator;
        for (std::size_t i = labels[block] + 1; i < end; ++i) {
            const std::string text = trim(lines[i]);
            if (text.rfind("br ", 0) == 0 || text.rfind("ret ", 0) == 0 ||
                text == "ret void" || text == "unreachable")
                terminator = text;
            else if (text.rfind("switch ", 0) == 0 || text.rfind("invoke ", 0) == 0 ||
                     text.rfind("indirectbr ", 0) == 0 || text.rfind("callbr ", 0) == 0 ||
                     text.rfind("resume ", 0) == 0 || text.rfind("catchswitch ", 0) == 0 ||
                     text.rfind("catchret ", 0) == 0 || text.rfind("cleanupret ", 0) == 0)
                supported = false;
        }
        for (const std::string& target : branch_targets(terminator)) {
            const auto found = indices.find(target);
            if (found != indices.end())
                pending.push_back(found->second);
        }
    }
    if (!supported || std::all_of(reachable.begin(), reachable.end(), [](bool value) { return value; }))
        return changed;

    std::vector<std::string> output;
    std::size_t block = 0;
    bool keep = true;
    for (const std::string& line : lines) {
        if (trim(line) == "}") {
            output.push_back(line);
            keep = true;
            continue;
        }
        const std::string label = block_name(line);
        if (!label.empty()) {
            if (block < reachable.size())
                keep = reachable[block++];
        }
        if (keep)
            output.push_back(line);
    }
    stats.blocks += reachable.size() -
        static_cast<std::size_t>(std::count(reachable.begin(), reachable.end(), true));
    lines.swap(output);
    return true;
}

static bool loop_invariant_code_motion(std::vector<std::string>& lines, Stats& stats) {
    const std::unordered_set<std::string> safe = {
        "add", "sub", "mul", "and", "or", "xor", "icmp eq", "icmp ne",
        "icmp ugt", "icmp uge", "icmp ult", "icmp ule",
        "icmp sgt", "icmp sge", "icmp slt", "icmp sle"
    };
    std::vector<std::size_t> labels;
    std::vector<std::string> names;
    std::unordered_map<std::string, std::size_t> block_ids;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string name = block_name(lines[i]);
        if (!name.empty()) {
            block_ids[name] = labels.size();
            labels.push_back(i);
            names.push_back(name);
        }
    }
    if (labels.size() < 3)
        return false;
    auto block_end = [&](std::size_t id) {
        return id + 1 < labels.size() ? labels[id + 1] : lines.size();
    };
    for (std::size_t latch = 1; latch < labels.size(); ++latch) {
        std::string terminator;
        for (std::size_t i = labels[latch] + 1; i < block_end(latch); ++i)
            if (trim(lines[i]).rfind("br ", 0) == 0)
                terminator = trim(lines[i]);
        const std::vector<std::string> targets = branch_targets(terminator);
        for (const std::string& target_name : targets) {
            const auto target = block_ids.find(target_name);
            if (target == block_ids.end() || target->second >= latch || latch - target->second < 1)
                continue;
            const std::size_t header = target->second;
            std::size_t preheader = labels.size();
            for (std::size_t candidate = 0; candidate < header; ++candidate) {
                const std::size_t end = block_end(candidate);
                for (std::size_t i = labels[candidate] + 1; i < end; ++i) {
                    const std::vector<std::string> edges = branch_targets(trim(lines[i]));
                        if (std::find(edges.begin(), edges.end(), target_name) != edges.end()) {
                        if (preheader != labels.size()) {
                            preheader = labels.size();
                            break;
                        }
                        preheader = candidate;
                    }
                }
            }
            if (preheader == labels.size() || preheader + 1 != header)
                continue;
            bool other_entry = false;
            std::vector<std::vector<std::size_t>> edges(labels.size());
            for (std::size_t source = 0; source < labels.size(); ++source) {
                for (std::size_t i = labels[source] + 1; i < block_end(source); ++i) {
                    for (const std::string& destination : branch_targets(trim(lines[i]))) {
                        const auto found = block_ids.find(destination);
                        if (found != block_ids.end())
                            edges[source].push_back(found->second);
                    }
                }
            }
            for (std::size_t source = 0; source < labels.size(); ++source) {
                if (source >= header && source <= latch)
                    continue;
                if (std::find(edges[source].begin(), edges[source].end(), header) != edges[source].end() &&
                    source != preheader)
                    other_entry = true;
            }
            if (other_entry)
                continue;
            std::vector<bool> from_header(labels.size(), false), to_latch(labels.size(), false);
            std::vector<std::size_t> pending{header};
            while (!pending.empty()) {
                const std::size_t node = pending.back();
                pending.pop_back();
                if (node < header || node > latch || from_header[node])
                    continue;
                from_header[node] = true;
                for (std::size_t next : edges[node])
                    pending.push_back(next);
            }
            for (std::size_t node = header; node <= latch; ++node) {
                if (!from_header[node])
                    other_entry = true;
            }
            if (other_entry)
                continue;
            to_latch[latch] = true;
            bool propagated = true;
            while (propagated) {
                propagated = false;
                for (std::size_t source = header; source <= latch; ++source) {
                    if (to_latch[source])
                        continue;
                    for (std::size_t destination : edges[source]) {
                        if (destination >= header && destination <= latch && to_latch[destination]) {
                            to_latch[source] = true;
                            propagated = true;
                            break;
                        }
                    }
                }
            }
            bool loop_region_valid = true;
            for (std::size_t node = header; node <= latch; ++node)
                if (!to_latch[node])
                    loop_region_valid = false;
            if (!loop_region_valid)
                continue;

            std::unordered_map<std::string, std::size_t> definitions;
            for (std::size_t i = 0; i < lines.size(); ++i) {
                const std::string result = lhs_name(lines[i]);
                if (!result.empty())
                    definitions[result] = block_number(lines, i);
            }
            for (std::size_t block = header; block <= latch; ++block) {
                const std::size_t end = block_end(block);
                for (std::size_t i = labels[block] + 1; i < end; ++i) {
                    const std::string result = lhs_name(lines[i]);
                    if (result.empty() || !safe.count(opcode(lines[i])) ||
                        lines[i].find("nsw") != std::string::npos ||
                        lines[i].find("nuw") != std::string::npos ||
                        lines[i].find("!dbg") != std::string::npos ||
                        lines[i].find("!llvm.loop") != std::string::npos)
                        continue;
                    bool invariant = true;
                    for (std::size_t at = lines[i].find('%'); at != std::string::npos;
                         at = lines[i].find('%', at + 1)) {
                        const std::size_t stop = at + 1;
                        if (at == lines[i].find(result))
                            continue;
                        std::size_t token_end = stop;
                        while (token_end < lines[i].size() && is_identifier_char(lines[i][token_end]))
                            ++token_end;
                        const std::string operand = lines[i].substr(at, token_end - at);
                        const auto def = definitions.find(operand);
                        if (def != definitions.end() && def->second >= header && def->second <= latch)
                            invariant = false;
                    }
                    if (!invariant)
                        continue;
                    std::size_t insertion = block_end(preheader);
                    while (insertion > labels[preheader] + 1 &&
                           trim(lines[insertion - 1]).empty())
                        --insertion;
                    if (insertion > labels[preheader] + 1 &&
                        trim(lines[insertion - 1]).rfind("br ", 0) == 0)
                        --insertion;
                    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(insertion), lines[i]);
                    lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(i + (insertion <= i ? 1 : 0)));
                    ++stats.licm;
                    return true;
                }
            }
        }
    }
    return false;
}

static bool unroll_simple_llvm_loop(std::vector<std::string>& lines, Stats& stats) {
    std::vector<std::size_t> labels;
    std::vector<std::string> names;
    std::unordered_map<std::string, std::size_t> block_ids;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const std::string name = block_name(lines[i]);
        if (!name.empty()) {
            block_ids[name] = labels.size();
            labels.push_back(i);
            names.push_back(name);
        }
    }
    if (labels.size() < 3)
        return false;
    auto block_end = [&](std::size_t id) {
        return id + 1 < labels.size() ? labels[id + 1] : lines.size();
    };

    static const std::regex phi_pair(R"(\[\s*([^,\]]+),\s*%([-a-zA-Z$._0-9]+)\s*\])");
    static const std::regex compare(
        R"(^\s*(%[-a-zA-Z$._0-9]+)\s*=\s*icmp\s+(slt|ult)\s+i[0-9]+\s+(%[-a-zA-Z$._0-9]+),\s*([0-9]+).*$)");
    static const std::regex increment(
        R"(^\s*(%[-a-zA-Z$._0-9]+)\s*=\s*add\s+(?:(?:nuw|nsw)\s+)*i[0-9]+\s+(%[-a-zA-Z$._0-9]+),\s*1(?:,.*)?$)");

    for (std::size_t loop = 1; loop + 1 < labels.size(); ++loop) {
        const std::size_t start = labels[loop];
        const std::size_t end = block_end(loop);
        bool loop_metadata = false;
        for (std::size_t i = start; i < end; ++i)
            loop_metadata = loop_metadata || lines[i].find("!llvm.loop") != std::string::npos ||
                lines[i].find("!dbg") != std::string::npos ||
                lines[i].find("blockaddress") != std::string::npos;
        if (loop_metadata)
            continue;
        std::string compare_name, induction, bound_text;
        std::size_t branch_at = lines.size();
        std::string exit_name;
        for (std::size_t i = start + 1; i < end; ++i) {
            std::smatch match;
            if (std::regex_match(lines[i], match, compare)) {
                compare_name = match[1].str();
                induction = match[3].str();
                bound_text = match[4].str();
            }
            const std::string text = trim(lines[i]);
            if (text.rfind("br i1 ", 0) == 0) {
                const std::vector<std::string> targets = branch_targets(text);
                if (targets.size() == 2 && targets[0] == names[loop]) {
                    branch_at = i;
                    exit_name = targets[1];
                }
            }
        }
        if (compare_name.empty() || branch_at == lines.size() || exit_name.empty())
            continue;
        const std::string branch_text = trim(lines[branch_at]);
        if (branch_text.find("br i1 " + compare_name + ",") == std::string::npos)
            continue;
        if (branch_text.find("label %" + names[loop]) == std::string::npos)
            continue;
        const auto exit_block = block_ids.find(exit_name);
        if (exit_block == block_ids.end())
            continue;
        bool has_exit_phi = false;
        for (std::size_t i = labels[exit_block->second] + 1; i < block_end(exit_block->second); ++i)
            has_exit_phi = has_exit_phi || opcode(lines[i]) == "phi";
        if (has_exit_phi)
            continue;

        struct PhiState {
            std::string result;
            std::string initial;
            std::string backedge;
        };
        std::vector<PhiState> states;
        for (std::size_t i = start + 1; i < end; ++i) {
            if (opcode(lines[i]) != "phi")
                continue;
            std::string initial, backedge;
            for (std::sregex_iterator it(lines[i].begin(), lines[i].end(), phi_pair), last;
                 it != last; ++it) {
                const std::string value = trim((*it)[1].str());
                const std::string predecessor = (*it)[2].str();
                if (predecessor == names[loop])
                    backedge = value;
                else
                    initial = value;
            }
            if (initial.empty() || backedge.empty()) {
                states.clear();
                break;
            }
            states.push_back({lhs_name(lines[i]), initial, backedge});
        }
        if (states.empty())
            continue;
        const auto induction_state = std::find_if(states.begin(), states.end(),
            [&](const PhiState& state) { return state.result == induction; });
        if (induction_state == states.end())
            continue;
        std::uint64_t initial_value = 0, bound = 0;
        if (!parse_integer(induction_state->initial, initial_value) ||
            !parse_integer(bound_text, bound) || initial_value > 8 || bound > 8 ||
            bound < initial_value)
            continue;

        std::string induction_update;
        for (std::size_t i = start + 1; i < branch_at; ++i) {
            std::smatch match;
            if (std::regex_match(lines[i], match, increment) &&
                match[2].str() == induction)
                induction_update = match[1].str();
        }
        if (induction_update.empty())
            continue;
        const auto induction_backedge = std::find_if(states.begin(), states.end(),
            [&](const PhiState& state) {
                return state.result == induction && trim(state.backedge) == induction_update;
            });
        if (induction_backedge == states.end())
            continue;

        std::size_t preheader = loop;
        for (std::size_t candidate = 0; candidate < loop; ++candidate) {
            for (std::size_t i = labels[candidate] + 1; i < block_end(candidate); ++i) {
                const std::vector<std::string> targets = branch_targets(trim(lines[i]));
                if (std::find(targets.begin(), targets.end(), names[loop]) != targets.end()) {
                    if (preheader != loop) {
                        preheader = loop;
                        break;
                    }
                    preheader = candidate;
                }
            }
        }
        if (preheader == loop || preheader + 1 != loop)
            continue;
        std::size_t preheader_terminator = lines.size();
        for (std::size_t i = labels[preheader] + 1; i < block_end(preheader); ++i) {
            const std::string text = trim(lines[i]);
            if (text.rfind("br ", 0) == 0)
                preheader_terminator = i;
        }
        if (preheader_terminator == lines.size())
            continue;
        const std::string preheader_branch = trim(lines[preheader_terminator]);
        const std::vector<std::string> preheader_targets = branch_targets(preheader_branch);
        if (preheader_branch.rfind("br label ", 0) != 0 ||
            preheader_targets.size() != 1 || preheader_targets[0] != names[loop] ||
            preheader_branch.find('!') != std::string::npos)
            continue;
        bool external_entry = false;
        for (std::size_t candidate = 0; candidate < labels.size(); ++candidate) {
            if (candidate == preheader || candidate == loop)
                continue;
            for (std::size_t i = labels[candidate] + 1; i < block_end(candidate); ++i) {
                const std::vector<std::string> targets = branch_targets(trim(lines[i]));
                if (std::find(targets.begin(), targets.end(), names[loop]) != targets.end())
                    external_entry = true;
            }
        }
        if (external_entry)
            continue;

        std::vector<std::string> body;
        bool safe = true;
        for (std::size_t i = start + 1; i < branch_at; ++i) {
            const std::string text = trim(lines[i]);
            if (opcode(lines[i]) == "phi" || lhs_name(lines[i]) == compare_name)
                continue;
            if (text.empty() || text.front() == ';')
                continue;
            if (lhs_name(lines[i]).empty() || !pure_instruction(lines[i])) {
                safe = false;
                break;
            }
            body.push_back(lines[i]);
        }
        if (!safe)
            continue;

        std::unordered_map<std::string, std::string> values;
        for (const PhiState& state : states)
            values[state.result] = trim(state.initial);
        std::vector<std::string> expanded;
        std::unordered_set<std::string> generated_names;
        const std::uint64_t iterations = bound - initial_value + 1;
        if (iterations > 8)
            continue;
        for (std::uint64_t iteration = 0; iteration < iterations; ++iteration) {
            std::unordered_map<std::string, std::string> next_values = values;
            for (const std::string& original : body) {
                const std::string original_result = lhs_name(original);
                std::string instruction = replace_values(original, values);
                const std::size_t equal = instruction.find('=');
                if (equal == std::string::npos)
                    continue;
                std::string cloned_result = original_result + ".pcy.unroll." +
                    std::to_string(iteration);
                unsigned unique = 0;
                while (reference_count(lines, cloned_result) != 0 ||
                       generated_names.count(cloned_result) != 0)
                    cloned_result = original_result + ".pcy.unroll." +
                        std::to_string(iteration) + "." + std::to_string(++unique);
                generated_names.insert(cloned_result);
                instruction.replace(0, equal, cloned_result);
                expanded.push_back(instruction);
                values[original_result] = cloned_result;
            }
            for (const PhiState& state : states)
                next_values[state.result] = replace_values(state.backedge, values);
            values.swap(next_values);
        }
        for (const PhiState& state : states)
            values[state.result] = trim(values[state.result]);

        const std::size_t preheader_end = block_end(preheader);
        std::size_t terminator = preheader_end;
        for (std::size_t i = labels[preheader] + 1; i < preheader_end; ++i)
            if (trim(lines[i]).rfind("br ", 0) == 0)
                terminator = i;
        if (terminator == preheader_end)
            continue;
        std::vector<std::string> output;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            if (i == terminator) {
                output.insert(output.end(), expanded.begin(), expanded.end());
                output.push_back("  br label %" + exit_name);
                continue;
            }
            if (i >= start && i < end)
                continue;
            output.push_back(replace_values(lines[i], values));
        }
        lines.swap(output);
        ++stats.unrolled;
        return true;
    }
    return false;
}

struct InlineBody {
    std::string name;
    std::vector<std::string> parameters;
    std::string instruction;
    std::string result;
};

static std::vector<std::string> split_commas(const std::string& value) {
    std::vector<std::string> result;
    std::size_t start = 0;
    int depth = 0;
    for (std::size_t i = 0; i < value.size(); ++i) {
        if (value[i] == '(' || value[i] == '[' || value[i] == '{')
            ++depth;
        else if (value[i] == ')' || value[i] == ']' || value[i] == '}')
            --depth;
        else if (value[i] == ',' && depth == 0) {
            result.push_back(trim(value.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (start < value.size())
        result.push_back(trim(value.substr(start)));
    return result;
}

static std::vector<InlineBody> find_inline_candidates(
    const std::vector<std::vector<std::string>>& functions) {
    std::vector<InlineBody> candidates;
    const std::regex signature(R"(^\s*define\s+internal\b.*?@([-a-zA-Z$._0-9]+)\((.*)\).*\{\s*$)");
    for (const auto& function : functions) {
        if (function.size() < 4)
            continue;
        std::smatch match;
        if (!std::regex_match(function.front(), match, signature))
            continue;
        InlineBody candidate;
        candidate.name = match[1].str();
        for (const std::string& parameter : split_commas(match[2].str())) {
            const std::string name = first_ssa(parameter);
            if (name.empty()) {
                candidate.parameters.clear();
                if (!trim(parameter).empty() && trim(parameter) != "...")
                    candidate.name.clear();
                break;
            }
            candidate.parameters.push_back(name);
        }
        if (candidate.name.empty())
            continue;
        std::vector<std::string> instructions;
        for (std::size_t i = 1; i + 1 < function.size(); ++i) {
            const std::string line = trim(function[i]);
            if (line.empty() || line.back() == ':' || line.front() == ';')
                continue;
            instructions.push_back(function[i]);
        }
        if (instructions.size() != 2 || !pure_instruction(instructions[0]) ||
            lhs_name(instructions[0]).empty())
            continue;
        const std::string result = lhs_name(instructions[0]);
        if (trim(instructions[1]).rfind("ret ", 0) != 0 ||
            first_ssa(instructions[1]) != result ||
            opcode(instructions[0]) == "alloca" || opcode(instructions[0]) == "phi")
            continue;
        candidate.instruction = instructions[0];
        candidate.result = result;
        candidates.push_back(std::move(candidate));
    }
    return candidates;
}

static bool inline_small_functions(std::vector<std::vector<std::string>>& functions,
                                   Stats& stats) {
    const auto candidates = find_inline_candidates(functions);
    if (candidates.empty())
        return false;
    bool changed = false;
    for (auto& function : functions) {
        for (std::string& line : function) {
            if (line.find("call ") == std::string::npos || line.find("pts_") != std::string::npos)
                continue;
            const std::string output = lhs_name(line);
            if (output.empty())
                continue;
            for (const InlineBody& candidate : candidates) {
                const std::string symbol = "@" + candidate.name + "(";
                const std::size_t at = line.find(symbol);
                if (at == std::string::npos)
                    continue;
                const std::string call_text = line.substr(line.find("call "));
                if (call_text.find("!prof") != std::string::npos ||
                    call_text.find("!range") != std::string::npos ||
                    call_text.find("!type") != std::string::npos)
                    continue;
                const std::size_t args_start = at + symbol.size();
                const std::size_t args_end = line.find(')', args_start);
                if (args_end == std::string::npos)
                    continue;
                const std::vector<std::string> args =
                    split_commas(line.substr(args_start, args_end - args_start));
                if (args.size() != candidate.parameters.size())
                    continue;
                std::unordered_map<std::string, std::string> replacements;
                for (std::size_t i = 0; i < args.size(); ++i)
                    replacements[candidate.parameters[i]] = first_ssa(args[i]).empty()
                        ? trim(args[i].substr(args[i].find_last_of(' ') == std::string::npos
                            ? 0 : args[i].find_last_of(' ') + 1))
                        : first_ssa(args[i]);
                std::string instruction = replace_values(candidate.instruction, replacements);
                const std::size_t equal = instruction.find('=');
                instruction.replace(0, equal, output);
                const std::size_t metadata = line.find(", !dbg");
                if (metadata != std::string::npos)
                    instruction += line.substr(metadata);
                line = instruction;
                ++stats.inlined;
                changed = true;
                break;
            }
        }
    }
    return changed;
}

static std::string optimize_function(std::vector<std::string> lines, Stats& stats) {
    promote_single_store_allocas(lines, stats);
    unroll_simple_llvm_loop(lines, stats);
    for (int pass = 0; pass < 3; ++pass) {
        fold_and_propagate(lines, stats);
        eliminate_common_expressions(lines, stats);
        eliminate_dead_instructions(lines, stats);
    }
    simplify_cfg(lines, stats);
    loop_invariant_code_motion(lines, stats);
    fold_and_propagate(lines, stats);
    eliminate_common_expressions(lines, stats);
    eliminate_dead_instructions(lines, stats);
    return join_lines(lines);
}

static bool optimize_llvm_ir(const std::string& input, std::string& output,
                             Stats& stats, std::string& error) {
    std::vector<std::string> lines = split_lines(input);
    std::vector<std::vector<std::string>> functions;
    struct Part {
        bool is_function;
        std::size_t function_index;
        std::string line;
    };
    std::vector<Part> parts;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (trim(lines[i]).rfind("define ", 0) != 0) {
            parts.push_back({false, 0, lines[i]});
            continue;
        }
        std::vector<std::string> function;
        bool closed = false;
        for (; i < lines.size(); ++i) {
            function.push_back(lines[i]);
            if (trim(lines[i]) == "}") {
                closed = true;
                break;
            }
        }
        if (!closed) {
            error = "LLVM IR function is missing its closing brace.";
            return false;
        }
        parts.push_back({true, functions.size(), {}});
        functions.push_back(std::move(function));
    }
    if (functions.empty()) {
        error = "Input does not contain a valid LLVM IR function.";
        return false;
    }

    inline_small_functions(functions, stats);
    output.clear();
    for (auto& function : functions)
        function = split_lines(optimize_function(std::move(function), stats));
    for (const Part& part : parts) {
        if (part.is_function)
            output += join_lines(functions[part.function_index]);
        else
            output += part.line + "\n";
    }
    return true;
}

struct SourceToken {
    std::string text;
    std::size_t begin;
    std::size_t end;
    bool number;
};

static std::size_t raw_string_end(const std::string& text, std::size_t start) {
    std::size_t quote = std::string::npos;
    for (const std::string& prefix : {std::string("R\""), std::string("u8R\""),
                                      std::string("uR\""), std::string("UR\""),
                                      std::string("LR\"")}) {
        if (text.compare(start, prefix.size(), prefix) == 0) {
            quote = start + prefix.size() - 1;
            break;
        }
    }
    if (quote == std::string::npos)
        return start;
    const std::size_t open = text.find('(', quote + 1);
    if (open == std::string::npos || open - quote > 17)
        return start;
    const std::string delimiter = text.substr(quote + 1, open - quote - 1);
    if (delimiter.find_first_of(" ()\\\t\r\n") != std::string::npos)
        return start;
    const std::string close = ")" + delimiter + "\"";
    const std::size_t end = text.find(close, open + 1);
    return end == std::string::npos ? start : end + close.size();
}

static std::vector<SourceToken> source_tokens(const std::string& source) {
    std::vector<SourceToken> tokens;
    bool line_start = true;
    for (std::size_t i = 0; i < source.size();) {
        const char c = source[i];
        if (c == '\n') {
            line_start = true;
            ++i;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            ++i;
            continue;
        }
        if (line_start && c == '#') {
            while (i < source.size()) {
                if (source[i] == '\\' && i + 1 < source.size() && source[i + 1] == '\n') {
                    i += 2;
                    continue;
                }
                if (source[i] == '\n')
                    break;
                ++i;
            }
            continue;
        }
        line_start = false;
        if (c == '/' && i + 1 < source.size() && source[i + 1] == '/') {
            while (i < source.size() && source[i] != '\n')
                ++i;
            continue;
        }
        if (c == '/' && i + 1 < source.size() && source[i + 1] == '*') {
            i += 2;
            bool crossed_line = false;
            while (i + 1 < source.size() &&
                   !(source[i] == '*' && source[i + 1] == '/')) {
                crossed_line = crossed_line || source[i] == '\n';
                ++i;
            }
            i = std::min(source.size(), i + 2);
            if (crossed_line)
                line_start = true;
            continue;
        }
        const std::size_t raw_end = raw_string_end(source, i);
        if (raw_end != i) {
            i = raw_end;
            continue;
        }
        if (c == '"' || c == '\'') {
            const char quote = c;
            ++i;
            while (i < source.size()) {
                if (source[i] == '\\' && i + 1 < source.size())
                    i += 2;
                else if (source[i++] == quote)
                    break;
            }
            continue;
        }
        const std::size_t start = i;
        const unsigned char uc = static_cast<unsigned char>(c);
        if (std::isdigit(uc)) {
            ++i;
            while (i < source.size() &&
                   std::isalnum(static_cast<unsigned char>(source[i])))
                ++i;
            const std::string token = source.substr(start, i - start);
            const bool decimal = std::all_of(token.begin(), token.end(),
                [](unsigned char ch) { return std::isdigit(ch); });
            tokens.push_back({token, start, i, decimal});
        } else if (std::isalpha(uc) || c == '_') {
            ++i;
            while (i < source.size() &&
                   (std::isalnum(static_cast<unsigned char>(source[i])) || source[i] == '_'))
                ++i;
            tokens.push_back({source.substr(start, i - start), start, i, false});
        } else {
            ++i;
            if (i < source.size() &&
                ((c == '+' && source[i] == '+') || (c == '-' && source[i] == '-') ||
                 (c == '=' && source[i] == '=') || (c == '!' && source[i] == '=') ||
                 (c == '<' && source[i] == '=') || (c == '>' && source[i] == '=')))
                ++i;
            tokens.push_back({source.substr(start, i - start), start, i, false});
        }
    }
    return tokens;
}

using XorShiftMatrix = std::array<std::uint64_t, 64>;

static std::uint64_t apply_xorshift_matrix(const XorShiftMatrix& matrix,
                                           std::uint64_t value) {
    std::uint64_t result = 0;
    for (unsigned bit = 0; bit < 64; ++bit)
        if ((value >> bit) & 1)
            result ^= matrix[bit];
    return result;
}

static XorShiftMatrix compose_xorshift_matrices(
    const XorShiftMatrix& left, const XorShiftMatrix& right) {
    XorShiftMatrix result{};
    for (unsigned bit = 0; bit < 64; ++bit)
        result[bit] = apply_xorshift_matrix(left, right[bit]);
    return result;
}

static bool is_uint64_declaration(const std::vector<SourceToken>& tokens,
                                  std::size_t name_index) {
    const bool uint64_type = name_index >= 1 &&
        tokens[name_index - 1].text == "uint64_t";
    const bool unsigned_long_long = name_index >= 3 &&
        tokens[name_index - 1].text == "long" &&
        tokens[name_index - 2].text == "long" &&
        tokens[name_index - 3].text == "unsigned";
    if (!uint64_type && !unsigned_long_long)
        return false;
    const std::size_t qualifier_start = name_index > 8 ? name_index - 8 : 0;
    for (std::size_t i = qualifier_start; i < name_index; ++i)
        if (tokens[i].text == "volatile")
            return false;
    return true;
}

static bool has_unique_uint64_declaration(
    const std::vector<SourceToken>& tokens, const std::string& name) {
    std::size_t declarations = 0;
    for (std::size_t i = 0; i < tokens.size(); ++i)
        if (tokens[i].text == name && is_uint64_declaration(tokens, i))
            ++declarations;
    return declarations == 1;
}

static bool replace_one_fixed_xorshift_loop(std::string& source, Stats& stats) {
    const std::vector<SourceToken> tokens = source_tokens(source);
    bool changed = false;
    for (std::size_t start = 0; start + 1 < tokens.size(); ++start) {
        if (tokens[start].text != "for" || tokens[start + 1].text != "(")
            continue;
        std::size_t cursor = start + 2;
        if (cursor + 3 < tokens.size() && tokens[cursor].text == "std" &&
            tokens[cursor + 1].text == ":" &&
            tokens[cursor + 2].text == ":" &&
            tokens[cursor + 3].text == "uint64_t") {
            cursor += 4;
        } else if (cursor + 2 < tokens.size() &&
                   tokens[cursor].text == "unsigned" &&
                   tokens[cursor + 1].text == "long" &&
                   tokens[cursor + 2].text == "long") {
            cursor += 3;
        } else if (tokens[cursor].text == "uint64_t") {
            ++cursor;
        } else {
            continue;
        }
        if (cursor + 12 >= tokens.size())
            continue;
        const std::string index = tokens[cursor++].text;
        if (tokens[cursor++].text != "=" || tokens[cursor++].text != "0" ||
            tokens[cursor++].text != ";" || tokens[cursor++].text != index ||
            tokens[cursor++].text != "<" || !tokens[cursor].number)
            continue;
        std::uint64_t iterations = 0;
        try {
            iterations = std::stoull(tokens[cursor++].text);
        } catch (...) {
            continue;
        }
        if (tokens[cursor++].text != ";" )
            continue;
        if (tokens[cursor].text == "++") {
            ++cursor;
            if (tokens[cursor++].text != index)
                continue;
        } else if (tokens[cursor].text == index) {
            ++cursor;
            if (tokens[cursor++].text != "++")
                continue;
        } else {
            continue;
        }
        if (tokens[cursor++].text != ")" || tokens[cursor++].text != "{")
            continue;

        if (cursor + 24 >= tokens.size())
            continue;
        const std::string state = tokens[cursor].text;
        if (state.empty() ||
            !(std::isalpha(static_cast<unsigned char>(state[0])) ||
              state[0] == '_') || state == index)
            continue;
        const std::array<std::string, 22> body = {
            state, "^", "=", state, "<", "<", "13", ";",
            state, "^", "=", state, ">", ">", "7", ";",
            state, "^", "=", state, "<", "<"
        };
        bool matches = true;
        for (std::size_t offset = 0; offset < body.size(); ++offset)
            if (tokens[cursor + offset].text != body[offset]) {
                matches = false;
                break;
            }
        if (!matches || tokens[cursor + 22].text != "17" ||
            tokens[cursor + 23].text != ";" ||
            tokens[cursor + 24].text != "}")
            continue;
        if (!has_unique_uint64_declaration(tokens, state))
            continue;

        XorShiftMatrix power{};
        for (unsigned bit = 0; bit < 64; ++bit) {
            std::uint64_t value = std::uint64_t{1} << bit;
            value ^= value << 13;
            value ^= value >> 7;
            value ^= value << 17;
            power[bit] = value;
        }
        XorShiftMatrix result{};
        for (unsigned bit = 0; bit < 64; ++bit)
            result[bit] = std::uint64_t{1} << bit;
        for (std::uint64_t count = iterations; count != 0; count >>= 1) {
            if (count & 1)
                result = compose_xorshift_matrices(power, result);
            if (count > 1)
                power = compose_xorshift_matrices(power, power);
        }

        std::array<std::uint64_t, 64> output_masks{};
        for (unsigned input_bit = 0; input_bit < 64; ++input_bit)
            for (unsigned output_bit = 0; output_bit < 64; ++output_bit)
                if ((result[input_bit] >> output_bit) & 1)
                    output_masks[output_bit] |= std::uint64_t{1} << input_bit;

        std::string replacement = state + " = ";
        for (unsigned bit = 0; bit < 64; ++bit) {
            if (bit != 0)
                replacement += " | ";
            replacement += "((0ULL + __builtin_parityll((unsigned long long)(" +
                state + " & 0x";
            static const char hex[] = "0123456789ABCDEF";
            std::string mask(16, '0');
            for (unsigned digit = 0; digit < 16; ++digit)
                mask[15 - digit] =
                    hex[(output_masks[bit] >> (digit * 4)) & 0xF];
            replacement += mask + "ULL))) << " + std::to_string(bit) + ")";
        }
        replacement += ";";
        const std::size_t end = tokens[cursor + 24].end;
        source.replace(tokens[start].begin, end - tokens[start].begin,
                       replacement);
        ++stats.xorshiftLoops;
        changed = true;
        break;
    }
    return changed;
}

static bool replace_fixed_xorshift_loops(std::string& source, Stats& stats) {
    bool changed = false;
    while (replace_one_fixed_xorshift_loop(source, stats))
        changed = true;
    return changed;
}

static int precedence(const std::string& op) {
    if (op == "*" || op == "/" || op == "%") return 3;
    if (op == "+" || op == "-") return 2;
    if (op == "<<" || op == ">>") return 1;
    return 0;
}

static bool fold_source_literals(std::string& source, Stats& stats) {
    bool any = false;
    for (int iteration = 0; iteration < 16; ++iteration) {
        const std::vector<SourceToken> tokens = source_tokens(source);
        bool changed = false;
        for (std::size_t i = 0; i + 2 < tokens.size(); ++i) {
            if (!tokens[i].number || !tokens[i + 2].number ||
                precedence(tokens[i + 1].text) == 0)
                continue;
            const int current_precedence = precedence(tokens[i + 1].text);
            if (i > 0 && precedence(tokens[i - 1].text) >= current_precedence)
                continue;
            if (i + 3 < tokens.size() &&
                precedence(tokens[i + 3].text) > current_precedence)
                continue;
            try {
                const long long left = std::stoll(tokens[i].text);
                const long long right = std::stoll(tokens[i + 2].text);
                long long value = 0;
                const std::string& op = tokens[i + 1].text;
                if (op == "+") {
                    if ((right > 0 && left > std::numeric_limits<int>::max() - right) ||
                        (right < 0 && left < std::numeric_limits<int>::min() - right))
                        continue;
                    value = left + right;
                } else if (op == "-") {
                    if ((right < 0 && left > std::numeric_limits<int>::max() + right) ||
                        (right > 0 && left < std::numeric_limits<int>::min() + right))
                        continue;
                    value = left - right;
                } else if (op == "*") {
                    if (left != 0 && (left > std::numeric_limits<int>::max() / std::max(1LL, std::llabs(right)) ||
                        left < std::numeric_limits<int>::min() / std::max(1LL, std::llabs(right))))
                        continue;
                    value = left * right;
                } else if (op == "/" && right != 0 && !(left == std::numeric_limits<int>::min() && right == -1)) {
                    value = left / right;
                } else if (op == "%" && right != 0) {
                    value = left % right;
                } else {
                    continue;
                }
                if (value < std::numeric_limits<int>::min() ||
                    value > std::numeric_limits<int>::max())
                    continue;
                source.replace(tokens[i].begin, tokens[i + 2].end - tokens[i].begin,
                               std::to_string(value));
                ++stats.constants;
                changed = any = true;
                break;
            } catch (...) {
                continue;
            }
        }
        if (!changed)
            break;
    }
    return any;
}

static std::string replace_identifier(const std::string& text, const std::string& name,
                                     const std::string& value) {
    std::string output;
    bool string = false, character = false, line_comment = false, block_comment = false;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        const char next = i + 1 < text.size() ? text[i + 1] : '\0';
        const std::size_t raw_end = raw_string_end(text, i);
        if (raw_end != i) {
            output.append(text, i, raw_end - i);
            i = raw_end;
            continue;
        }
        if (line_comment) {
            output += c;
            ++i;
            if (c == '\n') line_comment = false;
            continue;
        }
        if (block_comment) {
            output += c;
            ++i;
            if (c == '*' && next == '/') {
                output += '/';
                ++i;
                block_comment = false;
            }
            continue;
        }
        if (string || character) {
            output += c;
            ++i;
            if (c == '\\' && i < text.size())
                output += text[i++];
            else if ((string && c == '"') || (character && c == '\''))
                string = character = false;
            continue;
        }
        if (c == '/' && next == '/') {
            output += "//"; i += 2; line_comment = true; continue;
        }
        if (c == '/' && next == '*') {
            output += "/*"; i += 2; block_comment = true; continue;
        }
        if (c == '"') { output += c; ++i; string = true; continue; }
        if (c == '\'') { output += c; ++i; character = true; continue; }
        if ((std::isalpha(static_cast<unsigned char>(c)) || c == '_')) {
            std::size_t end = i + 1;
            while (end < text.size() &&
                   (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '_'))
                ++end;
            const std::string token = text.substr(i, end - i);
            output += token == name ? value : token;
            i = end;
            continue;
        }
        output += c;
        ++i;
    }
    return output;
}

static bool has_unique_scalar_declaration(const std::string& source,
                                          const std::string& name,
                                          bool require_const_int) {
    const std::vector<SourceToken> tokens = source_tokens(source);
    const std::unordered_set<std::string> scalar_types = {
        "bool", "char", "short", "int", "long", "float", "double"
    };
    std::size_t declarations = 0;
    bool matching_declaration = false;
    for (std::size_t i = 1; i < tokens.size(); ++i) {
        if (tokens[i].text != name || !scalar_types.count(tokens[i - 1].text))
            continue;
        const std::size_t type = i - 1;
        const bool scalar = i + 1 < tokens.size() &&
            (tokens[i + 1].text == "=" || tokens[i + 1].text == ";" ||
             tokens[i + 1].text == "," || tokens[i + 1].text == ")");
        if (!scalar)
            continue;
        ++declarations;
        const bool const_int = type > 0 && tokens[type].text == "int" &&
            tokens[type - 1].text == "const" && i + 2 < tokens.size() &&
            tokens[i + 1].text == "=" && tokens[i + 2].number;
        matching_declaration = matching_declaration || (require_const_int && const_int) ||
            (!require_const_int);
    }
    return declarations == 1 && matching_declaration;
}

static bool has_unique_double_declaration(const std::string& source,
                                          const std::string& name) {
    const std::vector<SourceToken> tokens = source_tokens(source);
    std::size_t declarations = 0;
    for (std::size_t i = 1; i < tokens.size(); ++i) {
        if (tokens[i].text == name &&
            (tokens[i - 1].text == "double" || tokens[i - 1].text == "float") &&
            i + 1 < tokens.size() &&
            (tokens[i + 1].text == "=" || tokens[i + 1].text == ";" ||
             tokens[i + 1].text == "," || tokens[i + 1].text == ")")) {
            const std::size_t type = i - 1;
            if ((type > 0 && tokens[type - 1].text == "volatile") ||
                (type > 1 && tokens[type - 2].text == "volatile"))
                return false;
            ++declarations;
            if (tokens[i - 1].text != "double")
                return false;
        }
    }
    return declarations == 1;
}

static bool reduce_float_arithmetic_series(std::string& source, Stats& stats) {
    static const std::regex loop(
        R"(for\s*\(\s*int\s+([A-Za-z_][A-Za-z_0-9]*)\s*=\s*0\s*;\s*\1\s*<\s*([A-Za-z_][A-Za-z_0-9]*|[0-9]+)\s*;\s*(?:\+\+\s*\1|\1\s*\+\+)\s*\))");
    static const std::regex accumulation(
        R"(^\s*([A-Za-z_][A-Za-z_0-9]*)\s*\+=\s*([A-Za-z_][A-Za-z_0-9]*)\s*\*\s*([0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)\s*;\s*$)");
    bool changed = false;
    std::smatch match;
    std::string::const_iterator search = source.cbegin();
    while (std::regex_search(search, source.cend(), match, loop)) {
        const std::size_t start = static_cast<std::size_t>(
            match.position(0) + (search - source.cbegin()));
        const std::size_t header_end = start + static_cast<std::size_t>(match.length(0));
        const std::string index = match[1].str();
        const std::string bound = match[2].str();
        const std::vector<SourceToken> tokens = source_tokens(source);
        const bool code_for = std::any_of(tokens.begin(), tokens.end(),
            [&](const SourceToken& token) {
                return token.text == "for" && token.begin == start;
            });
        if (!code_for || (!std::isdigit(static_cast<unsigned char>(bound[0])) &&
                          !has_unique_scalar_declaration(source, bound, true))) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(header_end);
            continue;
        }

        std::size_t body_start = header_end;
        while (body_start < source.size() &&
               std::isspace(static_cast<unsigned char>(source[body_start])))
            ++body_start;
        if (body_start >= source.size() || source[body_start] == '{') {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(header_end);
            continue;
        }
        const std::size_t semicolon = source.find(';', body_start);
        if (semicolon == std::string::npos)
            break;
        const std::size_t end = semicolon + 1;
        const std::string body = source.substr(body_start, end - body_start);
        std::smatch operation;
        if (!std::regex_match(body, operation, accumulation) ||
            operation[2].str() != index ||
            !has_unique_double_declaration(source, operation[1].str())) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(end);
            continue;
        }

        const std::string accumulator = operation[1].str();
        const std::string constant = operation[3].str();
        const std::string formula =
            "if (" + bound + " > 0) {\n" + accumulator +
            " += (static_cast<double>(" + bound + ") * (" + bound +
            " - 1) * 0.5) * " + constant + ";\n}\n";
        source.replace(start, end - start, formula);
        ++stats.seriesReduced;
        changed = true;
        search = source.cbegin() + static_cast<std::ptrdiff_t>(start + formula.size());
    }
    return changed;
}

static bool unroll_scalar_accumulation_loops(std::string& source, Stats& stats) {
    constexpr unsigned factor = 16;
    static const std::regex loop(
        R"(for\s*\(\s*int\s+([A-Za-z_][A-Za-z_0-9]*)\s*=\s*0\s*;\s*\1\s*<\s*([A-Za-z_][A-Za-z_0-9]*|[0-9]+)\s*;\s*(?:\+\+\s*\1|\1\s*\+\+)\s*\))");
    static const std::regex variable_first(
        R"(^\s*([A-Za-z_][A-Za-z_0-9]*)\s*\+=\s*([A-Za-z_][A-Za-z_0-9]*)\s*\*\s*([0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?[fFlL]?)\s*;\s*$)");
    static const std::regex literal_first(
        R"(^\s*([A-Za-z_][A-Za-z_0-9]*)\s*\+=\s*([0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?[fFlL]?)\s*\*\s*([A-Za-z_][A-Za-z_0-9]*)\s*;\s*$)");
    bool changed = false;
    std::smatch match;
    std::string::const_iterator search = source.cbegin();
    while (std::regex_search(search, source.cend(), match, loop)) {
        const std::size_t start = static_cast<std::size_t>(
            match.position(0) + (search - source.cbegin()));
        const std::size_t header_end = start + static_cast<std::size_t>(match.length(0));
        const std::vector<SourceToken> tokens = source_tokens(source);
        const bool code_for = std::any_of(tokens.begin(), tokens.end(),
            [&](const SourceToken& token) {
                return token.text == "for" && token.begin == start;
            });
        const std::string index = match[1].str();
        const std::string bound = match[2].str();
        if (!bound.empty() && std::isdigit(static_cast<unsigned char>(bound[0]))) {
            try {
                const unsigned long long count = std::stoull(bound);
                if (count <= factor ||
                    count > static_cast<unsigned long long>(std::numeric_limits<int>::max())) {
                    search = source.cbegin() + static_cast<std::ptrdiff_t>(header_end);
                    continue;
                }
            } catch (...) {
                search = source.cbegin() + static_cast<std::ptrdiff_t>(header_end);
                continue;
            }
        }
        if (!code_for || (!std::isdigit(static_cast<unsigned char>(bound[0])) &&
                          !has_unique_scalar_declaration(source, bound, true))) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(header_end);
            continue;
        }

        std::size_t body_start = header_end;
        while (body_start < source.size() &&
               std::isspace(static_cast<unsigned char>(source[body_start])))
            ++body_start;
        if (body_start >= source.size() || source[body_start] == '{') {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(header_end);
            continue;
        }
        const std::size_t semicolon = source.find(';', body_start);
        if (semicolon == std::string::npos) {
            break;
        }
        const std::size_t end = semicolon + 1;
        const std::string body = source.substr(body_start, end - body_start);
        std::smatch accumulation;
        std::string accumulator;
        bool matches = false;
        if (std::regex_match(body, accumulation, variable_first) &&
            accumulation[2].str() == index) {
            accumulator = accumulation[1].str();
            matches = true;
        } else if (std::regex_match(body, accumulation, literal_first) &&
                   accumulation[3].str() == index) {
            accumulator = accumulation[1].str();
            matches = true;
        }
        if (!matches || accumulator == index ||
            !has_unique_scalar_declaration(source, accumulator, false)) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(end);
            continue;
        }

        std::string replacement = "{\nint " + index + " = 0;\n";
        replacement += "for (; " + index + " < " + bound + " && " + bound + " - " +
            index + " >= " + std::to_string(factor) + "; " + index + " += " +
            std::to_string(factor) + ") {\n";
        for (unsigned offset = 0; offset < factor; ++offset) {
            const std::string value = offset == 0 ? index :
                "(" + index + " + " + std::to_string(offset) + ")";
            replacement += "{\n" + replace_identifier(body, index, value) + "\n}\n";
        }
        replacement += "}\nfor (; " + index + " < " + bound + "; ++" + index + ") {\n";
        replacement += body + "\n}\n}\n";
        source.replace(start, end - start, replacement);
        ++stats.unrolled;
        changed = true;
        search = source.cbegin() + static_cast<std::ptrdiff_t>(start + replacement.size());
    }
    return changed;
}

static bool unroll_fixed_source_loops(std::string& source, Stats& stats) {
    static const std::regex loop(
        R"(for\s*\(\s*(?:int|unsigned|long)\s+([A-Za-z_][A-Za-z_0-9]*)\s*=\s*0\s*;\s*\1\s*<\s*([0-9]+)\s*;\s*(?:\+\+\s*\1|\1\s*\+\+)\s*\)\s*\{)");
    bool changed = false;
    std::smatch match;
    std::string::const_iterator search = source.cbegin();
    while (std::regex_search(search, source.cend(), match, loop)) {
        const std::size_t start = static_cast<std::size_t>(match.position(0) + (search - source.cbegin()));
        const std::size_t body_start = start + static_cast<std::size_t>(match.length(0));
        int depth = 1;
        std::size_t end = body_start;
        bool quoted = false, character = false, line_comment = false, block_comment = false;
        for (; end < source.size() && depth > 0; ++end) {
            const char c = source[end];
            const char next = end + 1 < source.size() ? source[end + 1] : '\0';
            const std::size_t raw_end = raw_string_end(source, end);
            if (raw_end != end) {
                end = raw_end - 1;
                continue;
            }
            if (line_comment) {
                if (c == '\n') line_comment = false;
                continue;
            }
            if (block_comment) {
                if (c == '*' && next == '/') { block_comment = false; ++end; }
                continue;
            }
            if (quoted || character) {
                if (c == '\\') { ++end; continue; }
                if ((quoted && c == '"') || (character && c == '\'')) quoted = character = false;
                continue;
            }
            if (c == '/' && next == '/') { line_comment = true; ++end; }
            else if (c == '/' && next == '*') { block_comment = true; ++end; }
            else if (c == '"') quoted = true;
            else if (c == '\'') character = true;
            else if (c == '{') ++depth;
            else if (c == '}') --depth;
        }
        if (depth != 0)
            break;
        unsigned long long parsed_count = 0;
        try {
            parsed_count = std::stoull(match[2].str());
        } catch (...) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(end);
            continue;
        }
        if (parsed_count > 8) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(end);
            continue;
        }
        const unsigned count = static_cast<unsigned>(parsed_count);
        const std::string variable = match[1].str();
        const std::string body = source.substr(body_start, end - body_start - 1);
        const std::vector<SourceToken> all_tokens = source_tokens(source);
        const bool code_for = std::any_of(all_tokens.begin(), all_tokens.end(),
            [&](const SourceToken& token) {
                return token.text == "for" && token.begin == start;
            });
        if (!code_for) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(end);
            continue;
        }
        const std::vector<SourceToken> body_tokens = source_tokens(body);
        bool address_escapes = false;
        for (std::size_t i = 0; i + 1 < body_tokens.size(); ++i)
            if (body_tokens[i].text == "&" && body_tokens[i + 1].text == variable)
                address_escapes = true;
        if (body.find("break") != std::string::npos ||
            body.find("continue") != std::string::npos ||
            body.find("goto") != std::string::npos ||
            body.find("for") != std::string::npos ||
            body.find("while") != std::string::npos ||
            body.find("sizeof") != std::string::npos ||
            address_escapes) {
            search = source.cbegin() + static_cast<std::ptrdiff_t>(end);
            continue;
        }
        std::string replacement;
        for (unsigned i = 0; i < count; ++i)
            replacement += "{\n" + replace_identifier(body, variable, std::to_string(i)) + "\n}\n";
        source.replace(start, end - start, replacement);
        ++stats.unrolled;
        changed = true;
        search = source.cbegin() + static_cast<std::ptrdiff_t>(start + replacement.size());
    }
    return changed;
}

static bool parse_options(int argc, wchar_t** argv, Options& options, std::string& error) {
    bool forwarding_zig_args = false;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (forwarding_zig_args) {
            options.zig_args.push_back(arg);
        } else if (arg == L"--") {
            forwarding_zig_args = true;
        } else if (arg == L"--help" || arg == L"-h") {
            options.help = true;
        } else if (arg == L"--stats" || arg == L"-stats" ||
                   arg == L"-v" || arg == L"--verbose") {
            options.stats = true;
            options.verbose = arg == L"-v" || arg == L"--verbose";
        } else if (arg == L"-S") {
            options.llvmMode = true;
        } else if (arg == L"-o") {
            if (++i >= argc) { error = "missing value after -o"; return false; }
            options.output = argv[i];
        } else if (arg.rfind(L"-mtriple=", 0) == 0 || arg.rfind(L"-mcpu=", 0) == 0 ||
                   arg.rfind(L"-passes=", 0) == 0 || arg.rfind(L"-polly-vectorizer=", 0) == 0 ||
                   arg.rfind(L"-polly-omp-backend=", 0) == 0 ||
                   arg.rfind(L"-load-pass-plugin=", 0) == 0 ||
                   arg.rfind(L"-profile-file=", 0) == 0 || arg == L"-polly" ||
                   arg == L"-polly-parallel" || arg == L"-pgo-kind=pgo-instr-use-pipeline") {
            continue;
        } else if (!arg.empty() && arg[0] == L'-') {
            error = "unsupported option: " + std::string(arg.begin(), arg.end());
            return false;
        } else if (options.input.empty()) {
            options.input = arg;
        } else {
            error = "unexpected extra positional argument";
            return false;
        }
    }
    if (options.help)
        return true;
    if (options.input.empty() || options.output.empty()) {
        error = "input and -o output are required";
        return false;
    }
    const std::wstring original_extension = options.input.extension().wstring();
    std::wstring extension = original_extension;
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    options.llvmMode = options.llvmMode || extension == L".ll";
    if (options.llvmMode && extension != L".ll") {
        error = "LLVM IR mode requires a .ll input file";
        return false;
    }
    std::wstring output_extension = options.output.extension().wstring();
    std::transform(output_extension.begin(), output_extension.end(),
        output_extension.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    options.exeOutput = output_extension == L".exe";
    if (options.exeOutput) {
        if (original_extension == L".C" || extension == L".cc" ||
                   extension == L".cpp" ||
                   extension == L".cxx" || extension == L".c++") {
            options.cppInput = true;
        } else if (extension == L".c") {
            options.cppInput = false;
        } else {
            error = "Zig executable output requires a .c, .cc, .cpp, .cxx, or .c++ input";
            return false;
        }
    } else if (!options.zig_args.empty()) {
        error = "compiler arguments after '--' require .exe output";
        return false;
    }
    if (options.exeOutput && options.llvmMode) {
        error = "LLVM IR input cannot be emitted as an executable";
        return false;
    }
    return true;
}

static void print_help() {
    std::cout << "PCY - standalone source and LLVM IR optimizer\n\n"
              << "Usage:\n"
              << "  pcy input.ll -S -o output.ll [-mtriple=... -mcpu=... -passes=...]\n"
              << "  pcy input.cpp -o output.cpp [--stats]\n"
              << "  pcy input.c -o output.exe [--stats] [-- zig-args...]\n"
              << "  pcy input.cpp -o output.exe [--stats] [-- zig-args...]\n\n"
              << "Maximum built-in source optimizations are always enabled; floating-point rounding may change.\n"
              << "Executable output uses Zig (zig cc for C, zig c++ for C++17); set PCY_ZIG to override zig.exe.\n";
}

static void print_stats(const Stats& stats) {
    std::cout << "PCY: " << stats.constants << " constant folded, "
              << stats.allocas << " allocas promoted, " << stats.dead
              << " dead instructions removed, " << stats.cse
              << " common expressions reused, " << stats.branches
              << " branches simplified, " << stats.blocks
              << " unreachable blocks removed, " << stats.inlined
              << " functions inlined, " << stats.licm
              << " loop invariants moved, " << stats.unrolled
              << " loops unrolled, " << stats.xorshiftLoops
              << " fixed xorshift loops reduced, " << stats.seriesReduced
              << " floating-point series reduced.\n";
}

static std::wstring quote_windows_argument(const std::wstring& argument) {
    std::wstring quoted = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t character : argument) {
        if (character == L'\\') {
            ++backslashes;
        } else if (character == L'"') {
            quoted.append(backslashes * 2 + 1, L'\\');
            quoted.push_back(L'"');
            backslashes = 0;
        } else {
            quoted.append(backslashes, L'\\');
            quoted.push_back(character);
            backslashes = 0;
        }
    }
    quoted.append(backslashes * 2, L'\\');
    quoted.push_back(L'"');
    return quoted;
}

static int compile_with_zig(const std::string& source, const fs::path& input,
                            const fs::path& output, bool cpp_input,
                            const std::vector<std::wstring>& extra_args,
                            std::string& error) {
    std::error_code fs_error;
    const fs::path temporary_directory = fs::temp_directory_path(fs_error);
    if (fs_error) {
        error = "cannot locate the temporary directory: " + fs_error.message();
        return 5;
    }

    fs::path temporary_source;
    HANDLE source_file = INVALID_HANDLE_VALUE;
    const std::wstring source_extension = cpp_input ? L".cpp" : L".c";
    for (unsigned attempt = 0; attempt < 32; ++attempt) {
        temporary_source = temporary_directory /
            (L"pcy-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
             std::to_wstring(GetTickCount64()) + L"-" +
             std::to_wstring(attempt) + source_extension);
        source_file = CreateFileW(temporary_source.c_str(), GENERIC_WRITE, 0,
            nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (source_file != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_FILE_EXISTS) {
            error = "cannot create temporary source file (Windows error " +
                std::to_string(GetLastError()) + ")";
            return 5;
        }
    }
    if (source_file == INVALID_HANDLE_VALUE) {
        error = "cannot create a unique temporary source file";
        return 5;
    }

    std::size_t source_offset = 0;
    while (source_offset < source.size()) {
        const DWORD chunk_size = static_cast<DWORD>(std::min<std::size_t>(
            source.size() - source_offset, MAXDWORD));
        DWORD bytes_written = 0;
        if (!WriteFile(source_file, source.data() + source_offset, chunk_size,
                       &bytes_written, nullptr) || bytes_written == 0) {
            const DWORD write_error = GetLastError();
            CloseHandle(source_file);
            DeleteFileW(temporary_source.c_str());
            error = "cannot write temporary source file (Windows error " +
                std::to_string(write_error) + ")";
            return 5;
        }
        source_offset += bytes_written;
    }
    CloseHandle(source_file);

    if (!output.parent_path().empty())
        fs::create_directories(output.parent_path(), fs_error);
    if (fs_error) {
        DeleteFileW(temporary_source.c_str());
        error = "cannot create output directory: " + fs_error.message();
        return 4;
    }

    std::wstring zig_executable = L"zig.exe";
    const DWORD zig_path_size = GetEnvironmentVariableW(L"PCY_ZIG", nullptr, 0);
    if (zig_path_size != 0) {
        std::vector<wchar_t> zig_path(zig_path_size);
        const DWORD copied = GetEnvironmentVariableW(
            L"PCY_ZIG", zig_path.data(), zig_path_size);
        if (copied != 0 && copied < zig_path_size)
            zig_executable.assign(zig_path.data(), copied);
    }

    std::vector<std::wstring> arguments = {
        zig_executable,
        cpp_input ? L"c++" : L"cc",
        cpp_input ? L"-std=c++17" : L"-std=c17",
        L"-O3",
        L"-g0"
    };
    arguments.push_back(L"-I");
    arguments.push_back(input.parent_path().empty()
        ? L"." : input.parent_path().wstring());
    arguments.insert(arguments.end(), extra_args.begin(), extra_args.end());
    arguments.push_back(temporary_source.wstring());
    arguments.push_back(L"-o");
    arguments.push_back(output.wstring());

    std::wstring command_line;
    for (const std::wstring& argument : arguments) {
        if (!command_line.empty())
            command_line.push_back(L' ');
        command_line += quote_windows_argument(argument);
    }
    std::vector<wchar_t> mutable_command_line(command_line.begin(),
                                               command_line.end());
    mutable_command_line.push_back(L'\0');

    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    const HANDLE standard_input = GetStdHandle(STD_INPUT_HANDLE);
    const HANDLE standard_output = GetStdHandle(STD_OUTPUT_HANDLE);
    const HANDLE standard_error = GetStdHandle(STD_ERROR_HANDLE);
    const bool valid_standard_handles =
        standard_input != nullptr && standard_input != INVALID_HANDLE_VALUE &&
        standard_output != nullptr && standard_output != INVALID_HANDLE_VALUE &&
        standard_error != nullptr && standard_error != INVALID_HANDLE_VALUE;
    if (valid_standard_handles) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = standard_input;
        startup.hStdOutput = standard_output;
        startup.hStdError = standard_error;
    }

    PROCESS_INFORMATION process = {};
    const BOOL created = CreateProcessW(
        zig_executable.c_str(), mutable_command_line.data(), nullptr, nullptr,
        TRUE, 0, nullptr, nullptr, &startup, &process);
    if (!created) {
        const DWORD launch_error = GetLastError();
        DeleteFileW(temporary_source.c_str());
        error = "cannot start Zig compiler. Install Zig or set PCY_ZIG "
            "(Windows error " + std::to_string(launch_error) + ")";
        return 5;
    }

    const DWORD wait_result = WaitForSingleObject(process.hProcess, INFINITE);
    DWORD compiler_exit_code = 5;
    if (wait_result == WAIT_OBJECT_0) {
        if (!GetExitCodeProcess(process.hProcess, &compiler_exit_code))
            compiler_exit_code = 5;
    } else {
        error = "failed while waiting for Zig compiler (Windows error " +
            std::to_string(GetLastError()) + ")";
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    DeleteFileW(temporary_source.c_str());

    if (compiler_exit_code != 0 && error.empty())
        error = "Zig compiler exited with code " +
            std::to_string(compiler_exit_code);
    return static_cast<int>(compiler_exit_code);
}

int wmain(int argc, wchar_t** argv) {
    Options options;
    std::string error;
    if (!parse_options(argc, argv, options, error)) {
        std::cerr << "PCY: " << error << "\n";
        return 2;
    }
    if (options.help) {
        print_help();
        return 0;
    }

    std::ifstream input(options.input, std::ios::binary);
    if (!input) {
        std::wcerr << L"PCY: cannot open input: " << options.input.wstring() << L"\n";
        return 2;
    }
    const std::string source((std::istreambuf_iterator<char>(input)),
                             std::istreambuf_iterator<char>());
    std::string optimized;
    Stats stats;
    if (options.llvmMode) {
        if (!optimize_llvm_ir(source, optimized, stats, error)) {
            std::cerr << "PCY: " << error << "\n";
            return 3;
        }
    } else {
        optimized = source;
        replace_fixed_xorshift_loops(optimized, stats);
        reduce_float_arithmetic_series(optimized, stats);
        unroll_scalar_accumulation_loops(optimized, stats);
        unroll_fixed_source_loops(optimized, stats);
        fold_source_literals(optimized, stats);
    }

    if (options.exeOutput) {
        const int compiler_exit_code = compile_with_zig(
            optimized, options.input, options.output, options.cppInput,
            options.zig_args, error);
        if (compiler_exit_code != 0) {
            std::cerr << "PCY: Zig compilation failed: " << error << "\n";
            return compiler_exit_code;
        }
        if (options.stats || options.verbose)
            print_stats(stats);
        return 0;
    }

    const fs::path parent = options.output.parent_path();
    std::error_code fs_error;
    if (!parent.empty())
        fs::create_directories(parent, fs_error);
    if (fs_error) {
        std::cerr << "PCY: cannot create output directory: " << fs_error.message() << "\n";
        return 4;
    }
    std::ofstream output(options.output, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::wcerr << L"PCY: cannot open output: " << options.output.wstring() << L"\n";
        return 4;
    }
    output.write(optimized.data(), static_cast<std::streamsize>(optimized.size()));
    if (!output) {
        std::wcerr << L"PCY: failed writing output: " << options.output.wstring() << L"\n";
        return 4;
    }
    if (options.stats || options.verbose)
        print_stats(stats);
    return 0;
}
