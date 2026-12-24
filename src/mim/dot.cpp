#include "mim/dot.h"

#include <fstream>
#include <memory>
#include <ostream>
#include <print>

#include "mim/def.h"
#include "mim/nest.h"
#include "mim/world.h"

namespace mim {

namespace dot {

std::string html(std::string_view s, size_t max) {
    auto cut = s.size() > max;
    if (cut) {
        // Do not split a UTF-8 sequence.
        while (max != 0 && (static_cast<unsigned char>(s[max]) & 0xc0) == 0x80)
            --max;
        s = s.substr(0, max);
    }
    std::string res;
    for (auto c : s) {
        switch (c) {
            case '&': res += "&amp;"; break;
            case '<': res += "&lt;"; break;
            case '>': res += "&gt;"; break;
            default: res += c;
        }
    }
    if (cut) res += "…";
    return res;
}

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

std::string Style::fill(float hue) const { return std::format("{} {}", hue, dark_ ? "0.55 0.32" : "0.18 1"); }
std::string Style::line(float hue) const { return std::format("{} {}", hue, dark_ ? "0.45 0.75" : "0.6 0.55"); }

void Style::open(std::ostream& os, fe::Tab& tab, std::string_view kind, std::string_view name) const {
    if (name.empty())
        std::println(os, "{}{} {{", tab, kind);
    else
        std::println(os, "{}{} \"{}\" {{", tab, kind, quote(name));
    ++tab;
    // The embedder paints the backdrop; only what is drawn on it has to change.
    // Edges and arrowheads are black by default, which vanishes on a dark backdrop.
    if (dark_) {
        std::println(os, "{}bgcolor=\"transparent\";", tab);
        std::println(os, "{}fontcolor=\"{}\";", tab, fg());
        std::println(os, "{}edge [color=\"{}\",fontcolor=\"{}\"];", tab, fg(), fg());
        std::println(os, "{}node [fontcolor=\"{}\"];", tab, fg());
    }
    std::println(os, "{}fontname=\"monospace\";", tab);
    std::println(os, "{}fontsize=11;", tab);
    std::println(os, "{}margin=0;", tab);
    std::println(os, "{}nodesep=0.3;", tab);
    std::println(os, "{}ranksep=0.4;", tab);
    std::println(os,
                 "{}node [shape=box,style=\"filled,rounded\",fontname=\"monospace\",fontsize=11,margin=\"0.08,0.04\"];",
                 tab);
    std::println(os, "{}edge [arrowsize=0.6,fontname=\"monospace\",fontsize=9];", tab);
}

void Style::close(std::ostream& os, fe::Tab& tab) const {
    --tab;
    std::println(os, "{}}}", tab);
}

std::string Style::table(float hue, std::string_view title, size_t cols, int border) const {
    return std::format("<table border=\"{}\" style=\"rounded\" color=\"{}\" bgcolor=\"{}\" cellborder=\"1\" "
                       "cellspacing=\"2\" cellpadding=\"1\"><tr><td colspan=\"{}\" border=\"0\" style=\"rounded\" "
                       "bgcolor=\"{}\"><font color=\"{}\">{}</font></td></tr>",
                       border, line(hue), fill(hue), std::max(cols, size_t(1)), line(hue), title_fg(), title);
}

std::string Style::cluster(std::string_view label, std::string_view color) const {
    return std::format("style=\"rounded,dashed\";color=\"{}\";label=<{}>;", color, label);
}

std::string Style::small(std::string_view s) const { return std::format("<font point-size=\"8\">{}</font>", s); }

} // namespace dot

namespace {

using dot::html;
using dot::quote;

/// The hue tells type formation, introduction, elimination, and universes apart; purple is a Hole.
float hue(const Def* def) {
    // clang-format off
    if (def->is_form())  return dot::Blue;
    if (def->is_intro()) return dot::Green;
    if (def->is_elim())  return dot::Red;
    if (def->is_meta())  return dot::Yellow;
    // clang-format on
    return dot::Purple;
}

class Dot {
public:
    Dot(std::ostream& ostream, DotConfig cfg, const Def* root, const Nest* nest)
        : os_(ostream)
        , cfg_(cfg)
        , style_(cfg.dark)
        , root_(root)
        , nest_(nest) {}

    void prologue() {
        style_.open(os_, tab_, "digraph");
        std::println(os_, "{}ordering=out;", tab_);
        std::println(os_, "{}newrank=true;", tab_);
    }

    void epilogue() {
        if (nest_) cluster(nest_->root());
        style_.close(os_, tab_);
    }

    void run(const Def* root, int max) {
        prologue();
        recurse(root, max);
        epilogue();
    }

