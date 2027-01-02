/* Random expressions for std.Expr: what the optimizer makes of one must give the same result as the
   expression as it was written.

     expr_fuzz [seconds] [seed]   defaults 30, time based

   This is the compiler in src/core/expr/expr.cpp alone, which the CPU and the GPU filter share. Every
   expression is compiled with and without optimizing, and both lists of instructions are run here in
   double precision, for a few values of x, y and z. The JIT, the shaders and the filter itself have
   no part in it.

   A third of the expressions are sums and another third products, powers and roots, which is what the
   optimizer rewrites the most. The rest use every operator. An expression it gives up on counts as
   wrong as well, if there are values it can be computed for.

   Values that prove nothing are left out:

     - outside of what the documentation allows, or a clip ever has: a division by zero, the root or
       the logarithm of something negative, a negative number to a power other than a constant whole
       one, anything huge or tiny
     - zero to a power that isn't positive, as the optimizer takes zero to any power for zero
     - results that hang on the last digits: comparisons of values that are almost the same, as in
       "x log exp x <", and conditions that are almost zero. Where the two results differ, both are
       also computed again with the values on the way off by a millionth, and it only counts when
       that changes neither

   Prints the shortest expressions that went wrong, which can be given to std.Expr as they are. */
#include "../src/core/expr/expr.cpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace {

using expr::ComparisonType;
using expr::ExprInstruction;
using expr::ExprOpType;
using expr::FMAType;

/* Not std::uniform_int_distribution, which draws differently in every standard library. */
int draw(std::mt19937 &rng, int count) {
    return static_cast<int>(rng() % static_cast<unsigned>(count));
}

template<size_t N>
const char *pick(std::mt19937 &rng, const char *const (&list)[N]) {
    return list[draw(rng, static_cast<int>(N))];
}

enum Style {
    Sums,
    Powers,
    Everything,
    NumStyles
};

std::string makeExpression(std::mt19937 &rng, Style style) {
    static const char *const variables[] = { "x", "y", "z" };
    static const char *const constants[] = { "0", "1", "2", "3", "-1", "0.5", "4", "-2.5" };
    static const char *const sumOps[] = { "+", "-" };
    static const char *const powerOps[] = { "*", "*", "*", "/", "+", "-", "-" };
    static const char *const allOps[] = { "+", "-", "*", "/", "+", "-", "*", "/", "max", "min", "pow", "<", ">", "=", ">=", "<=", "and", "or", "xor" };
    static const char *const powers[] = { "sqrt", "sqrt", "0.5 pow", "2 pow", "3 pow", "1.5 pow", "-1 pow", "abs" };
    static const char *const functions[] = { "abs", "sqrt", "exp", "log", "sin", "cos", "not" };

    std::string text;
    const auto add = [&text](const char *token) { text += text.empty() ? "" : " "; text += token; };
    const auto addBinary = [&] { add(style == Sums ? pick(rng, sumOps) : style == Powers ? pick(rng, powerOps) : pick(rng, allOps)); };

    const int length = 3 + draw(rng, 12);
    int depth = 0;
    for (int i = 0; i < length; i++) {
        const int kind = draw(rng, 100);
        if (!depth || (kind < 42 && depth < 6)) {
            add(draw(rng, 3) ? pick(rng, variables) : pick(rng, constants));
            depth++;
        } else if (kind < 50 && depth < 6) {
            add(depth > 1 && draw(rng, 3) == 0 ? "dup1" : "dup");
            depth++;
        } else if (kind < 54 && depth > 1) {
            add("swap");
        } else if (kind < 64 && style != Sums) {
            add(style == Powers ? pick(rng, powers) : pick(rng, functions));
        } else if (kind < 68 && style == Everything && depth > 2) {
            add("?");
            depth -= 2;
        } else if (depth > 1) {
            addBinary();
            depth--;
        }
    }
    for (; depth > 1; depth--)
        addBinary();
    return text;
}

/* Whether two values may only differ because of rounding. */
bool almostSame(double a, double b) {
    return a != b && std::fabs(a - b) <= 1e-5 * (1 + std::fabs(a) + std::fabs(b));
}

/* Runs the instructions, and returns false when these inputs prove nothing. What they may not do is
   only checked for the expression as it was written, as the optimizer's has to cope with them. With
   noise the values on the way are off by a millionth, up or down at random. */
