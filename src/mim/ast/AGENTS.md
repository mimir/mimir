# Mim Frontend: Layout and Syntax Extensions

This is the design and the living status of Mim's extensible surface syntax; update *Status* with every milestone.
General frontend notes stay in `src/mim/AGENTS.md` (*Frontend*).

## Goal

Lean 4-style extensibility: `syntax` rules, `macro_rules`/`macro` with quotation and antiquotation, `notation`/`infixl`/`infixr`/`infix`/`prefix`/`postfix`, and user syntax categories.
Today the sugar operators `+ - * / % == != < <= > >= << >>` are hard-wired in the lexer, in `MIM_INFIX_SUGAR`/`MIM_PREC` (`tok.h`), and in the backtick escape hatch; `a op b` desugars to `` `op (a, b) ``.
They move into a prelude declared with the new mechanism.

## Decisions

- Scope: notation **and** macros, i.e. syntax categories, `macro_rules`, and quotations.
- Visibility: a syntax declaration is active from its declaration to the end of the enclosing block; a `pub` one is also exported through `import`/`plugin`, transitively as in Lean.
- The built-in sugar operators move into a prelude.
- Layout comes first (milestone 0): a grammar with user notation needs a separator story that does not rely on `;`.
- Layout is Lean's position rule (`withPosition`/`checkColGt`) in the parser, never layout tokens from the lexer: a newline cannot tell a continuation from a block, and replayed macro tokens would have to rebalance INDENT/DEDENT at every splice.
- `;` stays an optional separator for several declarations on one line; `where`, `mod`, and `mutual` blocks all end by indentation.
- Trivia (whitespace and comments) stay out of the AST; only a formatter would need them.

## Status

- Milestone 0 (layout) is done in this repo; `../tree-sitter-mim` still needs an indentation-tracking external scanner, after which `../tree-sitter-mim-vscode` gets a submodule bump.
  vim-mim and `docs/mim.js` need nothing, since `end` is still a keyword.
- Milestones 1 to 4 are not started.

## Milestone 0: Layout

- `Lexer::lex` stamps each `Tok` with its code-point `col` (from 0) and `bol` (first on its line), packed into padding `Tok` already had.
- `Parser::offside` is `bol && col <= fence_`; `Parser::fence` sets `fence_` for a scope.
  `parse_decls` fences a block at its first member's column, and a line that starts left of that column ends the block; delimiters (`parse_list`, `parse_seq_or_single_expr`) and `where` blocks reset the fence to `-1`.
- Only continuation points ask `offside()` (the infix/application loop in `parse_infix_expr`), never the first token of an expression: a `let` at the fence column would otherwise make `parse_decl_expr` recurse forever.
- A `where` is exempt from `offside()`, so it may line up with the declaration expression whose final expression it closes, as `;`-terminated code used to read.
- Outside a file, a same-line token that the last member could not take ends the block and belongs to the enclosing context (`(e where let x = 1, y)`); after stray modifiers the block recovers instead.
- `mod` and `mutual` check `offside()` before their block, so an empty one ends right away.
- A `ret` body may follow its `ret` on a new line at or left of the `ret` column instead of after `;`.
- A bodyless `extern` declaration is one without `=`; `import`/`plugin`/`use` take no `;`.
- `end` stays a keyword that `parse_decls` eats with an "obsolete" warning.
- Both printers (`ast/stream.cpp`, `dump.cpp`) print neither `;` nor `end`, and start a block (a non-`where` `DeclExpr`, a `RetExpr`) on a line of its own (`B` in `ast/stream.cpp`), since its later lines must align with its first.
- The corpus was migrated by one-shot scripts that are not checked in; validation was byte equality of `--output-ast` and `-o -p opt` over all lit `.mim` before and after.

## Milestone 1: Numeric precedences and a dynamic token table

No user-visible change.

- `Prec` becomes a numeric level on Lean's scale with named constants, keeping today's relative order, e.g. `Bot 0, Where 5, Ins 10, Inj 15, Pi 24, Arrow 25, Fire 30, Eq 50, Rel 55, Add 65, Mul 70, Shift 75, Prefix 1000, App 1023, Extract 1024, Lit 1025`.
  `should_reduce`, `prec_assoc`, and the dumper's `def2prec` keep working on the constants.
- A per-parse token table: a trie of symbolic atoms mapping to `Tok::Tag`, with built-in tags for fixed tokens and a new `M_sym` tag carrying a `Sym` for user atoms; an identifier-like atom such as `in` becomes a reserved word through the same table.
  `Lexer::lex` does maximal munch through the trie instead of its hand-written `accept` chains for operators.
- Relex after a table change: the parser holds 2 tokens of lookahead, which may have been lexed under the old table.
  Add `fe::Lexer::seek(Pos)` to fe and `Parser::relex()`, which seeks back to `ahead(0)` and refills the lookahead; call it after every syntax-declaring declaration.
- A thin `TokSource` behind `Parser::lexer()` either forwards to the `Lexer` or replays a token vector that ends in `EoF`, for macro expansion; save and restore state as `Parser::import(const fe::Src&, …)` does.

## Milestone 2: `syntax`, `macro_rules`, `macro` (category `expr`)

New keywords: `syntax`, `macro`, `macro_rules`, `declare_syntax_cat`, `notation`, `infix`, `infixl`, `infixr`, `prefix`, `postfix`.

```mim
syntax:65 expr:65 " ⊕ " expr:66 : expr               // trailing (Pratt) rule
syntax "⟦" expr "⟧" : expr                            // leading rule
macro_rules
    | `(expr| $a ⊕ $b) => `(expr| xor ($a, $b))
