# nvptx

- Gap: the backend ignores `extern let` aliases (`World::Externals::names`), which `ll` emits as an LLVM `alias` and the native backends as `.set`.