bool compute(const std::vector<ExprInstruction> &code, const double *inputs, bool check, bool noise, std::mt19937 &rng, double &result) {
    static std::vector<double> values;
    static std::vector<char> isConstant;
    values.assign(code.size() + 1, 0);
    isConstant.assign(code.size() + 1, 0);
    const auto truth = [](bool b) { return b ? 1.0 : 0.0; };

    for (const ExprInstruction &insn : code) {
        const double a = insn.src1 >= 0 ? values[insn.src1] : 0;
        const double b = insn.src2 >= 0 ? values[insn.src2] : 0;
        const double c = insn.src3 >= 0 ? values[insn.src3] : 0;
        double value = 0;
        bool rounded = true; /* not exact, so noise applies */

        switch (insn.op.type) {
        case ExprOpType::MEM_LOAD_F32: value = inputs[insn.op.imm.u]; rounded = false; break;
        case ExprOpType::CONSTANT: value = insn.op.imm.f; rounded = false; break;
        case ExprOpType::ADD: value = a + b; break;
        case ExprOpType::SUB: value = a - b; break;
        case ExprOpType::MUL: value = a * b; break;
        case ExprOpType::DIV: value = a / b; break;
        case ExprOpType::FMA:
            switch (static_cast<FMAType>(insn.op.imm.u)) {
            case FMAType::FMADD: value = b * c + a; break;
            case FMAType::FMSUB: value = b * c - a; break;
            case FMAType::FNMADD: value = -(b * c) + a; break;
            case FMAType::FNMSUB: value = -(b * c) - a; break;
            }
            break;
        case ExprOpType::SQRT:
            if (check && a < 0)
                return false;
            value = std::sqrt(std::max(a, 0.0)); /* as the filter does */
            break;
        case ExprOpType::POW:
            if (check && (a == 0 ? b <= 0 : a < 0 && !(isConstant[insn.src2] && b == std::floor(b))))
                return false;
            value = std::pow(a, b);
            break;
        case ExprOpType::EXP: value = std::exp(a); break;
        case ExprOpType::LOG:
            if (check && a <= 0)
                return false;
            value = std::log(a);
            break;
        case ExprOpType::SIN: value = std::sin(a); break;
        case ExprOpType::COS: value = std::cos(a); break;
        case ExprOpType::ABS: value = std::fabs(a); rounded = false; break;
        case ExprOpType::NEG: value = -a; rounded = false; break;
        case ExprOpType::MAX: value = std::max(a, b); rounded = false; break;
        case ExprOpType::MIN: value = std::min(a, b); rounded = false; break;
        case ExprOpType::CMP:
            if (almostSame(a, b))
                return false;
            rounded = false;
            switch (static_cast<ComparisonType>(insn.op.imm.u)) {
            case ComparisonType::EQ: value = truth(a == b); break;
            case ComparisonType::LT: value = truth(a < b); break;
            case ComparisonType::LE: value = truth(a <= b); break;
            case ComparisonType::NEQ: value = truth(a != b); break;
            case ComparisonType::NLT: value = truth(a >= b); break;
            case ComparisonType::NLE: value = truth(a > b); break;
            }
            break;
        case ExprOpType::AND:
        case ExprOpType::OR:
        case ExprOpType::XOR:
            if (almostSame(a, 0) || almostSame(b, 0))
                return false;
            value = truth(insn.op.type == ExprOpType::AND ? a > 0 && b > 0 : insn.op.type == ExprOpType::OR ? a > 0 || b > 0 : (a > 0) != (b > 0));
            rounded = false;
            break;
        case ExprOpType::NOT:
        case ExprOpType::TERNARY:
            if (almostSame(a, 0))
                return false;
            value = insn.op.type == ExprOpType::NOT ? truth(!(a > 0)) : a > 0 ? b : c;
            rounded = false;
            break;
        case ExprOpType::MEM_STORE_F32: result = a; return true;
        default:
            printf("FAILED: instruction %d can't be run\n", static_cast<int>(insn.op.type));
            exit(1);
        }

        if (check && (!std::isfinite(value) || std::fabs(value) > 1e6 || (value != 0 && std::fabs(value) < 1e-6)))
            return false;
        if (noise && rounded)
            value *= 1 + (rng() & 1 ? 1e-6 : -1e-6);
        values[insn.dst] = value;
        isConstant[insn.dst] = insn.op.type == ExprOpType::CONSTANT;
    }
    printf("FAILED: no result\n");
    exit(1);
}

