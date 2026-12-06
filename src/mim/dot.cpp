#include <fstream>
#include <ostream>
#include <print>

#include "mim/def.h"
#include "mim/lam.h"
#include "mim/nest.h"
#include "mim/world.h"

using namespace std::string_literals;

namespace mim {

namespace {

/// Escapes @p s for a Graphviz HTML-like label (`label=<...>`).
std::string html(std::string_view s) {
    std::string res;
    for (auto c : s) {
        switch (c) {
            case '&': res += "&amp;"; break;
            case '<': res += "&lt;"; break;
            case '>': res += "&gt;"; break;
            default: res += c;
        }
    }
    return res;
}

/// Escapes @p s for a double-quoted Graphviz string such as `tooltip`.
/// Graphviz turns `\n` back into a newline, so a tooltip may span several lines.
std::string quote(std::string_view s) {
    std::string res;
    for (auto c : s) {
        switch (c) {
            case '\\': res += "\\\\"; break;
            case '"': res += "\\\""; break;
            case '\n': res += "\\n"; break;
            default: res += c;
        }
    }
    return res;
}

// Edges and arrowheads are black by default, which vanishes on a dark backdrop.
constexpr auto DARK_FG = "#c9d1d9";

class Dot {
public:
    Dot(std::ostream& ostream, DotConfig cfg, const Def* root, const Nest* nest)
        : os_(ostream)
        , cfg_(cfg)
        , root_(root)
        , nest_(nest) {}

    void prologue() {
        std::println(os_, "{}digraph {{", tab_);
        ++tab_;
        // The embedder paints the backdrop; only what is drawn on it has to change.
        if (cfg_.dark) {
            std::println(os_, "{}bgcolor=\"transparent\";", tab_);
            std::println(os_, "{}edge [color=\"{}\"];", tab_, DARK_FG);
            std::println(os_, "{}node [fontcolor=\"{}\"];", tab_, DARK_FG);
        }
        std::println(os_, "{}ordering=out;", tab_);
        std::println(os_, "{}newrank=true;", tab_);
        std::println(os_, "{}margin=0;", tab_);
        std::println(os_, "{}nodesep=0.3;", tab_);
        std::println(os_, "{}ranksep=0.4;", tab_);
        std::println(
            os_, "{}node [shape=box,style=\"filled,rounded\",fontname=\"monospace\",fontsize=11,margin=\"0.08,0.04\"];",
            tab_);
        std::println(os_, "{}edge [arrowsize=0.6];", tab_);
    }

    void epilogue() {
        if (nest_) cluster(nest_->root());
        --tab_;
        std::println(os_, "{}}}", tab_);
    }

    void run(const Def* root, int max) {
        prologue();
        recurse(root, max);
        epilogue();
    }

    void recurse(const Def* def, int max) {
        if (max == 0 || !done_.emplace(def).second) return;

        auto [fill, line] = colors(def);
        std::print(os_, "{}_{}[", tab_, def->gid());
        if (def->isa_mut() && !cfg_.lean_labels) {
            std::print(os_, "shape=plain,");
        } else {
            std::print(os_, "fillcolor=\"{}\",color=\"{}\",", fill, line);
            if (def->isa_mut()) std::print(os_, "peripheries=2,");
            if (def == root_) std::print(os_, "penwidth=2.5,");
        }
        label(def, line, fill);
        if (def->isa_mut() && def->is_closed()) std::print(os_, "rank=min,");
        tooltip(def);
        std::println(os_, "];");
        if (nest_) place(def);

        for (size_t i = 0, e = num_ops(def); i != e; ++i) {
            auto op = def->op(i);
            if (hidden(def, i) || embed(op)) continue;
            recurse(op, max - 1);
            // Leaves are heavily shared, so a lean label detaches their edges to keep the layout readable.
            if (leaf(op))
                detached(tail(def, i), op);
            else
                std::println(os_, "{}{} -> _{};", tab_, tail(def, i), op->gid());
        }

        if (auto var = def->isa<Var>()) {
            recurse(var->binder(), max - 1);
            detached(std::format("_{}", def->gid()), var->binder(), "style=dotted,");
        }

        if (auto t = def->type(); t && cfg_.follow_types && !embed(t)) {
            recurse(t, max - 1);
            detached(std::format("_{}", def->gid()), t, "style=dashed,");
        }
    }

private:
    void detached(std::string_view from, const Def* to, std::string_view style = {}) {
        std::println(os_, "{}{} -> _{}[color=\"{}\",{}constraint=false];", tab_, from, to->gid(),
                     cfg_.show_hidden ? "gray" : "#00000000", style);
    }

    /// Graphviz puts a node already defined into each cluster that mentions it, so clustering adds no more than this.
    void place(const Def* def) {
        auto mut  = def->isa_mut();
        auto node = mut ? (*nest_)[mut] : nullptr;
        if (!node) node = nest_->inest(def);
        members_[node].emplace_back(def);
        for (auto n = node; n && populated_.emplace(n).second; n = n->inest()) {}
    }