    void recurse(const Def* def, int max) {
        if (max == 0 || !done_.emplace(def).second) return;

        std::print(os_, "{}_{}[", tab_, def->gid());
        if (def->isa_mut() && !cfg_.lean_labels) {
            std::print(os_, "shape=plain,");
        } else {
            std::print(os_, "fillcolor=\"{}\",color=\"{}\",", style_.fill(hue(def)), style_.line(hue(def)));
            if (def->isa_mut()) std::print(os_, "peripheries=2,");
            if (def == root_) std::print(os_, "penwidth=2.5,");
        }
        label(def);
        if (def->isa_mut() && def->is_closed()) std::print(os_, "rank=min,");
        tooltip(def);
        std::println(os_, "];");
        if (nest_) place(def);

        for (size_t i = 0, e = num_ops(def); i != e; ++i) {
            auto op = def->op(i);
            if (embed(op)) continue;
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

    std::string caption(const Def* def) const {
        auto res = leaf(def) ? std::format("{}", def) : std::string(def->node_name());
        if (auto t = def->type(); t && cfg_.follow_types && embed(t)) res += std::format(": {}", t);
        return res;
    }

    /// Leaves don't own their names: a hash-consed `2` is called after whichever binding first made it.
    std::string subtitle(const Def* def) const { return leaf(def) ? std::string() : def->unique_name(); }

    void label(const Def* def) {
        auto cap = caption(def);
        auto sub = subtitle(def);
        if (cfg_.lean_labels) {
            std::print(os_, "label=\"{}\",", quote(sub.empty() ? cap : std::format("{} {}", cap, sub)));
            return;
        }

        std::string cells;
        auto n = num_ops(def);
        for (size_t i = 0; i != n; ++i) {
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
            std::print(os_, "label=<{}", style_.table(hue(def), title, n, def == root_ ? 3 : 1));
        else
            std::print(os_,
                       "label=<<table border=\"0\" color=\"{}\" cellborder=\"1\" cellspacing=\"2\" "
                       "cellpadding=\"1\"><tr><td colspan=\"{}\" border=\"0\">{}</td></tr>",
                       dim(), std::max(n, size_t(1)), title);
        if (!cells.empty()) std::print(os_, "<tr>{}</tr>", cells);
        std::print(os_, "</table>>,");
    }

    std::string_view dim() const { return style_.dim(); }

    std::string tail(const Def* def, size_t i) const {
        return cfg_.lean_labels ? std::format("_{}", def->gid()) : std::format("_{}:{}:s", def->gid(), i);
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
    dot::Style style_;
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
    auto nest = mut ? std::make_unique<Nest>(mut, Nest::Place::Early) : nullptr;
    Dot(ostream, cfg, this, nest.get()).run(this, cfg.max);
}

void Def::dot(const char* file, DotConfig cfg) const { dot_to(*this, file, cfg); }

void World::dot(const char* file, DotConfig cfg) const { dot_to(*this, file, cfg); }

void World::dot(std::ostream& os, DotConfig cfg) const {
    // Computing the Nest up front means a broken World fails before any output, not halfway through it.
    auto nest = cfg.no_nest ? nullptr : std::make_unique<Nest>(const_cast<World&>(*this), Nest::Place::Early);
    Dot dot(os, cfg, nullptr, nest.get());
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
    auto tab   = fe::Tab::spaces();
    auto style = dot::Style(cfg.dark);
    style.open(os, tab, "digraph");
    std::println(os, "{}rankdir=LR;", tab);
    std::println(os, "{}ordering=out;", tab);
    root()->dot(tab, os, cfg);
    style.close(os, tab);
}

void Nest::Node::dot(fe::Tab& tab, std::ostream& os, DotConfig cfg) const {
    constexpr size_t Max_Free = 6;

    auto style = dot::Style(cfg.dark);
    auto cells = fe::Vector<std::string>();
    auto add   = [&](std::string_view text, std::string_view attr = {}) {
        cells.emplace_back(std::format("<td{}>{}</td>", attr, style.small(text)));
    };
    auto heat = [&](float hue) { return std::format(" bgcolor=\"{}\"", style.fill(hue)); };
    if (loop_depth() != 0)
        add(std::format("loop {}", loop_depth()), heat(loop_depth() == 1 ? dot::Yellow : dot::Orange));
    if (is_mutually_recursive())
        add("rec*", heat(dot::Red));
    else if (is_directly_recursive())
        add("rec", heat(dot::Red));

    auto tip = std::string();
    if (mut()) {
        auto vars = mut()->free_vars();
        if (!vars.empty()) {
            auto free = std::string();
            for (size_t i = 0; auto var : vars) {
                if (i != 0) free += ", ";
                if (i++ == Max_Free) {
                    free += "…";
                    break;
                }
                free += html(var->binder()->unique_name());
            }
            add("uses " + free);
        }
        tip = std::format("{}: {}\nlevel: {}\nloop depth: {}\nfree vars: {}", mut()->unique_name(), mut()->type(),
                          level(), loop_depth(), fe::Join(vars));
    } else {
        tip = "virtual root of all closed mutables";
    }
    for (auto sep = "\nchildren: "; const auto& scc : topo()) {
        tip += std::format("{}[{}]", sep, fe::Join(*scc | std::views::transform([](auto n) { return n->name(); })));
        sep = " ";
    }

    auto hue   = mut() ? mim::hue(mut()) : dot::Purple;
    auto title = mut() ? std::format("<b>{}</b> {}", html(mut()->node_name()), style.small(html(mut()->unique_name())))
                       : std::string("<b>root</b>");
    auto table = style.table(hue, title, cells.size());
    if (!cells.empty()) table += std::format("<tr>{}</tr>", fe::Join(cells, ""));
    std::print(os, "{}_{} [shape=plain,label=<{}</table>>", tab, gid(), table);
    if (!cfg.no_tooltip) std::print(os, ",tooltip=\"{}\"", quote(tip));
    std::println(os, "];");

    // Siblings appear in topological order, so a dependency that points up closes a cycle.
    for (const auto& scc : topo()) {
        for (auto child : *scc)
            std::println(os, "{}_{} -> _{} [arrowhead=none,penwidth=1.5,color=\"{}\"];", tab, gid(), child->gid(),
                         style.dim());
        for (auto child : *scc)
            child->dot(tab, os, cfg);
    }
    for (auto dep : sibl_deps().nodes()) {
        auto cyclic = !is_root() && scc().contains(dep);
        std::println(os, "{}_{} -> _{} [style=dashed,constraint=false,color=\"{}\"];", tab, gid(), dep->gid(),
                     style.line(cyclic ? dot::Red : dot::Blue));
    }
}

} // namespace mim
