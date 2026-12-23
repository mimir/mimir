add_mim_plugin(regex
    GROUP domains
    SOURCES
        normalizers.cpp
        dfa2matcher.cpp
        regex.cpp
        regex2nfa.cpp
        phase/lower_regex.cpp
    PRIVATE
        automaton
)