bool same(double value, double expected) {
    return std::fabs(value - expected) <= 1e-3 * (1 + std::fabs(expected)); /* false for NaN */
}

/* Whether the last digits of the values on the way decide about the result. */
bool isUnstable(const std::vector<ExprInstruction> &code, const double *inputs, bool check, double result, std::mt19937 &rng) {
    for (int i = 0; i < 32; i++) {
        double value = 0;
        if (!compute(code, inputs, check, true, rng, value) || !same(value, result))
            return true;
    }
    return false;
}

struct Failure {
    std::string text;
    std::string what;
};

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const double seconds = argc > 1 ? atof(argv[1]) : 30;
    const unsigned seed = argc > 2 ? static_cast<unsigned>(strtoul(argv[2], nullptr, 10)) : static_cast<unsigned>(std::chrono::system_clock::now().time_since_epoch().count() / 1000);
    printf("expr_fuzz: %g s, seed %u\n", seconds, seed);

    VSVideoInfo vi = {};
    vi.format.colorFamily = cfGray;
    vi.format.sampleType = stFloat;
    vi.format.bitsPerSample = 32;
    vi.format.bytesPerSample = 4;
    vi.format.numPlanes = 1;
    const VSVideoInfo *const clips[] = { &vi, &vi, &vi };
    /* different, equal, whole and not, below and above one */
    static const double inputs[][3] = { { 1.5, 2, 3 }, { 0.25, 7, 2 }, { 3, 3, 1 }, { 20, 7, 0.5 }, { 2, 0.75, 2 }, { 5, 1, 9 } };

    std::mt19937 rng(seed);
    std::vector<Failure> failures;
    long long expressions = 0, compared = 0, rejected = 0;
    const auto start = std::chrono::steady_clock::now();
    do {
        const std::string text = makeExpression(rng, static_cast<Style>(draw(rng, NumStyles)));
        expressions++;
        std::vector<ExprInstruction> written, optimized;
        std::string error;
        try {
            written = expr::compile(text, clips, 3, vi, false);
        } catch (const std::exception &e) {
            printf("FAILED: \"%s\" should be valid: %s\n", text.c_str(), e.what());
            return 1;
        }
        try {
            optimized = expr::compile(text, clips, 3, vi, true);
        } catch (const std::exception &e) {
            error = e.what();
        }

        for (const double (&xyz)[3] : inputs) {
            double expected = 0, value = 0;
            if (!compute(written, xyz, true, false, rng, expected))
                continue;
            compared++;
            if (error.empty()) {
                if (!compute(optimized, xyz, false, false, rng, value)) {
                    rejected++;
                    continue;
                }
                if (same(value, expected))
                    continue;
            }
            if (isUnstable(written, xyz, true, expected, rng) || (error.empty() && std::isfinite(value) && isUnstable(optimized, xyz, false, value, rng))) {
                rejected++;
                continue;
            }
            char what[200];
            snprintf(what, sizeof(what), "x = %g, y = %g, z = %g should give %g, ", xyz[0], xyz[1], xyz[2], expected);
            failures.push_back({ text, what + (error.empty() ? "gives " + std::to_string(value) : "fails: " + error) });
            break;
        }
    } while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < seconds);

    printf("  %lld expressions, %lld results compared, %lld more left out as unstable\n", expressions, compared - rejected, rejected);
    if (!failures.empty()) {
        std::sort(failures.begin(), failures.end(), [](const Failure &a, const Failure &b) {
            return a.text.size() != b.text.size() ? a.text.size() < b.text.size() : a.text < b.text;
        });
        failures.erase(std::unique(failures.begin(), failures.end(), [](const Failure &a, const Failure &b) { return a.text == b.text; }), failures.end());
        for (size_t i = 0; i < std::min<size_t>(failures.size(), 15); i++)
            printf("  FAIL: \"%s\" with %s\n", failures[i].text.c_str(), failures[i].what.c_str());
        printf("FAILED: %zu expressions (seed %u)\n", failures.size(), seed);
        return 1;
    }
    if (compared - rejected < expressions) {
        printf("FAILED: too few results could be compared for this to mean anything\n");
        return 1;
    }
    printf("ALL PASS\n");
    return 0;
}
