#include <print>
#include <utility>

#include <mim/dot.h>

#include "mim/plug/mach/liveness.h"

namespace mim::plug::mach {

namespace {

class FunDot {
public:
    FunDot(const Liveness& live, std::ostream& os)
        : live_(live)
        , os_(os)
        , style_(live.target().driver().flags().dot_dark) {}

    void run() {
        auto name = live_.fun()->unique_name();
        style_.open(os_, tab_, "digraph", name);
        std::println(os_, "{}labelloc=t;", tab_);
        std::println(os_, "{}label=<<b>{}</b> before register assignment>;", tab_, dot::html(name));
        std::println(os_, "{}node [shape=plain];", tab_);
        for (const auto& block : live_.blocks())
            node(block);
        for (const auto& block : live_.blocks())
            edges(*block.cfg);
        style_.close(os_, tab_);
    }

private:
    void node(const Liveness::Block& block) {
        auto title = std::format("<b>{}</b>", dot::html(block.lam->unique_name()));
        if (!block.params.empty()) title += std::format(" ({})", dot::html(names(block.params)));
        std::print(os_, "{}b{} [label=<{}", tab_, block.cfg->index, style_.table(dot::Blue, title, 2));
        for (auto insn : block.insns)
            row(names(live_.defs(insn)), std::format("{} {}", op(insn), args(live_.target().operands(insn))));
        row({}, term(*block.cfg));
        std::println(os_, "</table>>];");
    }

    void row(std::string_view lhs, std::string_view rhs) {
        std::print(os_, R"(<tr><td align="right">{}</td><td align="left">{}</td></tr>)", dot::html(lhs),
                   dot::html(rhs, 96));
    }

    void edges(const CFG::Block& block) {
        for (size_t i = 0; i != block.succs.size(); ++i) {
            auto label = std::string();
            if (block.end == CFG::Branch) label = block.succs.size() == 2 ? (i ? "tt" : "ff") : std::to_string(i);
            if (block.end == CFG::Call) label = "returns";
            std::println(os_, "{}b{} -> b{} [label=\"{}\"];", tab_, block.index, block.succs[i]->index, label);
        }
        for (auto land : block.lands)
            std::println(os_, "{}b{} -> b{} [style=dashed,label=\"lands\"];", tab_, block.index, land->index);
    }

    std::string term(const CFG::Block& block) const {
        auto app    = block.term();
        auto callee = [&] { return block.callee ? block.callee->unique_name() : str(block.addr); };
        switch (block.end) {
            case CFG::Jump: return std::format("jump {} {}", block.target->lam->unique_name(), args(app->args()));
            case CFG::Branch: return std::format("branch {}", str(Dispatch(app).index()));
            case CFG::Call: return std::format("call {} {}", callee(), args(app->args()));
            case CFG::Tail: return std::format("tail {} {}", callee(), args(app->args()));
            case CFG::Return: return std::format("return {}", args(app->args()));
        }
        std::unreachable();
    }

    static std::string names(Defs values) { return std::format("{}", fe::Join(values, ", ")); }

    std::string op(const App* insn) const {
        return Axm::isa<sched>(insn) ? std::format("{}", Target::sched_insn(insn)) : Target::op_name(insn);
    }

    /// Without memory and return continuations.
    std::string args(Defs defs) const {
        auto res = fe::Vector<std::string>();
        for (auto def : defs)
            if (!Target::is_mem(def) && !Pi::isa_basicblock(def->type())) res.emplace_back(str(def));
        return std::format("({})", fe::Join(res, ", "));
    }

    /// Spells what is no value of its own, such as an address or a view, in terms of the values it reads.
    std::string str(const Def* def) const {
        if (auto lam = def->isa_mut<Lam>()) return lam->unique_name();
        if (is_lit(def) || live_.local(def)) return std::format("{}", def);
        if (auto app = def->isa<App>(); app && app->axm()) return Target::op_name(app) + " " + args(app->args());
        if (auto tuple = def->isa<Tuple>()) return args(tuple->ops());
        return std::format("{}", def);
    }

    const Liveness& live_;
    std::ostream& os_;
    dot::Style style_;
    fe::Tab tab_ = fe::Tab::spaces();
};

} // namespace

void dot_fun(const Liveness& live, std::ostream& os) { FunDot(live, os).run(); }

} // namespace mim::plug::mach