    void cluster(const Nest::Node* node, bool framed = false) {
        if (!populated_.contains(node)) return;
        auto i   = members_.find(node);
        auto num = i == members_.end() ? 0 : i->second.size();
        auto box = node->mut() && (num > 1 || std::ranges::any_of(node->children().nodes(), [&](auto n) {
                                       return populated_.contains(n);
                                   }));
        if (box) {
            std::println(os_, "{}subgraph cluster_{} {{", tab_, node->mut()->gid());
            ++tab_;
            std::println(os_, "{}style=\"rounded,dashed\";color=\"{}\";label=\"\";", tab_, dim());
        }
        // Outside of every frame, a mention changes nothing.
        if (num != 0 && (framed || box))
            for (auto def : i->second)
                std::println(os_, "{}_{};", tab_, def->gid());
        for (const auto& scc : node->topo())
            for (auto child : *scc)
                cluster(child, framed || box);
        if (box) {
            --tab_;
            std::println(os_, "{}}}", tab_);
        }
    }

    static size_t num_ops(const Def* def) { return def->is_set() ? def->num_ops() : 0; }

    /// Literals, axioms, and other op-less immutables carry no structure worth an edge.
    static bool leaf(const Def* def) { return !def->isa_mut() && !def->isa<Var>() && def->num_ops() == 0; }

    /// A leaf is printed into the operand cell it occupies.
    bool embed(const Def* def) const { return !cfg_.lean_labels && leaf(def); }

    /// By default hide a Lam::filter() that still carries its kind's default: `ff` for continuations, `tt` otherwise.
    bool hidden(const Def* def, size_t i) const {
        if (auto lam = def->isa<Lam>(); lam && i == 0 && !cfg_.default_filter)
            return lam->filter() == (Lam::isa_cn(lam) ? lam->world().lit_ff() : lam->world().lit_tt());
        return false;
    }

    std::string caption(const Def* def) const {
        auto res = leaf(def) ? std::format("{}", def) : std::string(def->node_name());
        if (auto t = def->type(); t && cfg_.follow_types && embed(t)) res += std::format(": {}", t);
        return res;
    }

    /// Leaves don't own their names: a hash-consed `2` is called after whichever binding first made it.
    std::string subtitle(const Def* def) const { return leaf(def) ? std::string() : def->unique_name(); }

    void label(const Def* def, std::string_view line, std::string_view fill) {
        auto cap = caption(def);
        auto sub = subtitle(def);
        if (cfg_.lean_labels) {
            std::print(os_, "label=\"{}\",", quote(sub.empty() ? cap : std::format("{} {}", cap, sub)));
            return;
        }

        std::string cells;
        size_t n = 0;
        for (size_t i = 0, e = num_ops(def); i != e; ++i) {
            if (hidden(def, i)) continue;
            ++n;
            auto op      = def->op(i);
            auto content = embed(op) ? std::format("<font point-size=\"9\">{}</font>", html(std::format("{}", op)))
                                     : std::format("<font color=\"{}\">•</font>", dim());
            cells += std::format("<td port=\"{}\" sides=\"t\">{}</td>", i, content);
        }

        auto mut   = def->isa_mut();
        auto title = std::format("<b>{}</b>", html(cap));
        if (!sub.empty())
            title += std::format(" <font point-size=\"8\"{}>{}</font>", mut ? "" : std::format(" color=\"{}\"", dim()),
                                 html(sub));
        // A mutable binds a Var, so it gets a title bar like a scope.
        if (mut)
            std::print(os_,
                       "label=<<table border=\"{}\" style=\"rounded\" color=\"{}\" bgcolor=\"{}\" cellborder=\"1\" "
                       "cellspacing=\"2\" cellpadding=\"1\"><tr><td colspan=\"{}\" border=\"0\" style=\"rounded\" "
                       "bgcolor=\"{}\"><font color=\"{}\">{}</font></td></tr>",
                       def == root_ ? 3 : 1, line, fill, std::max(n, size_t(1)), line, cfg_.dark ? "#0d1117" : "white",
                       title);
        else
            std::print(os_,
                       "label=<<table border=\"0\" color=\"{}\" cellborder=\"1\" cellspacing=\"2\" "
                       "cellpadding=\"1\"><tr><td colspan=\"{}\" border=\"0\">{}</td></tr>",
                       dim(), std::max(n, size_t(1)), title);
        if (!cells.empty()) std::print(os_, "<tr>{}</tr>", cells);
        std::print(os_, "</table>>,");
    }

    const char* dim() const { return cfg_.dark ? "#8b949e" : "#57606a"; }

    std::string tail(const Def* def, size_t i) const {
        return cfg_.lean_labels ? std::format("_{}", def->gid()) : std::format("_{}:{}:s", def->gid(), i);
    }

