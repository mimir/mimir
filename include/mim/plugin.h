#pragma once

#include <compare>

#include <fstream>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <ankerl/unordered_dense.h>

#include "mim/config.h"
#include "mim/def.h"

namespace mim {

class Driver;
class Phase;
class Target;

/// @name Plugin Interface
///@{
using Normalizers = ankerl::unordered_dense::map<flags_t, NormalizeFn>;

/// Maps an axiom of a Phase to a function that creates one.
using Flags2Phases = ankerl::unordered_dense::map<flags_t, std::function<std::unique_ptr<Phase>(World&)>>;

/// One `-X <plugin>:<arg>` a Plugin understands; see @ref clipluginargs.
/// A Plugin declares these next to the code that picks them apart, so that `mim -p <plugin> -h` can list them.
struct PluginArg {
    const char* syntax; ///< How to spell the argument, e.g. `"o=<file>, output=<file>"`.
    const char* descr;  ///< What it does; one sentence of Markdown, but no links: the terminal help prints it as is.
};

/// One environment variable a Plugin reads; see @ref clipluginenv.
/// A Plugin declares these next to the code that reads them, so that `mim -p <plugin> -h` can list them.
struct PluginEnv {
    const char* name;  ///< Name of the variable, e.g. `"CUDA_HOME"`.
    const char* descr; ///< What it does; one sentence of Markdown, but no links: the terminal help prints it as is.
};

/// One symbol a Plugin offers to other Plugin%s; see Driver::get_fun_ptr.
/// A statically linked Plugin has no shared object to look it up in.
struct PluginSym {
    const char* name; ///< Name of the symbol, e.g. `"mim_ll_convert"`.
    void* ptr;        ///< Address of the symbol.
};

/// Builds a PluginSym for @p f, so name and address cannot drift apart.
#define MIM_PLUGIN_SYM(f) \
    PluginSym { #f, (void*)&f }
///@}

/// @name Plugin Argument Lookup
/// Picks the `-X <plugin>:<arg>` strings of Driver::args / Phase::args apart.
/// Each helper matches any of @p keys - `arg_value(args(), "o", "output")` - and the last occurrence wins.
///@{
/// Value of `<key>=<value>`; `std::nullopt` if none of @p keys carries one.
template<class... Keys>
std::optional<std::string_view> arg_value(fe::View<std::string> args, Keys... keys) {
    std::optional<std::string_view> res;
    for (std::string_view arg : args)
        for (std::string_view key : {std::string_view(keys)...})
            if (arg.starts_with(key) && arg.size() > key.size() + 1 && arg[key.size()] == '=')
                res = arg.substr(key.size() + 1);
    return res;
}

/// An @p on key ↦ `true`, an @p off key ↦ `false`; `std::nullopt` if neither occurs.
inline std::optional<bool> arg_bool(fe::View<std::string> args,
                                    std::initializer_list<std::string_view> on,
                                    std::initializer_list<std::string_view> off) {
    std::optional<bool> res;
    for (std::string_view arg : args) {
        for (auto key : on)
            if (arg == key) res = true;
        for (auto key : off)
            if (arg == key) res = false;
    }
    return res;
}

/// Whether any of @p keys occurs.
template<class... Keys>
bool arg_flag(fe::View<std::string> args, Keys... keys) {
    for (std::string_view arg : args)
        for (std::string_view key : {std::string_view(keys)...})
            if (arg == key) return true;
    return false;
}

///@}

/// A file name from the command line and the stream to write to; @see arg_value.
class Out {
public:
    Out() = default;
    explicit Out(std::string name)
        : name_(std::move(name)) {}

    std::string& name() { return name_; } ///< Bound to a `fe::Cli` option, e.g. `--output-mim`.

    /// The stream to write to; `nullptr` if this output was not requested, `std::cout` for `"-"`.
    /// Opens the file upon first use, so an output no one writes to leaves no file behind.
    std::ostream* os() {
        if (name_.empty()) return nullptr;
        if (name_ == "-") return &std::cout;
        if (!ofs_.is_open()) {
            ofs_.open(name_);
            if (!ofs_) fe::throwf("cannot open output file `{}`", name_);
        }
        return &ofs_;
    }

private:
    std::string name_;
    std::ofstream ofs_;
};

struct Version {
    int major;
    int minor;
    const char* suffix;
    const char* hash;

    /// Compares major/minor/suffix, ignores hash.
    constexpr auto operator<=>(const Version& other) const noexcept {
        auto cmp = std::tie(major, minor) <=> std::tie(other.major, other.minor);
        if (cmp != 0) return cmp;

        return std::strcmp(suffix, other.suffix) <=> 0;
    }

    /// Compares major/minor/suffix, ignores hash.
    constexpr bool operator==(const Version& other) const noexcept {
        return major == other.major && minor == other.minor && std::strcmp(suffix, other.suffix) == 0;
    }

    friend std::ostream& operator<<(std::ostream& os, const Version& v) {
        return os << v.major << '.' << v.minor << v.suffix << " (" << v.hash << ")";
    }
};

extern "C" {

#define MIM_VERSION \
    Version { MIM_VER_MAJOR, MIM_VER_MINOR, MIM_VER_SUFFIX, MIM_GIT_HASH }

/// Basic info and registration function pointer to be returned from a specific plugin.
/// Use Driver to load such a plugin.
struct Plugin {
    using Handle = std::unique_ptr<void, void (*)(void*)>;

    const char* name; ///< Name of the Plugin.
    Version version;  ///< Version of the Plugin.

    /// Callback for registering the mapping from axm ids to normalizer functions in the given @p normalizers map.
    void (*register_normalizers)(Normalizers&);
    /// Callback for registering the Plugin's callbacks for Phase%s.
    void (*register_phases)(Flags2Phases&);

    // No default member initializers, and hence no designated ones either: clang's
    // -Wreturn-type-c-linkage only accepts a POD as an `extern "C"` return type.
    // MIM_PLUGIN_ENTRY hands out a zeroed Plugin instead.
    const PluginArg* args;      ///< The `-X` arguments this Plugin understands; see PluginArg.
    size_t num_args;            ///< Number of Plugin::args.
    const PluginEnv* envs;      ///< The environment variables this Plugin reads; see PluginEnv.
    size_t num_envs;            ///< Number of Plugin::envs.
    const PluginSym* syms;      ///< The symbols other Plugin%s may look up; see PluginSym.
    size_t num_syms;            ///< Number of Plugin::syms.
    Target* (*target)(Driver&); ///< Creates the machine a native backend Plugin compiles for; the Driver owns it.
};

/// @name Plugin Interface
/// @see Plugin
///@{
/// To be implemented and exported by a plugin.
/// @returns a filled Plugin.
MIM_EXPORT mim::Plugin mim_get_plugin();
///@}
}

#ifdef MIM_STATIC_PLUGINS
#    define MIM_PLUGIN_ENTRY_NAME(p) mim_get_plugin_##p
#else
#    define MIM_PLUGIN_ENTRY_NAME(p) mim_get_plugin
#endif

/// Defines a Plugin's entry point; the body fills in the `plugin` handed to it, as in
/// `MIM_PLUGIN_ENTRY(demo) { plugin.register_normalizers = demo::register_normalizers; }`.
/// Plugin::name and Plugin::version are already set, and every other field is zeroed.
/// @p p must be the Plugin's name: a `MIM_STATIC_PLUGINS` build needs one entry point per Plugin.
#define MIM_PLUGIN_ENTRY(p)                                        \
    static void mim_plugin_##p(mim::Plugin&);                      \
    extern "C" MIM_EXPORT mim::Plugin MIM_PLUGIN_ENTRY_NAME(p)() { \
        auto plugin    = mim::Plugin{};                            \
        plugin.name    = #p;                                       \
        plugin.version = MIM_VERSION;                              \
        mim_plugin_##p(plugin);                                    \
        return plugin;                                             \
    }                                                              \
    static void mim_plugin_##p([[maybe_unused]] mim::Plugin& plugin)

/// Holds info about an entity defined within a Plugin (called *Annex*).
struct Annex {
    Annex() = delete;

    /// @name Mangling Plugin Name
    ///@{
    static constexpr size_t Max_Plugin_Size = 16;
    static constexpr plugin_t Global_Plugin = ~plugin_t(0) << 32;

    /// Mangles @p s into a dense 96-bit representation.
    /// The layout is as follows:
    /// ```
    /// |-- 6 bits x 16 chars --|-reserved-|
    /// 127                   32 31        0
    /// Char60 Char61 ... Char6f|----------|
    /// ```
    /// The `reserved` part is used for the Axm::tag and the Axm::sub.
    /// Each `Char6x` is 6-bit wide and hence a plugin name has at most Annex::Max_Plugin_Size = 16 chars.
    /// It uses this encoding:
    /// | `Char6` | ASCII   |
    /// |---------|---------|
    /// | 1:      | `_`     |
    /// | 2-27:   | `a`-`z` |
    /// | 28-53:  | `A`-`Z` |
    /// | 54-63:  | `0`-`9` |
    /// The 0 is special and marks the end of the name if the name has less than 16 chars.
    /// @returns `std::nullopt` if encoding is not possible.
    static std::optional<plugin_t> mangle(std::string_view plugin);

    /// Reverts an Annex::mangle%d @p plugin back to its name; never longer than Annex::Max_Plugin_Size.
    /// Ignores lower 32 bits of @p plugin.
    static std::string demangle(plugin_t plugin);

    ///@}

    /// @name Annex Name
    /// @anchor annex_name
    /// Anatomy of an Annex name:
    /// ```
    /// plugin.tag.sub
    /// |  96  | 16| 16| <-- Number of bits per field.
    /// ```
    /// * Def::name() retrieves the full name as Sym.
    /// * Def::flags() retrieves the full name as Annex::mangle%d 128-bit integer.
    ///@{
    /// The number of bits of the `sub` field, which the `tag` field follows.
    static constexpr int Sub_Bits = std::numeric_limits<sub_t>::digits;

    /// Yields the `plugin` part of the name as integer.
    /// It consists of 96 relevant bits that are returned in the highest 12 bytes of a 128-bit integer.
    static constexpr plugin_t flags2plugin(flags_t f) { return f & Global_Plugin; }

    /// Yields the `tag` part of the name as integer.
    static constexpr tag_t flags2tag(flags_t f) { return tag_t(f >> Sub_Bits); }

    /// Yields the `sub` part of the name as integer.
    static constexpr sub_t flags2sub(flags_t f) { return sub_t(f); }

    /// Yields the `sub` part of the name of the annex @p id as integer.
    template<class Id>
    requires std::is_enum_v<Id> static constexpr sub_t flags2sub(Id id) {
        return sub_t(std::to_underlying(id));
    }

    /// Includes Axm::plugin() and Axm::tag() but **not** Axm::sub.
    static constexpr flags_t flags2base(flags_t f) { return f & ~((flags_t(1) << Sub_Bits) - 1); }

    /// Assembles the full flags from its `plugin`, `tag`, and `sub` fields.
    static constexpr flags_t flags(plugin_t p, tag_t t, sub_t s = 0) { return p | flags_t(t) << Sub_Bits | flags_t(s); }

    static_assert(sizeof(tag_t) + sizeof(sub_t) <= sizeof(u32),
                  "an autogen annex enum holds only the `tag` and `sub` fields, in a `u32`");

    /// The full flags of the annex @p id; an annex enum only holds the `tag` and `sub` fields.
    template<class Id>
    requires std::is_enum_v<Id> static constexpr flags_t flags(Id id) {
        return flags2plugin(base<Id>()) | flags_t(std::to_underlying(id));
    }

    /// Inverse of Annex::flags(Id): yields the annex enum of @p flags.
    template<class Id>
    requires std::is_enum_v<Id> static constexpr Id id(flags_t flags) {
        return Id(std::underlying_type_t<Id>(flags));
    }
    ///@}

    /// @name Helpers for Matching
    /// These are set via template specialization.
    ///@{
    // clang-format off
    template<class Id> static constexpr size_t  Num  =  size_t(-1); ///< Number of Axm::sub%tags.
    template<class Id> static constexpr flags_t Base = flags_t(-1); ///< @see Axm::base.
    template<class Id> static consteval size_t  num () { return Num <Id>; }
    template<class Id> static consteval flags_t base() { return Base<Id>; }
    // clang-format on
    ///@}
};

} // namespace mim

#ifndef DOXYGEN
template<>
struct std::formatter<mim::Version> : fe::ostream_formatter {};
#endif