macro "Σ " i:id " < " n:expr ", " e:expr : expr =>
    `(expr| sum $n (λ ($i: Idx $n) → $e))
```

- A rule is a sequence of string atoms (registered in the token table), category references `cat` or `cat:prec`, the leaf categories `id`, `num`, `str`, and the combinators `many`, `many1`, `sepBy(…, ",")`, `optional`.
  A rule whose first item is its own category is *trailing*, otherwise *leading*.
- Built-in categories: `expr`, `ptrn`, `decl`.
- The parser is predictive LL(2), so a user rule is selected by its leading atom (leading rules, in `parse_primary_expr`) or its operator atom (trailing rules, in `parse_infix_expr`); there is no backtracking among alternatives as in Lean.
- Trailing rules follow Lean: `syntax:p expr:l atom …` applies if the context admits `p` and the left operand was built at `>= l`, so the infix loop tracks the left operand's level instead of today's `prev`.
  Non-associativity is a right operand at `p+1` plus the same left check; keep the targeted "operator is not associative" diagnostic.
- Parsing a user rule yields a `SyntaxNode`: rule id, atom `Tok`s, child token ranges with their category, nested `SyntaxNode`s for user categories, and lists for combinators.
  The parser records each child's token range by tapping `TokSource`.
- Expansion is immediate and token-level.
  Look up `macro_rules` for the rule, latest first; match atoms and bind `$x` to children (nested quotations destructure only user-syntax children in v1); instantiate the template's tokens, splice each `$x` between two non-lexable splice tokens that the parser reads as a primary of the child's category and precedence; replay through `TokSource`.
  Replayed tokens run with the fence off.
  A duplicated antiquotation simply re-parses its tokens.
- An expansion depth limit (default 512, `--max-macro-depth`) reports an expansion backtrace; a child range with parse errors is not expanded; no matching rule is an error naming the rule.
- AST: `MacroExpr` (later `MacroPtrn`/`MacroDecl`) holds the source `SyntaxNode` for `stream` and the expansion for `bind`/`emit`; `SyntaxDecl`, `MacroRulesDecl`, and `MacroDecl` bind and emit nothing.
  `--output-ast` prints the unexpanded form, so it stays a byte fixpoint.
- Hygiene follows Lean's macro scopes: every identifier from a template gets an expansion stamp in its `Sym` (`x✝N`; `✝` is no identifier character, so user code can neither capture nor forge it).
  `Scopes::find` retries a stamped miss without the stamp, so a free template name resolves at the use site; a template binder binds the stamped name and so neither captures nor is captured.
  Diagnostics and Def names use the unstamped name.
- Scoping: a `SyntaxEnv` stack (token table, rules, `macro_rules`) in `Parser`, pushed per file and block and popped at its end, followed by `relex()`.
  `Parser::import` parses eagerly, so after it returns, merge the imported file's exported environment and `relex()`; a cached `File` builds its environment once.
- `--bootstrap --output-h/-py/-md` ignore syntax declarations in a plugin's `.mim`.

## Milestone 3: Notation sugar and the prelude

- `infixl:65 " + " => f` is `syntax:65 expr:65 " + " expr:66 : expr` plus `` macro_rules | `(expr| $a + $b) => `(expr| f ($a, $b)) ``, with the tuple argument of Mim's convention; `infixr` swaps the levels, `infix` takes `p+1` on both sides, `prefix`/`postfix` take one operand, and `notation` names its holes.
- `src/mim/prelude.mim` is embedded into libmim at build time (a generated `.inc` in the build tree), parsed once per `AST` as a virtual `fe::Src` named `<prelude>`, and seeds every file's `SyntaxEnv`; `--no-prelude` turns it off.
  Its levels reproduce today's ladder: `Shift` above `Mul` above `Add` above `Rel` above `Eq`, with `Eq` and `Rel` non-associative.
- Remove `MIM_INFIX_SUGAR`, `Tok::infix_sym`, `Parser::sugar_callee`, and the tags `T_eq T_ne T_lt T_le T_gt T_ge T_shl T_shr T_div T_rem` with their lexer branches.
  Keep `T_star` (also `Type 0` and `as *`) and `T_add`/`T_sub` as literal signs; the prelude's `+`/`-` atoms map onto those tags, so `f -3` still subtracts.
- The escape hatch `` `atom `` accepts any atom of the active token table, so `` let `⊕ = … `` works for user operators too.

## Milestone 4: User categories and richer patterns

- `declare_syntax_cat binder` plus rules `: binder`; such nodes have no meaning alone and are consumed by an enclosing macro's patterns or spliced into templates of the same category.
- Repetition antiquotations `$xs,*` and `$xs*` for `many`/`sepBy`.
- Macros in the `ptrn` and `decl` categories; a `decl` macro may expand to several declarations.
- Matching built-in `expr` shapes in patterns would need AST-level comparison and is out of scope.

## Verification

- `scripts/oracle.sh` in modes `ast`, `opt`, and `dump5`: a milestone without a user-visible change is byte-identical.
- `scripts/lit.sh`, `test-roundtrip`, `test-py`, and the unit tests.
- New lit tests through the `new-lit-test` skill: `lit/layout/` and, from milestone 2 on, `lit/syntax/` (precedence and associativity, hygiene in both directions, export through `import` and non-export of `priv`, lexical end of scope, expansion depth, `--no-prelude`).
- Unit tests for the token trie and for `relex()` across a table change between two lookahead tokens.
- `scripts/perf_ab.sh` after milestones 1 and 3.
- The `sync-syntax` skill after milestones 0 and 3.