    std::pair<std::string, std::string> colors(const Def* def) const {
        float hue;
        // clang-format off
        if      (def->is_form())  hue = 0.60f; // blue   - type formation
        else if (def->is_intro()) hue = 0.35f; // green  - introduction
        else if (def->is_elim())  hue = 0.00f; // red    - elimination
        else if (def->is_meta())  hue = 0.13f; // yellow - universe/meta
        else                      hue = 0.80f; // purple - Hole
        // clang-format on
        if (cfg_.dark) return {std::format("{} 0.55 0.32", hue), std::format("{} 0.45 0.75", hue)};
        return {std::format("{} 0.18 1", hue), std::format("{} 0.6 0.55", hue)};
    }

    /// A tooltip is plain text - markup would show up verbatim in xdot and in the browser alike.
    /// Streaming a Def is Def::Dump::Expr - one line, no analysis.
    /// Keep it that way: this output is the fallback for when a Nest-based dump dies on a broken World.
    void tooltip(const Def* def) {
        if (cfg_.no_tooltip) return;

        std::string s;
        auto add = [&, sep = ""](std::string_view key, const auto& val) mutable {
            s += std::format("{}{}: {}", sep, key, val);
            sep = "\n";
        };

        add("expr", def);
        add("type", def->type());
        add("name", def->sym());
        add("gid", def->gid());
        add("flags", std::format("0x{:x}", def->flags()));
        add("mark", std::format("0x{:x}", def->mark()));
        add("local_muts", fe::Join(def->local_muts()));
        add("local_vars", fe::Join(def->local_vars()));
        add("free_vars", fe::Join(def->free_vars()));
        if (auto mut = def->isa_mut()) add("users", std::format("{{{}}}", fe::Join(mut->users())));
        add("loc", def->loc());

        std::print(os_, "tooltip=\"{}\",", quote(s));
    }

    std::ostream& os_;
    DotConfig cfg_;
    const Def* root_;
    const Nest* nest_;
    GIDMap<const Nest::Node*, DefVec> members_;
    GIDSet<const Nest::Node*> populated_;
    fe::Tab tab_ = fe::Tab::spaces();
    DefSet done_;
};

template<class T>
void dot_to(const T& t, const char* file, DotConfig cfg) {
    if (!file) return t.dot(std::cout, cfg);
    auto ofs = std::ofstream(file);
    t.dot(ofs, cfg);
}

} // namespace

void Def::dot(std::ostream& ostream, DotConfig cfg) const {
    auto mut  = cfg.no_nest ? nullptr : isa_mut();
    auto nest = mut ? std::make_optional<Nest>(mut, Nest::Place::Early) : std::nullopt;
    Dot(ostream, cfg, this, nest ? &*nest : nullptr).run(this, cfg.max);
}

void Def::dot(const char* file, DotConfig cfg) const { dot_to(*this, file, cfg); }

void World::dot(const char* file, DotConfig cfg) const { dot_to(*this, file, cfg); }

void World::dot(std::ostream& os, DotConfig cfg) const {
    // Computing the Nest up front means a broken World fails before any output, not halfway through it.
    auto nest = cfg.no_nest ? std::nullopt : std::make_optional<Nest>(const_cast<World&>(*this), Nest::Place::Early);
    Dot dot(os, cfg, nullptr, nest ? &*nest : nullptr);
    dot.prologue();
    for (auto external : externals().muts())
        dot.recurse(external, cfg.max);
    dot.epilogue();
}

/*
 * Nest
 */

void Nest::dot(const char* file, DotConfig cfg) const { dot_to(*this, file, cfg); }

void Nest::dot(std::ostream& os, DotConfig cfg) const {
    auto tab = fe::Tab::spaces();
    std::println(os, "{}digraph {{", tab);
    ++tab;
    if (cfg.dark) {
        std::println(os, "{}bgcolor=\"transparent\";", tab);
        std::println(os, "{}edge [color=\"{}\"];", tab, DARK_FG);
    }
    std::println(os, "{}ordering=out;", tab);
    std::println(os, "{}node [shape=box,style=filled];", tab);
    root()->dot(tab, os);
    --tab;
    std::println(os, "{}}}", tab);
}

void Nest::Node::dot(fe::Tab tab, std::ostream& os) const {
    std::string s;
    for (const auto& scc : topo()) {
        s += '[';
        for (auto sep = ""s; auto n : *scc) {
            s += sep + n->name();
            sep = ", ";
        }
        s += "] ";
    }

    for (auto sibl : sibl_deps())
        std::println(os, "{}\"{}\":s -> \"{}\":s [style=dashed,constraint=false,splines=true]", tab, name(),
                     sibl->name());

    auto rec   = is_mutually_recursive() ? "rec*" : (is_directly_recursive() ? "rec" : "");
    auto label = std::format("<b>{}</b>", html(name()));
    if (*rec) label += std::format("<br/><i>{}</i>", rec);
    label += std::format("<br/><font point-size=\"8\">depth {}</font>", loop_depth());
    std::println(os, "{}\"{}\" [label=<{}>,tooltip=\"{}\"]", tab, name(), label, quote(s));
    for (auto child : children().nodes()) {
        std::println(os, "{}\"{}\" -> \"{}\" [splines=false]", tab, name(), child->name());
        child->dot(tab, os);
    }
}

} // namespace mim
